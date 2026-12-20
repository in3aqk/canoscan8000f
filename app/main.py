"""CanoScan 8000F – app di scansione per macOS (tkinter).

Anteprima del piano, selezione dei fotogrammi (formati predefiniti o area libera),
scansione in sequenza e salvataggio in TIFF/PNG/JPEG.
"""
import json
import os
import queue
import threading
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import numpy as np
import tifffile
from PIL import Image, ImageFilter, ImageTk

from backend import BED_H, BED_W, UNITS, Cancelled, Scanner, ScanError
from detect import detect_frames, detect_prints
import dust

STATE_DIR = os.path.expanduser('~/Library/Application Support/CanoScan8000F')
SESSION_FILE = os.path.join(STATE_DIR, 'session.json')
PREVIEW_FILE = os.path.join(STATE_DIR, 'last_preview.png')

PREVIEW_DPI = 75
MM = UNITS / 25.4  # unita' scanner per millimetro

# formati: nome -> (larghezza mm, altezza mm), None = area libera
FORMATS = {
    'Free area': None,
    '35 mm slide (36×24)': (36.0, 24.0),
    '35 mm strip (36×24)': (36.0, 24.0),
    '35 mm half frame (18×24)': (18.0, 24.0),
    '6×4,5 (56×41,5)': (56.0, 41.5),
    '6×6 (56×56)': (56.0, 56.0),
    '6×7 (56×69)': (56.0, 69.0),
    '6×9 (56×84)': (56.0, 84.0),
    'Minox (8×11)': (11.0, 8.0),
    'Print 9×13 (89×127)': (127.0, 89.0),
    'Print 10×15 (102×152)': (152.0, 102.0),
    'Print 13×18 (127×178)': (178.0, 127.0),
}
# etichetta -> (dpi orizzontali, dpi verticali, dpi del file)
RESOLUTIONS = {
    '300': (300, 300, 300),
    '600': (600, 600, 600),
    '1200': (1200, 1200, 1200),
    '2400 (optical, true maximum)': (2400, 2400, 2400),
    '4800 (2400×4800, horizontal interpolated)': (2400, 4800, 4800),
}
DEFAULT_RES = '2400 (optical, true maximum)'
# remembered separately for film and flatbed. Prints: 600 dpi records all the detail a
# photographic print holds (about 300 lines per inch at best); more only adds file size.
SOURCE_DEFAULTS = {'film': {'dpi': DEFAULT_RES, 'fmt': '35 mm slide (36×24)'},
                   'flatbed': {'dpi': '600', 'fmt': 'Print 10×15 (102×152)'}}
ROTATIONS = {'None': 0, '90° clockwise': -1, '180°': 2, '90° counter-clockwise': 1}  # np.rot90 k
FILE_TYPES = {'TIFF 16 bit': '.tif', 'TIFF 8 bit': '.tif', 'JPEG 8 bit': '.jpg'}
FILM_POSITIVE, FILM_NEGATIVE, FILM_NEGATIVE_RAW = 'Positive (slides)', 'Colour negative', 'Colour negative (raw)'
FILM_NEGATIVE_FINISHED = 'Colour negative (finished)'
FILM_BW_FINISHED, FILM_BW_NEGATIVE, FILM_BW_RAW = ('B&W negative (finished)', 'B&W negative',
                                                  'B&W negative (raw)')
FILM_TYPES = [FILM_POSITIVE, FILM_NEGATIVE_FINISHED, FILM_NEGATIVE, FILM_NEGATIVE_RAW,
              FILM_BW_FINISHED, FILM_BW_NEGATIVE, FILM_BW_RAW]
FILM_BW = (FILM_BW_FINISHED, FILM_BW_NEGATIVE, FILM_BW_RAW)
FILM_FINISHED = (FILM_NEGATIVE_FINISHED, FILM_BW_FINISHED)
FINISH_CONTRAST = 1.3   # densita' -> luce: 10^(1.3 x) (circa 4 stop di gamma dinamica)
NEG_TARGET = 0.6       # film base at ~60% of full scale: headroom for the unstable red channel
NEG_MAX_GAIN = 14.5    # exposure struct limit is 0xee48 (x14.9)
NEG_CACHE_S = 15 * 60


def strip_frame_mm(size):
    """(along, across) mm of one frame on a strip: across is the film's image width
    (24 for 35 mm, 56 for 120, 8 for Minox)."""
    w, h = size
    across = 24.0 if 24.0 in size else 56.0 if 56.0 in size else min(size)
    return (h if w == across else w), across


def negative_display(img):
    """Positive view of a negative preview: per-channel density stretch on the film area only."""
    a = np.asarray(img, dtype=np.float32) + 1.0
    lum = a.max(axis=2)
    # film only: above the holder level, below the bare lamp (calibration window, empty slots)
    film = (lum > max(6.0, 2.5 * float(np.median(lum)) + 2)) & (lum < 200)
    # statistics away from the film edges (half holder, half film)
    core = np.asarray(Image.fromarray(film.astype(np.uint8) * 255).filter(ImageFilter.MinFilter(9))) > 0
    if core.sum() < 100:
        return Image.fromarray(255 - np.asarray(img))
    out = np.zeros_like(a)
    for c in range(3):
        v = a[..., c][core]
        hi, lo = np.percentile(v, 99.5), np.percentile(v, 0.5)
        out[..., c] = np.log(hi / a[..., c]) / max(np.log(hi / lo), 1e-3)
    out = np.clip(out, 0, 1) ** (1 / 1.8) * 255
    out[~film] = 0
    return Image.fromarray(out.astype(np.uint8), 'RGB')


def auto_levels(img, clip=0.001):
    """Stira ogni canale tra i percentili clip e 1-clip."""
    luts = []
    n = img.width * img.height
    for ch in range(3):
        hist = img.histogram()[ch * 256:(ch + 1) * 256]
        lo, hi, acc = 0, 255, 0
        for i, c in enumerate(hist):
            acc += c
            if acc > n * clip:
                lo = i
                break
        acc = 0
        for i in range(255, -1, -1):
            acc += hist[i]
            if acc > n * clip:
                hi = i
                break
        if hi <= lo:
            lo, hi = 0, 255
        luts += [min(255, max(0, round((v - lo) * 255 / (hi - lo)))) for v in range(256)]
    return img.point(luts)


