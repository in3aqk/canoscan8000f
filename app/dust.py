"""Dust and scratch removal from the infrared pass of the film adapter.

Film dyes are almost transparent to infrared, dust and scratches are not: in the IR scan the
picture nearly disappears and the defects stay as dark spots. The IR scan gives the defect map;
the defects are filled in the colour scan from the surrounding pixels.

Works for colour film (negatives and slides). Not for black-and-white silver film or Kodachrome,
whose image is opaque to infrared too.
"""
import numpy as np


def box_blur(a, r):
    """Mean over a (2r+1) square, edges by replication; a: 2-D float array."""
    if r < 1:
        return a.copy()
    k = 2 * r + 1
    p = np.pad(a, ((r + 1, r), (0, 0)), mode='edge')
    c = np.cumsum(p, axis=0, dtype=np.float64)
    a = ((c[k:] - c[:-k]) / k).astype(np.float32)
    p = np.pad(a, ((0, 0), (r + 1, r)), mode='edge')
    c = np.cumsum(p, axis=1, dtype=np.float64)
    return ((c[:, k:] - c[:, :-k]) / k).astype(np.float32)


def smooth(a, r):
    """Approximately Gaussian blur (three box passes)."""
    for _ in range(3):
        a = box_blur(a, r)
    return a


def dilate(m, r):
    """Binary dilation by a (2r+1) square."""
    if r < 1:
        return m
    return box_blur(m.astype(np.float32), r) > 1e-3


