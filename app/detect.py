"""Automatic frame detection on a film preview.

In film mode the holder and the slide mounts are opaque (close to 0), while the picture area
lets light through even where the scene is dark. We threshold, dilate to merge dark parts of a
picture, label connected regions and keep the ones that look like pictures.
"""
from collections import deque

import numpy as np
from PIL import Image, ImageFilter

MIN_SIDE_MM = 6.0        # smaller than a Minox frame side (8 mm) is noise
THRESHOLD = 5            # raw 8-bit value; holder/mount are 0..2
DILATE_MM = 1.5
MIN_FILL = 0.45          # picture regions are mostly lit; mount edge rings are not
CLEAR_LEVEL = 200        # median above this = bare lamp (calibration window, empty slot)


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


def detect_frames(preview, dpi, units_per_inch=2400, margin_mm=1.0):
    """preview: raw (non-levelled) RGB PIL image at `dpi`. Returns [(x, y, w, h)] in scanner units,
    sorted top-to-bottom then left-to-right."""
    px_per_mm = dpi / 25.4
    lum = np.asarray(preview.convert('RGB')).max(axis=2)
    lit = lum > THRESHOLD
    k = max(3, int(DILATE_MM * px_per_mm) * 2 + 1)
    grown = np.asarray(Image.fromarray((lit * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(k))) > 0
    frames, mounts = [], []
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
        if np.median(lum[y0:y1, x0:x1][box]) > CLEAR_LEVEL:
            continue
        # tighten to the lit pixels (undo the dilation)
        rows, cols = np.nonzero(box.any(axis=1))[0], np.nonzero(box.any(axis=0))[0]
        y0, y1 = y0 + rows[0], y0 + rows[-1] + 1
        x0, x1 = x0 + cols[0], x0 + cols[-1] + 1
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
    res = [(x0 * u - m, y0 * u - m, (x1 - x0) * u + 2 * m, (y1 - y0) * u + 2 * m) for x0, y0, x1, y1 in frames]
    row_h = 10 * units_per_inch / 25.4  # frames within 10 mm vertically are on the same row
    return sorted(res, key=lambda f: (round(f[1] / row_h), f[0]))
