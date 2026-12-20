"""Automatic frame detection on a film preview.

In film mode the holder and the slide mounts are opaque (close to 0), while the picture area
lets light through even where the scene is dark. We threshold, dilate to merge dark parts of a
picture, label connected regions and keep the ones that look like pictures.
"""
from numpy.lib.stride_tricks import sliding_window_view

import numpy as np
from PIL import Image, ImageFilter

MIN_SIDE_MM = 6.0        # smaller than a Minox frame side (8 mm) is noise
THRESHOLD = 5            # raw 8-bit value; holder/mount are 0..2
DILATE_MM = 1.5
MIN_FILL = 0.45          # picture regions are mostly lit; mount edge rings are not
CLEAR_LEVEL = 200        # median above this = bare lamp (calibration window, empty slot)
DENSE_MM = 1.0           # local mean radius for dense film
DENSE_LEVEL = 0.6        # local mean above this = film, even if every pixel is 1..2
GLOW_MM = 30.0           # sideways reach of the light scattered from bare lamp areas


def _box_mean(a, r):
    """Mean over a (2r+1) square (edges replicated)."""
    k = 2 * r + 1
    for axis in (0, 1):
        pad = [(0, 0), (0, 0)]
        pad[axis] = (r + 1, r)
        c = np.cumsum(np.pad(a, pad, mode='edge'), axis=axis, dtype=np.float64)
        a = ((np.take(c, range(k, c.shape[axis]), axis=axis)
              - np.take(c, range(0, c.shape[axis] - k), axis=axis)) / k).astype(np.float32)
    return a


def _runs(mask):
    """4-connected components as horizontal runs: (row, start, end, component) arrays, with
    components numbered in raster order of their first pixel."""
    h, w = mask.shape
    d = np.diff(np.pad(mask.astype(np.int8), ((0, 0), (1, 1))), axis=1)
    row, start = np.nonzero(d == 1)
    end = np.nonzero(d == -1)[1]
    first = np.searchsorted(row, np.arange(h + 1)).tolist()
    s, e = start.tolist(), end.tolist()
    parent = list(range(len(s)))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    for y in range(1, h):
        i, j = first[y - 1], first[y]
        while i < first[y] and j < first[y + 1]:
            if s[i] < e[j] and s[j] < e[i]:
                a, b = find(i), find(j)
                parent[max(a, b)] = min(a, b)
            if e[i] < e[j]:
                i += 1
            else:
                j += 1
    roots = np.array([find(i) for i in range(len(s))], dtype=np.int64)
    return row, start, end, np.unique(roots, return_inverse=True)[1]


def _label(mask):
    """4-connected components: returns list of (y0, x0, y1, x1, pixel count)."""
    row, start, end, comp = _runs(mask)
    if len(comp) == 0:
        return []
    n = comp.max() + 1
    y0, x0 = np.full(n, mask.shape[0]), np.full(n, mask.shape[1])
    y1, x1 = np.zeros(n, int), np.zeros(n, int)
    np.minimum.at(y0, comp, row)
    np.minimum.at(x0, comp, start)
    np.maximum.at(y1, comp, row + 1)
    np.maximum.at(x1, comp, end)
    size = np.bincount(comp, weights=end - start).astype(int)
    return list(zip(y0.tolist(), x0.tolist(), y1.tolist(), x1.tolist(), size.tolist()))


def _connected_to(mask, seeds, share=0.2):
    """The components of mask holding seed pixels, at least `share` of those of the first one."""
    row, start, end, comp = _runs(mask)
    out = np.zeros(mask.shape, dtype=bool)
    if len(comp) == 0:
        return out
    c = np.pad(np.cumsum(seeds & mask, axis=1), ((0, 0), (1, 0)))
    hit = np.bincount(comp, weights=c[row, end] - c[row, start])
    hit = hit >= max(1, share * hit.max())
    for y, a, b in zip(row[hit[comp]], start[hit[comp]], end[hit[comp]]):
        out[y, a:b] = True
    return out


def _gap_signal(strip):
    """strip: (length, width, 3) float with the film running along axis 0. Higher = more like
    the gap between two frames: a row that is bright (film base), uniform across the strip and
    on a sharp step."""
    lum = strip.max(axis=2)
    rows = strip.mean(axis=1)
    step = np.zeros(len(rows))
    step[1:-1] = np.abs(rows[2:] - rows[:-2]).sum(axis=1)

    def z(v):
        return (v - np.median(v)) / (np.std(v) + 1e-6)
    return z(lum.mean(axis=1)) - z(lum.std(axis=1)) + z(step)