class Frame:
    """Area da scansionare, in unita' dello scanner (1/2400")."""
    def __init__(self, x, y, w, h):
        self.x, self.y, self.w, self.h = x, y, w, h

    def label(self):
        return '%.1f×%.1f mm @ %.1f, %.1f' % (self.w / MM, self.h / MM, self.x / MM, self.y / MM)


LUMINAR_HELP = [
    ('h1', 'Editing the scans in Luminar Neo'),
    ('p', 'Everything below is in the Edit view. Curves are in the Develop tool (Essentials): the '
          'white dot edits all channels, the red, green and blue dots one channel each. White '
          'balance (Temperature, Tint and the eyedropper) is in Develop too.'),
    ('p', 'Edit one frame, then apply it to the whole roll: in the Catalog select the edited '
          'frame and the others, right-click > Adjustments > Sync Adjustments (Shift+Cmd+S). '
          'Crop is not synced. The app uses the same inversion for every frame of a batch, so '
          'the settings carry over well.'),
    ('h2', 'Positive (slides)'),
    ('p', 'Nothing to invert. Correct white balance, contrast and saturation as with any photo.'),
    ('h2', 'Colour negative (finished)  /  B&W negative (finished)'),
    ('p', 'Already a positive with normal contrast. Only the usual touches:'),
    ('li', 'Develop > white balance eyedropper on a white or neutral grey (indoor shots may '
           'keep a slight purple cast).'),
    ('li', 'Exposure, contrast, saturation to taste; Enhance AI works well here.'),
    ('h2', 'Colour negative  /  B&W negative'),
    ('p', 'Already inverted, but deliberately flat (log-encoded): the whole tonal range is '
          'kept for you to shape.'),
    ('li', 'Develop > Curves (white dot): drag the black point and the white point in to where '
           'the histogram starts and ends.'),
    ('li', 'Add a gentle S curve, or raise Contrast / Smart Contrast: this makes the biggest '
           'difference.'),
    ('li', 'Colour film: white balance eyedropper on a neutral grey, then a little more '
           'saturation (or Enhance AI).'),
    ('h2', 'Colour negative (raw)'),
    ('p', 'The exposed negative, not inverted. To invert it in Luminar Neo:'),
    ('li', 'Develop > Curves, white dot: drag the bottom-left point to the top-left and the '
           'top-right point to the bottom-right. The picture turns positive with a blue-cyan '
           'cast (the orange mask, inverted).'),
    ('li', 'Red, green and blue dots in turn: move each channel\'s two end points in to the edges '
           'of that channel\'s histogram. The cast goes away.'),
    ('li', 'The result is flat: add an S curve, then white balance and saturation.'),
    ('p', 'This is slower and colour is harder to get right than choosing Colour negative or '
          'Colour negative (finished) in the app.'),
    ('h2', 'B&W negative (raw)'),
    ('p', 'The negative in greyscale, not inverted. To invert it in Luminar Neo:'),
    ('li', 'Develop > Curves, white dot: drag the bottom-left point to the top-left and the '
           'top-right point to the bottom-right.'),
    ('li', 'Move the two end points in to the edges of the histogram, then add an S curve for '
           'contrast.'),
    ('h2', 'Tips'),
    ('li', 'Frames scanned upside down: rotate them in the app (Rotation) before scanning, '
           'or in Luminar Neo with Crop & Rotate (one frame at a time).'),
    ('li', 'Black-and-white files are single-channel greyscale TIFF: the tonal tools work as '
           'usual, colour tools have no effect.'),
    ('li', 'Menu and tool names can move a little between Luminar Neo updates.'),
]


