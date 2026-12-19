"""Automatic frame detection on a film preview.

In film mode the holder and the slide mounts are opaque (close to 0), while the picture area
lets light through even where the scene is dark. We threshold, dilate to merge dark parts of a
picture, label connected regions and keep the ones that look like pictures.
"""
from collections import deque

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


def _label(mask):
    """4-connected components: returns list of (y0, x0, y1, x1, pixel count)."""
    h, w = mask.shape
    seen = np.zeros_like(mask, dtype=bool)
    out = []
    ys, xs = np.nonzero(mask)
    for sy, sx in zip(ys, xs):
        if seen[sy, sx]:
            continue
        q = deque([(sy, sx)])
        seen[sy, sx] = True
        y0 = y1 = sy
        x0 = x1 = sx
        n = 0
        while q:
            y, x = q.popleft()
            n += 1
            y0, y1, x0, x1 = min(y0, y), max(y1, y), min(x0, x), max(x1, x)
            for ny, nx in ((y - 1, x), (y + 1, x), (y, x - 1), (y, x + 1)):
                if 0 <= ny < h and 0 <= nx < w and mask[ny, nx] and not seen[ny, nx]:
                    seen[ny, nx] = True
                    q.append((ny, nx))
        out.append((y0, x0, y1 + 1, x1 + 1, n))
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
PRINT_LINE_MM = 1.0      # thinner than 2 mm (edges and seams of the lid): not a print
PRINT_FILL = 0.6         # a print fills most of its bounding box


def _erode(mask, r):
    return _box_mean(mask.astype(np.float32), r) > 0.999


def _dilate(mask, r):
    return _box_mean(mask.astype(np.float32), r) > 0.001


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
    """Photo prints on the flatbed. The lid (or its mat) is the most common colour of the bed
    and has no texture; prints are what differs from it. Thin lid structures are opened away,
    holes inside a print (areas that happen to match the lid colour) closed.
    Returns [(x, y, w, h)] in scanner units, top to bottom then left to right."""
    px_per_mm = dpi / 25.4
    rgb = np.asarray(preview.convert('RGB')).astype(np.float32)
    q = (rgb // 8).astype(np.int32)
    key = (q[..., 0] * 32 + q[..., 1]) * 32 + q[..., 2]
    bg = np.median(rgb[key == np.bincount(key.ravel()).argmax()], axis=0)
    paper = np.abs(rgb - bg).max(axis=2) > PRINT_DIFF
    r = max(1, int(round(PRINT_LINE_MM * px_per_mm)))
    paper = _dilate(_erode(paper, r), r)          # opening: drop lines and specks
    paper = _erode(_dilate(paper, 2 * r), 2 * r)  # closing: fill holes
    gap = max(2, int(2 * px_per_mm))
    found = []
    for y0, x0, y1, x1, _ in _label(paper):
        for bx0, by0, bx1, by1 in _xy_cut(paper, x0, y0, x1, y1, gap):
            if min(by1 - by0, bx1 - bx0) < PRINT_MIN_MM * px_per_mm:
                continue
            if paper[by0:by1, bx0:bx1].mean() < PRINT_FILL:
                continue
            found.append((bx0, by0, bx1, by1))
    u = units_per_inch / dpi
    m = margin_mm * units_per_inch / 25.4
    row_h = 20 * units_per_inch / 25.4
    res = [(x0 * u - m, y0 * u - m, (x1 - x0) * u + 2 * m, (y1 - y0) * u + 2 * m)
           for x0, y0, x1, y1 in found]
    return sorted(res, key=lambda f: (round(f[1] / row_h), f[0]))