def _split_strip(strip, px_per_mm, frame_mm):
    """Fit a regular comb of gaps (pitch, offset) to a strip and return frame spans
    [(start, end)] in pixels along it."""
    n = len(strip)
    sig = _gap_signal(strip)
    hw = max(1, int(0.6 * px_per_mm))
    sm = sliding_window_view(np.pad(sig, hw, mode='edge'), 2 * hw + 1).max(axis=1)
    best = None
    max_gap = max(4.0, 0.15 * frame_mm)
    for pitch_mm in np.arange(frame_mm + 0.5, frame_mm + max_gap, 0.1):
        p = pitch_mm * px_per_mm
        for off in np.arange(0, p, 0.5):
            pos = np.arange(off, n, p).astype(int)
            if len(pos) < 2:
                continue
            score = sm[pos].mean()
            if best is None or score > best[0]:
                best = (score, p, off)
    flen = frame_mm * px_per_mm
    if best is None:  # too short for two gaps: one frame in the middle
        c = n / 2
        return [(max(0, c - flen / 2), min(n, c + flen / 2))]
    _, p, off = best
    spans = []
    for k in range(-1, int(n / p) + 2):
        c = off + (k + 0.5) * p  # frame centre lies half a pitch after a gap
        a, b = c - flen / 2, c + flen / 2
        a2, b2 = max(0.0, a), min(float(n), b)
        if b2 - a2 >= 0.6 * flen:  # keep partial end frames if mostly there
            spans.append((a2, b2))
    return spans