class App:
    def __init__(self, root):
        self.root = root
        root.title('CanoScan 8000F')
        self.scanner = Scanner()
        self.jobs = queue.Queue()
        self.events = queue.Queue()
        self.cancel_flag = threading.Event()
        self.busy = False
        self.preview_img = None      # PIL, a PREVIEW_DPI (con livelli, solo per vederla)
        self.preview_raw = None      # PIL grezza, per il rilevamento
        self.photo = None
        self.scale = 1.0             # pixel canvas per pixel anteprima
        self.frames = []
        self.selected = None
        self.drag = None
        self._build_ui()
        self._load_session()
        self._fit_window()
        threading.Thread(target=self._worker, daemon=True).start()
        root.after(100, self._poll)
        root.protocol('WM_DELETE_WINDOW', self._quit)
        if root.tk.call('tk', 'windowingsystem') == 'aqua':
            root.createcommand('::tk::mac::Quit', self._quit)  # Cmd-Q, Dock: park the carriage too

    # ------------------------------------------------------------------ UI
    def _build_ui(self):
        root = self.root
        main = ttk.Frame(root, padding=6)
        main.pack(fill='both', expand=True)
        self.canvas = tk.Canvas(main, bg='#202020', highlightthickness=0, cursor='crosshair')
        self.canvas.pack(side='left', fill='both', expand=True)
        self.canvas.bind('<Configure>', lambda e: self._redraw())
        self.canvas.bind('<ButtonPress-1>', self._on_press)
        self.canvas.bind('<B1-Motion>', self._on_drag)
        self.canvas.bind('<ButtonRelease-1>', self._on_release)
        root.bind('<BackSpace>', lambda e: self._delete_frame())
        root.bind('<Delete>', lambda e: self._delete_frame())

        menubar = tk.Menu(root)
        helpmenu = tk.Menu(menubar, name='help', tearoff=0)
        helpmenu.add_command(label='Editing the scans in Luminar Neo…',
                             command=self._luminar_help)
        menubar.add_cascade(label='Help', menu=helpmenu)
        root.config(menu=menubar)

        side = ttk.Frame(main, padding=(10, 0, 0, 0), width=300)
        side.pack(side='right', fill='y')

        box = ttk.LabelFrame(side, text='Original', padding=6)
        box.pack(fill='x', pady=4)
        self.source = tk.StringVar(value='film')
        self._cur_source = 'film'
        self._per_source = {k: dict(v) for k, v in SOURCE_DEFAULTS.items()}
        self._loading = False
        self.source.trace_add('write', lambda *a: self._source_changed())
        ttk.Radiobutton(box, text='Film / slides (lid lamp)', value='film',
                        variable=self.source).pack(anchor='w')
        ttk.Radiobutton(box, text='Flatbed (documents, prints)', value='flatbed',
                        variable=self.source).pack(anchor='w')
        row = ttk.Frame(box)
        row.pack(fill='x', pady=(4, 0))
        ttk.Label(row, text='Film').pack(side='left')
        self.film = tk.StringVar(value=FILM_POSITIVE)
        ttk.Combobox(row, textvariable=self.film, values=FILM_TYPES, width=20,
                     state='readonly').pack(side='left', padx=4, fill='x', expand=True)
        ttk.Button(row, text='?', width=2, command=self._luminar_help).pack(side='left')
        self.film.trace_add('write', lambda *a: self._update_display())
        self.btn_preview = ttk.Button(box, text='Preview', command=self._preview)
        self.btn_preview.pack(fill='x', pady=(6, 0))
        row = ttk.Frame(box)
        row.pack(fill='x', pady=(4, 0))
        self.btn_detect = ttk.Button(row, text='Detect frames', command=self._detect)
        self.btn_detect.pack(side='left', expand=True, fill='x')
        self.autodetect = tk.BooleanVar(value=True)
        ttk.Checkbutton(row, text='after preview', variable=self.autodetect).pack(side='left')

        box = frames_box = ttk.LabelFrame(side, text='Frames', padding=6)
        ttk.Label(box, text='Format').pack(anchor='w')
        self.fmt = tk.StringVar(value='35 mm slide (36×24)')
        ttk.Combobox(box, textvariable=self.fmt, values=list(FORMATS), state='readonly').pack(fill='x')
        row = ttk.Frame(box)
        row.pack(fill='x', pady=4)
        self.vertical = tk.BooleanVar(value=False)
        ttk.Checkbutton(row, text='Portrait', variable=self.vertical).pack(side='left')
        ttk.Label(row, text='  margin mm').pack(side='left')
        self.margin = tk.DoubleVar(value=1.0)
        ttk.Spinbox(row, from_=0, to=10, increment=0.5, width=5, textvariable=self.margin).pack(side='left')
        ttk.Label(box, text='Click the preview to add a frame.\nDrag a frame to move it.\n'
                            'In "Free area" drag to draw.\n⌫ deletes the selected frame.',
                  foreground='#666').pack(anchor='w', pady=(0, 4))
        self.listbox = tk.Listbox(box, height=8, exportselection=False)
        self.listbox.bind('<<ListboxSelect>>', self._on_list_select)
        row = ttk.Frame(box)
        row.pack(side='bottom', fill='x', pady=(4, 0))
        self.listbox.pack(fill='both', expand=True)
        ttk.Button(row, text='Delete', command=self._delete_frame).pack(side='left', expand=True, fill='x')
        ttk.Button(row, text='Clear', command=self._clear_frames).pack(side='left', expand=True, fill='x')

        box = scan_box = ttk.LabelFrame(side, text='Scan', padding=6)
        grid = ttk.Frame(box)
        grid.pack(fill='x')
        ttk.Label(grid, text='Resolution (dpi)').grid(row=0, column=0, sticky='w')
        self.dpi = tk.StringVar(value=DEFAULT_RES)
        ttk.Combobox(grid, textvariable=self.dpi, values=list(RESOLUTIONS), width=24,
                     state='readonly').grid(row=0, column=1, sticky='e')
        ttk.Label(grid, text='Rotation').grid(row=1, column=0, sticky='w')
        self.rotation = tk.StringVar(value='None')
        ttk.Combobox(grid, textvariable=self.rotation, values=list(ROTATIONS), width=13,
                     state='readonly').grid(row=1, column=1, sticky='e')
        grid.columnconfigure(1, weight=1)
        self.mirror = tk.BooleanVar(value=False)
        ttk.Checkbutton(box, text='Mirror (emulsion side up)', variable=self.mirror).pack(anchor='w')
        self.neutral = tk.BooleanVar(value=True)
        ttk.Checkbutton(box, text='Remove lamp colour cast (film)',
                        variable=self.neutral).pack(anchor='w')
        self.levels = tk.BooleanVar(value=False)
        ttk.Checkbutton(box, text='Auto levels (off for post-processing)',
                        variable=self.levels).pack(anchor='w')
        self.dust = tk.BooleanVar(value=False)
        ttk.Checkbutton(box, text='Remove dust (infrared pass; colour film only)',
                        variable=self.dust, command=self._dust_warning).pack(anchor='w')
        ttk.Label(box, text='⚠ Not for black-and-white silver film or Kodachrome',
                  foreground='#a60').pack(anchor='w', padx=(20, 0))
        self.est = ttk.Label(box, text='', foreground='#666')
        self.est.pack(anchor='w')

        box = output_box = ttk.LabelFrame(side, text='Output', padding=6)
        self.outdir = tk.StringVar(value=os.path.expanduser('~/Pictures/CanoScan'))
        row = ttk.Frame(box)
        row.pack(fill='x')
        ttk.Entry(row, textvariable=self.outdir).pack(side='left', fill='x', expand=True)
        ttk.Button(row, text='…', width=3, command=self._choose_dir).pack(side='left')
        row = ttk.Frame(box)
        row.pack(fill='x', pady=(4, 0))
        ttk.Label(row, text='Prefix').pack(side='left')
        self.prefix = tk.StringVar(value='')
        ttk.Entry(row, textvariable=self.prefix, width=14).pack(side='left', padx=4)
        self.ftype = tk.StringVar(value='TIFF 16 bit')
        ttk.Combobox(row, textvariable=self.ftype, values=list(FILE_TYPES), width=10,
                     state='readonly').pack(side='left')

        self.auto_scan = None  # source of a running "Preview + detect + scan"
        self.btn_auto = ttk.Button(side, text='Preview + detect + scan', command=self._preview_scan)
        self.btn_scan = ttk.Button(side, text='Scan frames', command=self._scan)
        self.btn_cancel = ttk.Button(side, text='Cancel', command=self.cancel_flag.set, state='disabled')
        self.progress = ttk.Progressbar(side, maximum=1.0)
        self.status = ttk.Label(side, text='Ready. Press "Preview".', wraplength=280)
        # from the bottom up: the buttons and the status are always visible
        self.status.pack(side='bottom', anchor='w')
        self.progress.pack(side='bottom', fill='x', pady=6)
        self.btn_cancel.pack(side='bottom', fill='x')
        self.btn_scan.pack(side='bottom', fill='x', pady=4)
        self.btn_auto.pack(side='bottom', fill='x', pady=(10, 0))
        output_box.pack(side='bottom', fill='x', pady=4)
        scan_box.pack(side='bottom', fill='x', pady=4)
        frames_box.pack(fill='both', expand=True, pady=4)

        for v in (self.dpi, self.fmt, self.ftype):
            v.trace_add('write', lambda *a: self._update_estimate())

    def _fit_window(self):
        """Open tall enough for the whole side panel, within the screen."""
        root = self.root
        root.update_idletasks()
        room = root.maxsize()[1] - 40                  # title bar
        need = root.winfo_reqheight() + 40             # status text on a few lines
        height = min(max(need, 900), room)
        root.geometry('%dx%d' % (min(1180, root.winfo_screenwidth()), height))
        root.minsize(900, min(need - 100, room))       # the frame list gives way first

    def _luminar_help(self):
        """How to finish (or invert) each film type in Luminar."""
        win = getattr(self, '_help_win', None)
        if win is not None and win.winfo_exists():
            win.lift()
            return
        win = self._help_win = tk.Toplevel(self.root)
        win.title('Editing the scans in Luminar Neo')
        win.geometry('620x640')
        frame = ttk.Frame(win, padding=8)
        frame.pack(fill='both', expand=True)
        bar = ttk.Scrollbar(frame, orient='vertical')
        text = tk.Text(frame, wrap='word', padx=10, pady=8, relief='flat', yscrollcommand=bar.set,
                       font=('Helvetica', 13), spacing1=2, spacing3=4)
        bar.config(command=text.yview)
        bar.pack(side='right', fill='y')
        text.pack(side='left', fill='both', expand=True)
        text.tag_config('h1', font=('Helvetica', 18, 'bold'), spacing3=8)
        text.tag_config('h2', font=('Helvetica', 14, 'bold'), spacing1=12)
        text.tag_config('li', lmargin1=12, lmargin2=28)
        film, pos = self.film.get(), None
        for kind, line in LUMINAR_HELP:
            if kind == 'h2' and film in [t.strip() for t in line.split('/')]:
                pos = text.index('end-1c')  # section of the film type now selected
            text.insert('end', ('\u2022  ' if kind == 'li' else '') + line + '\n', kind)
        if pos:
            text.yview(pos)
        text.config(state='disabled')
        ttk.Button(win, text='Close', command=win.destroy).pack(pady=(0, 8))

    def _dust_warning(self):
        if self.dust.get():
            messagebox.showwarning(
                'CanoScan 8000F',
                'Dust removal works with colour film only (colour negatives and slides such as '
                'Ektachrome, Fujichrome, Agfachrome).\n\n'
                'Do not use it with black-and-white silver film or Kodachrome: their image '
                'blocks infrared, so the picture itself would be taken for dust and retouched '
                'away.\n\nChromogenic black-and-white film (C-41 process, e.g. Ilford XP2) is '
                'dye-based and works.')

    # ---------------------------------------------------------- geometria
    def _units_per_canvas_px(self):
        return UNITS / PREVIEW_DPI / self.scale

    def _to_units(self, cx, cy):
        k = self._units_per_canvas_px()
        return cx * k, cy * k

    def _to_canvas(self, ux, uy):
        k = self._units_per_canvas_px()
        return ux / k, uy / k

    def _frame_at(self, ux, uy):
        for i in range(len(self.frames) - 1, -1, -1):
            f = self.frames[i]
            if f.x <= ux <= f.x + f.w and f.y <= uy <= f.y + f.h:
                return i
        return None

    def _source_changed(self):
        """Film and flatbed keep their own resolution and format (prints: 600 dpi)."""
        new, old = self.source.get(), self._cur_source
        if new == old or self._loading:
            return
        self._per_source[old] = {'dpi': self.dpi.get(), 'fmt': self.fmt.get()}
        self._cur_source = new
        for k, v in self._per_source.get(new, SOURCE_DEFAULTS[new]).items():
            getattr(self, k).set(v)

    def _preset_size(self):
        size = FORMATS[self.fmt.get()]
        if size is None:
            return None
        w, h = size
        if self.vertical.get():
            w, h = h, w
        m = self.margin.get()
        return (w + 2 * m) * MM, (h + 2 * m) * MM

    # ---------------------------------------------------------- disegno
    def _redraw(self):
        c = self.canvas
        c.delete('all')
        if self.preview_img is None:
            c.create_text(c.winfo_width() // 2, c.winfo_height() // 2, fill='#888',
                          text='No preview')
            return
        cw, ch = max(c.winfo_width(), 50), max(c.winfo_height(), 50)
        iw, ih = self.preview_img.size
        self.scale = min(cw / iw, ch / ih)
        disp = self.preview_img.resize((int(iw * self.scale), int(ih * self.scale)),
                                       Image.Resampling.LANCZOS)
        self.photo = ImageTk.PhotoImage(disp)
        c.create_image(0, 0, anchor='nw', image=self.photo)
        for i, f in enumerate(self.frames):
            x0, y0 = self._to_canvas(f.x, f.y)
            x1, y1 = self._to_canvas(f.x + f.w, f.y + f.h)
            col = '#ffcc00' if i == self.selected else '#33aaff'
            c.create_rectangle(x0, y0, x1, y1, outline=col, width=2)
            c.create_text(x0 + 4, y0 + 2, anchor='nw', text=str(i + 1), fill=col,
                          font=('Helvetica', 12, 'bold'))

    def _refresh_list(self):
        self._save_session()
        self.listbox.delete(0, 'end')
        for i, f in enumerate(self.frames):
            self.listbox.insert('end', '%d  %s' % (i + 1, f.label()))
        if self.selected is not None:
            self.listbox.selection_set(self.selected)
        self._redraw()
        self._update_estimate()

    def _update_estimate(self):
        dpi = RESOLUTIONS[self.dpi.get()][2]
        if not self.frames:
            self.est.config(text='')
            return
        f = self.frames[self.selected if self.selected is not None else 0]
        w, h = int(f.w * dpi / UNITS), int(f.h * dpi / UNITS)
        bpp = 6 if '16' in self.ftype.get() else 3
        self.est.config(text='Frame: %d × %d pixels (%.0f MB)' % (w, h, w * h * bpp / 1e6))

    # ---------------------------------------------------------- mouse
    def _on_press(self, ev):
        if self.preview_img is None or self.busy:
            return
        ux, uy = self._to_units(ev.x, ev.y)
        i = self._frame_at(ux, uy)
        if i is not None:
            self.selected = i
            f = self.frames[i]
            self.drag = ('move', i, ux - f.x, uy - f.y)
        elif self._preset_size() is None:
            self.frames.append(Frame(ux, uy, 1, 1))
            self.selected = len(self.frames) - 1
            self.drag = ('draw', self.selected, ux, uy)
        else:
            w, h = self._preset_size()
            self.frames.append(Frame(ux - w / 2, uy - h / 2, w, h))
            self.selected = len(self.frames) - 1
            self._clamp(self.frames[-1])
            self.drag = ('move', self.selected, w / 2, h / 2)
        self._refresh_list()

    def _on_drag(self, ev):
        if not self.drag:
            return
        ux, uy = self._to_units(ev.x, ev.y)
        kind, i, a, b = self.drag
        f = self.frames[i]
        if kind == 'move':
            f.x, f.y = ux - a, uy - b
        else:
            f.x, f.y = min(a, ux), min(b, uy)
            f.w, f.h = abs(ux - a), abs(uy - b)
        self._clamp(f)
        self._redraw()

    def _on_release(self, ev):
        if self.drag and self.drag[0] == 'draw':
            f = self.frames[self.drag[1]]
            if f.w < 2 * MM or f.h < 2 * MM:
                del self.frames[self.drag[1]]
                self.selected = None
        self.drag = None
        self._refresh_list()

    def _clamp(self, f):
        f.w, f.h = min(f.w, BED_W), min(f.h, BED_H)
        f.x = min(max(0, f.x), BED_W - f.w)
        f.y = min(max(0, f.y), BED_H - f.h)

    def _on_list_select(self, ev):
        sel = self.listbox.curselection()
        self.selected = sel[0] if sel else None
        self._redraw()
        self._update_estimate()

    def _delete_frame(self):
        if self.selected is not None and not self.busy:
            del self.frames[self.selected]
            self.selected = None
            self._refresh_list()

    def _clear_frames(self):
        if not self.busy:
            self.frames, self.selected = [], None
            self._refresh_list()

    def _choose_dir(self):
        d = filedialog.askdirectory(initialdir=self.outdir.get())
        if d:
            self.outdir.set(d)

    # ---------------------------------------------------------- rilevamento
    def _detect(self):
        """Replace the frames with the detected ones; False (frames untouched) if there are none."""
        if self.preview_raw is None or self.busy:
            return False
        if self.source.get() == 'flatbed':
            found = detect_prints(self.preview_raw, PREVIEW_DPI, UNITS, self.margin.get())
        else:
            size = FORMATS[self.fmt.get()] or (36.0, 24.0)
            found = detect_frames(self.preview_raw, PREVIEW_DPI, UNITS, self.margin.get(),
                                  frame_mm=strip_frame_mm(size))
        if not found:
            self.status.config(text='No frames detected: add them by clicking the preview.')
            return False
        self.frames = [Frame(*f) for f in found]
        for f in self.frames:
            self._clamp(f)
        self.selected = None
        self._refresh_list()
        self.status.config(text='%d frame(s) detected. They are remembered for the next scans.'
                                % len(self.frames))
        return True

    def _is_negative(self):
        return self.source.get() == 'film' and self.film.get() != FILM_POSITIVE

    def _display_image(self, raw):
        return negative_display(raw) if self._is_negative() else auto_levels(raw)

    def _update_display(self):
        if self.preview_raw is not None:
            self.preview_img = self._display_image(self.preview_raw)
            self._redraw()

    # ---------------------------------------------------------- sessione
    _SETTINGS = ('source', 'fmt', 'vertical', 'margin', 'dpi', 'rotation', 'mirror', 'neutral',
                 'levels', 'outdir', 'prefix', 'ftype', 'autodetect', 'film', 'dust')

    def _save_session(self):
        try:
            os.makedirs(STATE_DIR, exist_ok=True)
            data = {k: getattr(self, k).get() for k in self._SETTINGS}
            data['frames'] = [[f.x, f.y, f.w, f.h] for f in self.frames]
            self._per_source[self.source.get()] = {'dpi': self.dpi.get(), 'fmt': self.fmt.get()}
            data['per_source'] = self._per_source
            with open(SESSION_FILE + '.tmp', 'w') as fh:
                json.dump(data, fh, indent=1)
            os.replace(SESSION_FILE + '.tmp', SESSION_FILE)
        except (OSError, tk.TclError):
            pass

    def _load_session(self):
        try:
            with open(SESSION_FILE) as fh:
                data = json.load(fh)
        except (OSError, ValueError):
            return
        self._loading = True
        for k in self._SETTINGS:
            if k in data:
                try:
                    getattr(self, k).set(data[k])
                except tk.TclError:
                    pass
        self._loading = False
        self._cur_source = self.source.get()
        for src, v in data.get('per_source', {}).items():
            if src in self._per_source and isinstance(v, dict):
                self._per_source[src].update({k: v[k] for k in ('dpi', 'fmt') if k in v})
        self.frames = [Frame(*f) for f in data.get('frames', [])]
        if os.path.exists(PREVIEW_FILE):
            try:
                self.preview_raw = Image.open(PREVIEW_FILE).convert('RGB')
                self.preview_img = self._display_image(self.preview_raw)
            except OSError:
                pass
        self._refresh_list()
        if self.frames:
            self.status.config(text='Restored %d frame(s) from last session: '
                                    'press "Scan frames" or "Preview" for a new holder.' % len(self.frames))

    # ---------------------------------------------------------- lavori
    def _set_busy(self, busy):
        self.busy = busy
        st = 'disabled' if busy else 'normal'
        self.btn_preview.config(state=st)
        self.btn_scan.config(state=st)
        self.btn_auto.config(state=st)
        self.btn_detect.config(state=st)
        self.btn_cancel.config(state='normal' if busy else 'disabled')
        if busy:
            self.cancel_flag.clear()

    def _preview(self):
        self._set_busy(True)
        self.jobs.put(('preview', self.source.get()))

    def _preview_scan(self):
        """Preview, detect the frames and scan them in one go."""
        self._preview()
        self.auto_scan = self.source.get()

    def _preview_done(self):
        source, self.auto_scan = self.auto_scan, None
        cancelled = self.cancel_flag.is_set()
        self._set_busy(False)
        self.status.config(text='Preview ready. Click the frames to scan.')
        found = (self.autodetect.get() or source is not None) and self._detect()
        self._redraw()
        if source is None:
            return
        # never scan the frames of an earlier original, nor after Cancel
        if cancelled:
            self.status.config(text='Cancelled after the preview.')
        elif source != self.source.get():
            self.status.config(text='Original changed during the preview: not scanned.')
        elif not found:
            self.status.config(text='No frames detected, nothing scanned: add them by clicking '
                                    'the preview, then press "Scan frames".')
        else:
            self._scan()

    def _scan(self):
        if not self.frames:
            messagebox.showinfo('CanoScan 8000F', 'Add at least one frame by clicking the preview.')
            return
        opts = dict(res=RESOLUTIONS[self.dpi.get()], source=self.source.get(),
                    rotation=self.rotation.get(), mirror=self.mirror.get(), levels=self.levels.get(),
                    neutral=self.neutral.get(), outdir=self.outdir.get(),
                    dust=self.dust.get() and self.source.get() == 'film',
                    prefix=self.prefix.get(), ftype=self.ftype.get(),
                    film=self.film.get() if self.source.get() == 'film' else FILM_POSITIVE,
                    margin=self.margin.get())
        frames = [Frame(f.x, f.y, f.w, f.h) for f in self.frames]
        self._set_busy(True)
        self.jobs.put(('scan', frames, opts))

    def _worker(self):
        """Thread di lavoro: unico a parlare con lo scanner."""
        post = self.events.put
        status = lambda s: post(('status', s))
        progress = lambda f: post(('progress', f))
        cancel = self.cancel_flag.is_set
        while True:
            job = self.jobs.get()
            if job[0] == 'quit':
                self.scanner.close()
                post(('closed',))
                return
            try:
                if job[0] == 'preview':
                    w, h, data = self.scanner.preview(job[1], PREVIEW_DPI, status=status,
                                                      progress=progress, cancel=cancel)
                    post(('preview', Image.frombytes('RGB', (w, h), data)))
                elif job[0] == 'scan':
                    self._do_scan(job[1], job[2], status, progress, cancel)
            except Cancelled:
                post(('done', 'Cancelled.'))
            except ScanError as e:
                post(('error', str(e)))
            except Exception as e:  # noqa: BLE001
                post(('error', '%s: %s' % (type(e).__name__, e)))

    LAMP_CACHE_S = 15 * 60  # la misura della lampada vale per 15 minuti

    def _lamp_gains(self, status, cancel):
        cached = getattr(self, '_lamp_cache', None)
        if cached and time.time() - cached[0] < self.LAMP_CACHE_S:
            return cached[1]
        status('Measuring lamp (calibration window)…')
        med, sat = self.scanner.measure_lamp(status=status, cancel=cancel)
        if min(med) < 20000 or sat > 0.05:
            self.events.put(('warn', 'Lamp measurement unreliable (medians %s): '
                                     'saving without cast removal.' % [round(m) for m in med]))
            return None
        ref = min(med)
        gains = [ref / m for m in med]
        self._lamp_cache = (time.time(), gains)
        self.events.put(('status', 'Lamp RGB %s → gains %s' % (
            [round(m) for m in med], ['%.3f' % g for g in gains])))
        return gains

    def _measure_frames(self, regions, patch, status, cancel, dpi=75):
        """Low-res pass over the frames with exposure `patch`: per-channel 99.9 percentile."""
        self.scanner.gain_patch = patch
        try:
            res = self.scanner.scan_regions(regions, dpi, 'film', status=status, cancel=cancel, bits=48)
        finally:
            self.scanner.gain_patch = {}
        px = np.concatenate([np.frombuffer(d, '>u2').reshape(-1, 3) for _, _, d in res])
        return np.percentile(px, 99.9, axis=0)

    @staticmethod
    def _exposure_patch(k):
        v = [int(min(max(x, 1.0), NEG_MAX_GAIN) * 0x1000) for x in k]
        return {2: max(v), 18: v[0], 19: v[1], 20: v[2]}

    def _negative_exposure(self, regions, status, cancel):
        """Per-channel exposure putting the film base at NEG_TARGET of full scale. The response
        drifts between sessions, so measure at x1 and then check the chosen exposure."""
        key = [list(map(round, r)) for r in regions]
        cached = getattr(self, '_neg_cache', None)
        if cached and cached[1] == key and time.time() - cached[0] < NEG_CACHE_S:
            return cached[2]
        status('Measuring negative density for exposure…')
        k = np.ones(3)
        p = self._measure_frames(regions, self._exposure_patch(k), status, cancel)
        k = k * NEG_TARGET * 65535 / np.maximum(p, 100)
        for _ in range(2):
            patch = self._exposure_patch(k)
            status('Checking exposure R %.1f G %.1f B %.1f…' % tuple(np.clip(k, 1, NEG_MAX_GAIN)))
            p = self._measure_frames(regions, patch, status, cancel)
            ratio = NEG_TARGET * 65535 / np.maximum(p, 100)
            if np.all((ratio > 0.8) & (ratio < 1.25) | (k >= NEG_MAX_GAIN) & (ratio > 1)):
                break
            k = k * ratio
        patch = self._exposure_patch(k)
        if p.max() > 0.95 * 65535:
            self.events.put(('warn', 'Negative exposure: highlights near clipping (%s).' % p.round()))
        self.events.put(('status', 'Negative exposure R %.2f G %.2f B %.2f (base %s)' % (
            patch[18] / 4096, patch[19] / 4096, patch[20] / 4096, p.round())))
        self._neg_cache = (time.time(), key, patch)
        return patch

    @staticmethod
    def _finish_negative(x):
        """Ready-to-use positive from the density image x (0..1): black and white point per
        channel for this frame (neutral shadows and highlights; the edges, which may show the
        holder, left out of the measure), density back to linear light, display gamma 2.2."""
        h, w = x.shape[:2]
        my, mx = h // 12, w // 12
        inner = x[my:h - my:2, mx:w - mx:2].reshape(-1, x.shape[-1])
        b = np.percentile(inner, 0.2, axis=0)
        t = np.percentile(inner, 99.8, axis=0)
        y = np.clip((x - b) / np.maximum(t - b, 1e-3), 0, 1)
        y = (np.power(np.float32(10.0), FINISH_CONTRAST * y) - 1) / (10 ** FINISH_CONTRAST - 1)
        return np.power(y, 1 / 2.2, dtype=np.float32)

    @staticmethod
    def _looks_negative(results):
        """Colour negative film: even the thinnest parts (film base) are strongly orange.
        Slides have near-neutral highlights. Brightest 1% inside the frames, B/R and G/R."""
        votes = 0
        for w, h, d in results:
            a = np.frombuffer(d, '>u2').reshape(h, w, 3)[h // 20:h - h // 20:2, w // 20:w - w // 20:2]
            a = a.reshape(-1, 3).astype(np.float32)
            if len(a) < 100:
                continue
            lum = a.sum(1)
            m = a[lum >= np.percentile(lum, 99)].mean(0)
            votes += 1 if (m[2] < 0.35 * m[0] and m[1] < 0.65 * m[0]) else -1
        return votes > 0

    @staticmethod
    def _negative_levels(results, frames, margin_mm, xdpi, ydpi):
        """Roll-wide per-channel film base (hi) and densest point (lo), so every frame of the
        batch gets the same inversion. hi comes from the whole crops (gaps between frames are bare
        film base), lo from inside the pictures only (the crop edges may show the holder)."""
        full, inner = [], []
        for w, h, d in results:
            a = np.frombuffer(d, '>u2').reshape(h, w, 3)
            full.append(a[::4, ::4].reshape(-1, 3))
            mx = int((margin_mm + 1.5) * xdpi / 25.4)
            my = int((margin_mm + 1.5) * ydpi / 25.4)
            if w > 2 * mx and h > 2 * my:
                inner.append(a[my:h - my:4, mx:w - mx:4].reshape(-1, 3))
        full = np.concatenate(full).astype(np.float32)
        inner = np.concatenate(inner).astype(np.float32) if inner else full
        # +2%: underexposed shadows sit right at base density and should not clip to black
        hi = np.percentile(full, 99.9, axis=0) * 1.02
        lo = np.percentile(inner, 0.05, axis=0)
        return hi + 1, np.minimum(lo + 1, hi * 0.9)

    def _do_scan(self, frames, o, status, progress, cancel):
        stamp = time.strftime('%Y%m%d_%H%M%S')  # one date_time for the whole batch
        os.makedirs(o['outdir'], exist_ok=True)
        xdpi, ydpi, fdpi = o['res']
        negative = o['film'] != FILM_POSITIVE
        grey = o['film'] in FILM_BW
        if grey and o['dust']:
            o['dust'] = False
            self.events.put(('warn', 'Dust removal is off: black-and-white silver film blocks '
                                     'infrared, the picture would be taken for dust.'))
        regions = [(f.x, f.y, f.w, f.h) for f in frames]
        gains = None
        if negative:
            self.scanner.gain_patch = self._negative_exposure(regions, status, cancel)
        elif o['neutral'] and o['source'] == 'film':
            gains = self._lamp_gains(status, cancel)
        # una sola passata del carrello per tutti i fotogrammi
        try:
            results = self.scanner.scan_regions(regions, xdpi, o['source'], status=status,
                                                progress=progress, cancel=cancel, bits=48, ydpi=ydpi)
        finally:
            self.scanner.gain_patch = {}
        ir_results = None
        if o['dust']:
            # second pass with the infrared LED over the same areas: the dust map
            ir_results = self.scanner.scan_regions(
                regions, xdpi, 'ir', status=lambda s: status('Infrared: ' + s),
                progress=progress, cancel=cancel, bits=16, ydpi=ydpi)
        if o['film'] == FILM_POSITIVE and o['source'] == 'film' and self._looks_negative(results):
            self.events.put(('warn', 'These frames look like colour negatives (orange film base), '
                                     'but Film is set to "Positive (slides)": they are saved '
                                     'uninverted. Choose "Colour negative" and scan again.'))
        neg_levels = None
        if o['film'] not in (FILM_POSITIVE, FILM_NEGATIVE_RAW, FILM_BW_RAW):
            status('Measuring film base…')
            neg_levels = self._negative_levels(results, frames, o['margin'], xdpi, ydpi)
            self.events.put(('status', 'Film base %s, densest %s' % (
                neg_levels[0].round(), neg_levels[1].round())))
        saved = []
        for n, (w, h, data) in enumerate(results, 1):
            status('[%d/%d] Processing and saving…' % (n, len(results)))
            a = np.frombuffer(data, dtype='>u2').reshape(h, w, 3).astype(np.float32)
            if ir_results:
                iw, ih, idata = ir_results[n - 1]
                ir = np.frombuffer(idata, dtype='>u2').reshape(ih, iw)
                a, mask, (dx, dy) = dust.remove_dust(a, ir, xdpi)
                h, w = a.shape[:2]
                ir_results[n - 1] = None
                self.events.put(('status', '[%d/%d] Dust: %.3f%% of the frame retouched '
                                           '(IR offset %d,%d px)' % (n, len(results),
                                                                     100 * mask.mean(), dx, dy)))
            if gains:
                a *= np.array(gains, dtype=np.float32)
            if neg_levels is not None:
                # density per channel, 0 at film base, 1 at the densest point of the roll:
                # removes the orange mask; log-encoded (flat) positive for post-processing
                hi, lo = neg_levels
                np.maximum(a, 1.0, out=a)
                a = np.log(hi / a) / np.log(hi / lo)
                a = np.clip(a, 0, 1)
                if grey:  # B&W: the three channels see the same silver image
                    a = a.mean(axis=-1, keepdims=True)
                if o['film'] in FILM_FINISHED:
                    a = self._finish_negative(a)
                a *= 65535.0
            elif grey:  # B&W raw: uninverted, one grey channel
                a = a.mean(axis=-1, keepdims=True)
            if o['levels'] and o['film'] not in FILM_FINISHED:
                lo = np.percentile(a, 0.1, axis=(0, 1))
                hi = np.percentile(a, 99.9, axis=(0, 1))
                a = (a - lo) * (65535.0 / np.maximum(hi - lo, 1))
            if xdpi != ydpi:  # 2400x4800: porta i pixel a quadrati interpolando in orizzontale
                a = np.stack([np.asarray(Image.fromarray(a[..., c], 'F').resize(
                    (w * ydpi // xdpi, h), Image.Resampling.LANCZOS)) for c in range(a.shape[-1])],
                    axis=-1)
            k = ROTATIONS[o['rotation']]
            if k:
                a = np.rot90(a, k)
            if o['mirror']:
                a = a[:, ::-1]
            a16 = np.clip(a + 0.5, 0, 65535).astype(np.uint16)
            if a16.shape[-1] == 1:
                a16 = a16[..., 0]
            del a
            path = self._next_path(o['outdir'], o['prefix'], stamp,
                                   n if len(results) > 1 else 0, FILE_TYPES[o['ftype']])
            if o['ftype'] == 'TIFF 16 bit':
                tifffile.imwrite(path, a16, photometric='minisblack' if a16.ndim == 2 else 'rgb',
                                 resolution=(fdpi, fdpi),
                                 resolutionunit='INCH', software='canoscan8000f')
            else:
                img = Image.fromarray((a16 >> 8).astype(np.uint8), 'L' if a16.ndim == 2 else 'RGB')
                if o['ftype'] == 'JPEG 8 bit':
                    img.save(path, quality=95, dpi=(fdpi, fdpi))
                else:
                    img.save(path, dpi=(fdpi, fdpi))
            saved.append(path)
            results[n - 1] = None  # libera la memoria del fotogramma salvato
            self.events.put(('status', 'Saved %s' % os.path.basename(path)))
        self.events.put(('done', 'Done: %d file(s) in %s' % (len(saved), o['outdir'])))

    @staticmethod
    def _next_path(d, prefix, stamp, frame, ext):
        """[prefix_]YYYYMMDD_HHMMSS[_NN].ext: date and time of the batch, NN = frame number
        (from 01, sorts in order) when the batch has more than one frame."""
        prefix = ''.join('_' if ch in '/:\\' else ch for ch in prefix.strip())
        stem = (prefix + '_' if prefix else '') + stamp + ('_%02d' % frame if frame else '')
        p, i = os.path.join(d, stem + ext), 2
        while os.path.exists(p):  # same batch second already used: never overwrite
            p = os.path.join(d, '%s-%d%s' % (stem, i, ext))
            i += 1
        return p

    def _poll(self):
        try:
            while True:
                ev = self.events.get_nowait()
                kind = ev[0]
                if kind == 'status':
                    self.status.config(text=ev[1])
                elif kind == 'progress':
                    self.progress['value'] = ev[1]
                elif kind == 'preview':
                    img = ev[1]
                    self.preview_raw = img
                    self.preview_img = self._display_image(img)  # solo per la visualizzazione
                    try:
                        os.makedirs(STATE_DIR, exist_ok=True)
                        img.save(PREVIEW_FILE)
                    except OSError:
                        pass
                    self._preview_done()
                elif kind == 'done':
                    self.auto_scan = None
                    self._set_busy(False)
                    self.status.config(text=ev[1])
                elif kind == 'warn':
                    messagebox.showwarning('CanoScan 8000F', ev[1])
                elif kind == 'error':
                    self.auto_scan = None
                    self._set_busy(False)
                    self.status.config(text='Error: ' + ev[1])
                    messagebox.showerror('CanoScan 8000F', ev[1])
                elif kind == 'closed':
                    self.root.destroy()
                    return
        except queue.Empty:
            pass
        self.root.after(100, self._poll)

    def _quit(self):
        if self.busy:
            if not messagebox.askyesno('CanoScan 8000F', 'A scan is running. Cancel and quit?'):
                return
            self.cancel_flag.set()
        self._save_session()
        self.status.config(text='Closing: parking the carriage…')
        self.jobs.put(('quit',))
        self.root.after(15000, self.root.destroy)  # in ogni caso


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == '__main__':
    main()