def align(ir, ref, search=4):
    """Integer shift (dx, dy) of the IR image that best matches ref (both 2-D), by normalised
    correlation of their high-pass versions over a central window."""
    h, w = ref.shape
    cy, cx = max(0, (h - 1200) // 2), max(0, (w - 1200) // 2)   # the centre is enough
    ref, ir = ref[cy:cy + 1200, cx:cx + 1200], ir[cy:cy + 1200, cx:cx + 1200]
    h, w = ref.shape
    m = search
    if h <= 4 * m or w <= 4 * m:
        return 0, 0

    def hp(x):
        x = np.log(np.maximum(x, 1.0)).astype(np.float32)
        x = x - smooth(x, 3)
        return (x - x.mean()) / (x.std() + 1e-6)

    a, b = hp(ref), hp(ir)
    core = a[m:h - m, m:w - m]
    best = (-2.0, 0, 0)
    for dy in range(-m, m + 1):
        for dx in range(-m, m + 1):
            c = float((core * b[m + dy:h - m + dy, m + dx:w - m + dx]).mean())
            if c > best[0]:
                best = (c, dx, dy)
    return best[1], best[2]


def shift(a, dx, dy):
    """a moved so that a_new[y, x] = a[y + dy, x + dx] (edges replicated)."""
    if dx == 0 and dy == 0:
        return a
    h, w = a.shape[:2]
    ys = np.clip(np.arange(h) + dy, 0, h - 1)
    xs = np.clip(np.arange(w) + dx, 0, w - 1)
    return a[ys][:, xs]


def touching_border(dark, dpi):
    """Dark areas connected to the image border (the holder at the edges of a crop, however
    narrow). Worked out at about 150 dpi: a dust speck touching the border is lost with it."""
    s = max(1, dpi // 150)
    h, w = dark.shape
    hs, ws = -(-h // s), -(-w // s)
    p = np.zeros((hs * s, ws * s), bool)
    p[:h, :w] = dark
    small = p.reshape(hs, s, ws, s).mean(axis=(1, 3)) > 0.5
    reach = np.zeros_like(small)
    reach[0], reach[-1], reach[:, 0], reach[:, -1] = small[0], small[-1], small[:, 0], small[:, -1]
    while True:
        g = reach.copy()
        g[1:] |= reach[:-1]
        g[:-1] |= reach[1:]
        g[:, 1:] |= reach[:, :-1]
        g[:, :-1] |= reach[:, 1:]
        g &= small
        if (g == reach).all():
            break
        reach = g
    big = np.repeat(np.repeat(reach, s, 0), s, 1)[:h, :w]
    return dilate(big, s) & dark


def defect_map(ir, rgb, dpi, sensitivity=1.0):
    """Mask of dust/scratch pixels. ir: 2-D IR scan, rgb: (h, w, 3) colour scan of the same area
    (aligned), both linear. sensitivity: >1 finds fainter defects."""
    ir = ir.astype(np.float32)
    # the IR LED lights the film unevenly: transmission relative to the local level
    r_bg = max(2, int(dpi / 40))          # ~0.6 mm
    # the holder is opaque to IR: only the film counts, minus the soft edge of its window
    # (morphological opening: dark areas narrower than ~2 mm are dust, not holder)
    dark = smooth(ir, 1) < 0.25 * np.percentile(ir, 99)
    r_open = max(3, int(dpi / 25))
    holder = dilate(~dilate(~dark, r_open), r_open) | touching_border(dark, dpi)
    film = ~dilate(holder, max(2, int(dpi / 150)))
    f = film.astype(np.float32)
    bg = smooth(ir * f, r_bg) / np.maximum(smooth(f, r_bg), 1e-3)
    t = np.log(np.maximum(ir, 1.0)) - np.log(np.maximum(bg, 1.0))
    # the dyes still absorb a little infrared: remove the part of t explained by the picture
    v = np.log(np.maximum(rgb.astype(np.float32), 1.0))
    v -= np.stack([smooth(v[..., c] * f, r_bg) / np.maximum(smooth(f, r_bg), 1e-3)
                   for c in range(3)], -1)
    sel = film & (np.abs(t) < 0.15)
    if sel.sum() > 1000:
        X = v[sel][::7]
        coef, *_ = np.linalg.lstsq(np.c_[X, np.ones(len(X))], t[sel][::7], rcond=None)
        t = t - (v @ coef[:3] + coef[3])
    # threshold from the noise of the clean film
    noise = 1.4826 * np.median(np.abs(t[film] - np.median(t[film]))) if film.any() else 0.02
    thr = max(0.06, 5.0 * noise) / sensitivity
    core = (t < -thr) & film
    # defects have soft edges: grow into pixels that are clearly (if less) darkened
    grow = dilate(core, max(2, int(dpi / 300))) & (t < -thr / 3) & film
    return dilate(core | grow, max(1, int(dpi / 600)))


def inpaint(rgb, mask):
    """Fill the masked pixels from their surroundings (normalised convolution, from fine to
    coarse scales), with the film grain of the neighbourhood kept out of the fill."""
    if not mask.any():
        return rgb
    out = rgb.astype(np.float32, copy=True)
    known = (~mask).astype(np.float32)
    todo = mask.copy()
    r = 1
    while todo.any() and r < 4096:
        wsum = smooth(known, r)
        ok = todo & (wsum > 0.05)
        if ok.any():
            for c in range(out.shape[2]):
                fill = smooth(out[..., c] * known, r) / np.maximum(wsum, 1e-6)
                out[..., c][ok] = fill[ok]
            known[ok] = 1.0
            todo &= ~ok
        r *= 2
    return out


def remove_dust(rgb, ir, dpi, sensitivity=1.0):
    """rgb: (h, w, 3) linear colour scan, ir: (h, w) IR scan of the same area.
    Returns (cleaned rgb as float32, mask, (dx, dy) shift applied to the IR)."""
    h = min(rgb.shape[0], ir.shape[0])
    w = min(rgb.shape[1], ir.shape[1])
    rgb, ir = rgb[:h, :w], ir[:h, :w].astype(np.float32)
    dx, dy = align(ir, rgb[..., 1], search=max(3, dpi // 150))
    ir = shift(ir, dx, dy)
    mask = defect_map(ir, rgb, dpi, sensitivity)
    return inpaint(rgb, mask), mask, (dx, dy)