def detect_frames(preview, dpi, units_per_inch=2400, margin_mm=1.0, frame_mm=None):
    """preview: raw (non-levelled) RGB PIL image at `dpi`. frame_mm: (along, across) size of one
    frame on a strip, used to cut long strips into frames (None = 35 mm).
    Returns [(x, y, w, h)] in scanner units, slides top-to-bottom then left-to-right,
    then strip frames strip by strip in film order."""
    px_per_mm = dpi / 25.4
    along_mm, across_mm = frame_mm or (36.0, 24.0)
    rgb = np.asarray(preview.convert('RGB'))
    lum = rgb.max(axis=2)
    # the holder is most of the bed: its level (noise, exposure) sets the threshold
    thr = max(THRESHOLD, 2.5 * float(np.median(lum)) + 2)
    lit = lum > thr
    # dense negatives (black-and-white especially) read 1..2 where the holder reads 0: on a
    # local mean over ~2 mm they still stand out from it
    local = _box_mean(lum.astype(np.float32), max(1, int(DENSE_MM * px_per_mm)))
    dense = local > max(DENSE_LEVEL, 3.0 * float(np.median(local)) + 0.3)
    # bare lamp (calibration window, empty slot or empty part of a mask window): not a frame.
    # Its light spreads sideways along the sensor line and lifts the holder beside it, so near
    # it (same rows) only clearly lit pixels count. A piece of film lying in it shows as a
    # darker block.
    clear = lum > CLEAR_LEVEL
    side = int(GLOW_MM * px_per_mm)
    glow = np.asarray(Image.fromarray((clear * 255).astype(np.uint8)).filter(
        ImageFilter.MaxFilter(3)).resize((lum.shape[1], lum.shape[0]))) > 0
    glow = np.cumsum(np.pad(glow, ((0, 0), (side + 1, side))), axis=1, dtype=np.int32)
    glow = (glow[:, 2 * side + 1:] - glow[:, :-2 * side - 1]) > 0
    pieces = []
    for cy0, cx0, cy1, cx1, _ in _label(clear):
        if min(cy1 - cy0, cx1 - cx0) < MIN_SIDE_MM * px_per_mm:
            continue
        sub = lum[cy0:cy1, cx0:cx1]
        film = (sub < 0.6 * CLEAR_LEVEL) & (sub > thr)
        film = np.asarray(Image.fromarray((film * 255).astype(np.uint8)).filter(
            ImageFilter.MinFilter(3))) > 0  # drop the soft edges of the window
        for fy0, fx0, fy1, fx1, n in _label(film):
            if (min(fy1 - fy0, fx1 - fx0) >= MIN_SIDE_MM * px_per_mm
                    and n >= MIN_FILL * (fy1 - fy0) * (fx1 - fx0)):
                pieces.append((cy0 + fy0, cx0 + fx0, film[fy0:fy1, fx0:fx1]))
    lit |= dense & ~glow
    lit &= ~(glow & (lum <= 2 * thr))
    lit &= ~clear
    for py, px, m in pieces:
        lit[py:py + m.shape[0], px:px + m.shape[1]] |= m
    k = max(3, int(DILATE_MM * px_per_mm) * 2 + 1)
    grown = np.asarray(Image.fromarray((lit * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(k))) > 0
    frames, mounts, strips = [], [], []
    for y0, x0, y1, x1, _ in _label(grown):
        w_mm, h_mm = (x1 - x0) / px_per_mm, (y1 - y0) / px_per_mm
        if min(w_mm, h_mm) < MIN_SIDE_MM:
            continue
        box = lit[y0:y1, x0:x1]
        if box.mean() < MIN_FILL:
            # bright edge ring of a slide mount (light leaking around the 50x50 mm mount)
            if 40 <= w_mm <= 60 and 40 <= h_mm <= 60:
                mounts.append((x0, y0, x1, y1))
            continue
        # tighten to the lit pixels (undo the dilation)
        rows, cols = np.nonzero(box.any(axis=1))[0], np.nonzero(box.any(axis=0))[0]
        y0, y1 = y0 + rows[0], y0 + rows[-1] + 1
        x0, x1 = x0 + cols[0], x0 + cols[-1] + 1
        long_mm = max(x1 - x0, y1 - y0) / px_per_mm
        short_mm = min(x1 - x0, y1 - y0) / px_per_mm
        if long_mm > 1.5 * along_mm and long_mm > 1.5 * short_mm:
            # a strip: cut it into frames along its length
            vertical = (y1 - y0) >= (x1 - x0)
            sub = rgb[y0:y1, x0:x1].astype(np.float32)
            if not vertical:
                sub = sub.transpose(1, 0, 2)
            spans = _split_strip(sub, px_per_mm, along_mm)
            group = []
            for a, b in spans:
                if vertical:
                    group.append((x0, y0 + a, x1, y0 + b))
                else:
                    group.append((x0 + a, y0, x0 + b, y1))
            strips.append((vertical, x0, y0, group))
            continue
        frames.append((x0, y0, x1, y1))
    # mounts with no visible picture (very dark slide): put a frame of the usual size in the middle
    if frames:
        fw = float(np.median([f[2] - f[0] for f in frames]))
        fh = float(np.median([f[3] - f[1] for f in frames]))
    else:
        fw, fh = 36 * px_per_mm, 24 * px_per_mm
    for mx0, my0, mx1, my1 in mounts:
        if any(mx0 <= (f[0] + f[2]) / 2 <= mx1 and my0 <= (f[1] + f[3]) / 2 <= my1 for f in frames):
            continue
        cx, cy = (mx0 + mx1) / 2, (my0 + my1) / 2
        frames.append((cx - fw / 2, cy - fh / 2, cx + fw / 2, cy + fh / 2))
    u = units_per_inch / dpi
    m = margin_mm * units_per_inch / 25.4

    def conv(f):
        x0, y0, x1, y1 = f
        return (x0 * u - m, y0 * u - m, (x1 - x0) * u + 2 * m, (y1 - y0) * u + 2 * m)
    row_h = 10 * units_per_inch / 25.4  # frames within 10 mm vertically are on the same row
    res = sorted((conv(f) for f in frames), key=lambda f: (round(f[1] / row_h), f[0]))
    # strips: vertical ones left to right, horizontal ones top to bottom
    for _, _, _, group in sorted(strips, key=lambda s: (not s[0], s[1] if s[0] else s[2])):
        res.extend(conv(f) for f in group)
    return res


PRINT_MIN_MM = 25.0      # smallest print side (passport photos are 35 mm)
PRINT_DIFF = 14          # 8-bit colour distance from the lid that counts as paper
LID_STEP = 0.055         # 3x3 range of the lid, relative to its level: its brightness drifts
                         # (light reflected beside the prints) but only in small steps, a print
                         # edge is sharp
LID_TINT = 0.085         # distance from the lid tint at the same brightness, relative as well
LID_GLOW = 2.2           # a white lid between prints gets much brighter than at the sides
LID_NEAR = 0.25          # distance from the lid colour on a dark lid, relative to its level
LID_TRIES = 5            # common colours tried as the lid
CUT_TILT = 8.0           # degrees: prints laid askew
CUT_TOUCH_MM = 30.0      # a cut between two prints may cross this much paper
PRINT_LINE_MM = 1.0      # thinner than 2 mm (edges and seams of the lid): not a print
PRINT_FILL = 0.6         # a print fills most of its bounding box


def _erode(mask, r):
    return ~_dilate(~mask, r)


def _dilate(mask, r):
    return np.asarray(Image.fromarray((mask * 255).astype(np.uint8)).filter(
        ImageFilter.MaxFilter(2 * r + 1))) > 0


def _close(mask, r):
    return _erode(_dilate(np.pad(mask, 2 * r), r), r)[2 * r:-2 * r, 2 * r:-2 * r]


def _lid_mask(rgb, edge):
    """Pixels of the lid: those close to its usual colour, plus the smooth areas of the same tint
    connected to them, however much the brightness drifts on the way. On a full bed the most
    common colour may belong to a print: among the common ones, the lid is the one that shows
    most in the band of `edge` pixels along the sides of the bed.
    Returns (lid, pixels of the lid colour anywhere, prints included)."""
    hi = sliding_window_view(np.pad(rgb, ((1, 1), (1, 1), (0, 0)), mode='edge'), (3, 3), axis=(0, 1))
    step = (hi.max(axis=(-1, -2)) - hi.min(axis=(-1, -2))).max(axis=2)
    q = (rgb // 16).astype(np.int32)
    key = (q[..., 0] * 16 + q[..., 1]) * 16 + q[..., 2]
    band = np.ones(key.shape, dtype=bool)
    band[edge:-edge, edge:-edge] = False
    count = np.bincount(key.ravel()) + 4 * np.bincount(key[band], minlength=key.max() + 1)
    best = None
    for k in np.argsort(count)[::-1][:LID_TRIES]:
        bg = np.median(rgb[key == k], axis=0)
        level = float(bg.max())
        near = np.abs(rgb - bg).max(axis=2) <= min(PRINT_DIFF, max(6.0, LID_NEAR * level))
        gain = rgb.sum(axis=2) / max(1.0, float(bg.sum()))
        tint = (np.abs(rgb - gain[..., None] * bg).max(axis=2)
                <= max(2.0, LID_TINT * level) * np.maximum(1.0, gain))
        smooth = (step <= max(2.0, LID_STEP * level)) & tint & (gain > 0.4) & (gain < LID_GLOW)
        # what matches the lid inside a print is not connected to the sides of the bed
        lid = _connected_to(smooth | (near & (step <= PRINT_DIFF)), band & near)
        score = np.count_nonzero(lid & band)
        if best is None or score > 1.1 * best[0]:
            best = (score, _dilate(lid, 1), near)  # the 3x3 range stops a pixel short of an edge
    return best[1:]


def _cut_prints(paper, lid, px_per_mm):
    """Separate the prints of one region with straight cuts, tilted up to CUT_TILT degrees, that
    run mostly over the lid. Prints laid slightly askew leave a wedge between them and may almost
    touch at one end, so a cut may cross a short stretch of paper.
    paper, lid: masks of the region. Returns [(x0, y0, x1, y1)]."""
    min_side, touch = PRINT_MIN_MM * px_per_mm, CUT_TOUCH_MM * px_per_mm
    out, todo = [], [paper]
    while todo:
        part = todo.pop()
        ys, xs = np.nonzero(part)
        if len(ys) == 0:
            continue
        y0, x0, y1, x1 = ys.min(), xs.min(), ys.max() + 1, xs.max() + 1
        sub = part[y0:y1, x0:x1] & ~lid[y0:y1, x0:x1]
        best = None
        for flip in (False, True):
            m = sub.T if flip else sub
            h, w = m.shape
            if h < 2 * min_side:
                continue
            my, mx = np.nonzero(m)
            for deg in np.arange(-CUT_TILT, CUT_TILT + 0.1, 0.5):
                t = np.tan(np.radians(deg))
                # paper pixels on each line y = v + t * (x - w / 2)
                v = np.rint(my - t * (mx - w / 2)).astype(int)
                n = np.bincount(v[(v >= 0) & (v < h)], minlength=h)
                lo, hi = int(min_side), int(h - min_side)
                k = lo + int(np.argmin(n[lo:hi])) if hi > lo else lo
                if n[k] > min(touch, 0.4 * w):
                    continue
                # middle of the gap
                j = k
                while j + 1 < hi and n[j + 1] <= n[k]:
                    j += 1
                cost = (n[k] / w, -(j - k), abs(deg))
                if best is None or cost < best[0]:
                    best = (cost, flip, t, (k + j) // 2, w)
        if best is None:
            out.append((x0, y0, x1, y1))
            continue
        _, flip, t, k, w = best
        a, b = (xs - x0, ys - y0) if not flip else (ys - y0, xs - x0)
        below = b - t * (a - w / 2) > k
        for side in (below, ~below):
            m = np.zeros_like(part)
            m[ys[side], xs[side]] = True
            todo.append(m & ~lid)
    return out


def _xy_cut(mask, x0, y0, x1, y1, gap, keep=0.3, cut=0.15):
    """Split a region where whole rows or columns are almost empty (prints joined only by a
    strip along the edge of the bed), and trim edges that are mostly empty."""
    out, todo = [], [(x0, y0, x1, y1)]
    while todo:
        x0, y0, x1, y1 = todo.pop()
        sub = mask[y0:y1, x0:x1]
        if sub.size == 0:
            continue
        rows, cols = sub.mean(axis=1), sub.mean(axis=0)
        ry, rx = np.nonzero(rows > keep)[0], np.nonzero(cols > keep)[0]
        if len(ry) == 0 or len(rx) == 0:
            continue
        t = (x0 + rx[0], y0 + ry[0], x0 + rx[-1] + 1, y0 + ry[-1] + 1)
        if t != (x0, y0, x1, y1):
            todo.append(t)
            continue
        split = None
        for prof, horizontal in ((rows, True), (cols, False)):
            low = prof < cut
            i = 0
            while i < len(low) and split is None:
                if low[i]:
                    j = i
                    while j < len(low) and low[j]:
                        j += 1
                    if j - i >= gap and i > 0 and j < len(low):
                        split = (horizontal, i, j)
                    i = j
                else:
                    i += 1
            if split:
                break
        if split is None:
            out.append((x0, y0, x1, y1))
        elif split[0]:
            todo += [(x0, y0, x1, y0 + split[1]), (x0, y0 + split[2], x1, y1)]
        else:
            todo += [(x0, y0, x0 + split[1], y1), (x0 + split[2], y0, x1, y1)]
    return out


def detect_prints(preview, dpi, units_per_inch=2400, margin_mm=1.0):
    """Photo prints on the flatbed. The lid (or its mat) is a common colour along the sides
    of the bed and has no texture, though its brightness may vary; prints are what differs from it. Thin lid structures are opened away,
    holes inside a print (areas that happen to match the lid colour) closed.
    Returns [(x, y, w, h)] in scanner units, top to bottom then left to right."""
    px_per_mm = dpi / 25.4
    rgb = np.asarray(preview.convert('RGB')).astype(np.float32)
    lid, lid_colour = _lid_mask(rgb, max(2, int(10 * px_per_mm)))
    r = max(1, int(round(PRINT_LINE_MM * px_per_mm)))
    # opening: drop lines, specks and strips along the edge of the bed
    paper = _dilate(_erode(np.pad(~lid, r), r), r)[r:-r, r:-r]
    # lid pockets closed in between prints: thick enough not to be detail of a picture
    pocket = lid_colour & paper
    pocket = _dilate(_erode(pocket, 1), 1)
    gap = max(2, int(2 * px_per_mm))
    found = []
    for y0, x0, y1, x1, _ in _label(_close(paper, 2 * r)):
        part, hole = paper[y0:y1, x0:x1], pocket[y0:y1, x0:x1]
        for cx0, cy0, cx1, cy1 in _cut_prints(part, hole, px_per_mm):
            solid = _close((part & ~hole)[cy0:cy1, cx0:cx1], 2 * r)
            for bx0, by0, bx1, by1 in _xy_cut(solid, 0, 0, cx1 - cx0, cy1 - cy0, gap, keep=0.12):
                if min(by1 - by0, bx1 - bx0) < PRINT_MIN_MM * px_per_mm:
                    continue
                if solid[by0:by1, bx0:bx1].mean() < PRINT_FILL:
                    continue
                ox, oy = x0 + cx0, y0 + cy0
                found.append((ox + bx0, oy + by0, ox + bx1, oy + by1))
    u = units_per_inch / dpi
    m = margin_mm * units_per_inch / 25.4
    row_h = 20 * units_per_inch / 25.4
    res = [(x0 * u - m, y0 * u - m, (x1 - x0) * u + 2 * m, (y1 - y0) * u + 2 * m)
           for x0, y0, x1, y1 in found]
    return sorted(res, key=lambda f: (round(f[1] / row_h), f[0]))
