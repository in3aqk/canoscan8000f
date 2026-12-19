"""Backend di scansione per il CanoScan 8000F.

Usa il driver nativo C++ (build/libcs8000f_c.dylib, interfaccia src/cs8000f.h). Con
CS8000F_DRIVER=emu usa invece il driver Canon originale nell'emulatore PowerPC
(re/emu/canon_emu.py), utile per confronto.

Unita': le coordinate sul piano sono in 1/2400 di pollice, come nel driver Canon.
"""
import ctypes
import os
import shutil
import struct
import sys
import threading
import time

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

UNITS = 2400                    # unita' per pollice
BED_W, BED_H = 0x4fc0, 0x6da0   # area massima: 8.5" x 11.7"
BYTES_PER_PIXEL = {48: 6, 24: 3, 16: 2, 8: 1}   # 16 e 8: grigi (IR)
ERR_WARMING = 0xa4
CS_CANCELLED = 0x1000
# finestrella di calibrazione nel coperchio (lampada a vista), parte centrale: x, y, w, h
LAMP_REF_AREA = (8000, 2600, 4000, 300)

ERRORS = {
    0x6b: "film adapter not found",
    0x96: "scanner busy",
    0x97: "invalid scan parameters",
    0x98: "out of memory",
    0x9b: "USB communication error",
    0xb0: "carriage locked or home sensor not reached",
    0xb2: "lamp does not light up",
    0xfc: "calibration file missing",
}


class ScanError(Exception):
    pass


class Cancelled(Exception):
    pass


class ScanStalled(ScanError):
    pass


def prefs_dir():
    """Cartella dei dati dello scanner (posizioni di riferimento del carrello)."""
    d = os.path.expanduser('~/Library/Application Support/CanoScan8000F')
    os.makedirs(d, exist_ok=True)
    ref = os.path.join(d, 'CNQ2403w.shd')
    old = os.path.join(ROOT, 're', 'emu', 'prefs', 'CanoScan 8000F', 'CNQ2403w.shd')
    if not os.path.exists(ref) and os.path.exists(old):
        shutil.copyfile(old, ref)   # scritto dal driver Canon nelle sessioni con l'emulatore
    return d


class NativeDriver:
    """Driver nativo C++ via ctypes. Ogni chiamata blocca; cancel() la interrompe."""

    def __init__(self, log):
        lib = ctypes.CDLL(os.environ.get('CS8000F_LIB') or
                          os.path.join(ROOT, 'build', 'libcs8000f_c.dylib'))
        P, U, I, S = ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_size_t
        lib.cs_open.restype = P
        lib.cs_open.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, S]
        lib.cs_close.argtypes = [P]
        lib.cs_error.restype = ctypes.c_char_p
        lib.cs_error.argtypes = [P]
        lib.cs_error_code.argtypes = [P]
        lib.cs_cancel.argtypes = [P]
        lib.cs_lamp.argtypes = [P, I, I]
        lib.cs_set_scan.argtypes = [P, U, U, U, U, U, U, U, I, U, U, U, U]
        lib.cs_calibrate.argtypes = [P, I]
        for f in ('cs_start', 'cs_end'):
            getattr(lib, f).argtypes = [P]
        lib.cs_read.restype = ctypes.c_long
        lib.cs_read.argtypes = [P, ctypes.c_char_p, S]
        self.lib, self.h = lib, None
        self.cancel_check = None
        err = ctypes.create_string_buffer(512)
        self.h = self._blocking(lambda: lib.cs_open(None, prefs_dir().encode(), err, 512))
        if not self.h:
            raise ScanError('open: %s' % err.value.decode(errors='replace'))

    def _blocking(self, call):
        """Esegue call; intanto un thread controlla cancel_check e interrompe il driver."""
        done = threading.Event()
        flag = {'cancelled': False}

        def watch():
            while not done.wait(0.2):
                if self.cancel_check and self.cancel_check():
                    flag['cancelled'] = True
                    if self.h:
                        self.lib.cs_cancel(self.h)
                    return
        t = threading.Thread(target=watch, daemon=True)
        t.start()
        try:
            return call()
        finally:
            done.set()
            t.join()

    def _check(self, what, r):
        if r < 0:
            code = self.lib.cs_error_code(self.h)
            if code == CS_CANCELLED:
                raise Cancelled()
            msg = self.lib.cs_error(self.h).decode(errors='replace')
            raise ScanError('%s: %s (0x%x)' % (what, msg, code))
        return r

    def lamp(self, source, film_byte):
        if source not in ('film', 'ir'):
            raise ScanError('the native driver does not support the flatbed yet: '
                            'choose "Film / slides (lid lamp)"')
        ir = 1 if source == 'ir' else 0
        return self._check('lamp', self._blocking(lambda: self.lib.cs_lamp(self.h, film_byte, ir))) == 1

    def set_scan(self, dpi, ydpi, x, y, w, h, bits, gains):
        e = 1 if gains else 0
        g = gains or {}
        self._check('parameters', self.lib.cs_set_scan(self.h, dpi, ydpi, x, y, w, h, bits, e,
                                                       g.get(2, 4096), g.get(18, 4096),
                                                       g.get(19, 4096), g.get(20, 4096)))

    def calibrate(self, source):
        ir = 1 if source == 'ir' else 0
        self._check('calibration', self._blocking(lambda: self.lib.cs_calibrate(self.h, ir)))

    def start(self):
        self._check('start', self._blocking(lambda: self.lib.cs_start(self.h)))

    def read(self, n):
        buf = ctypes.create_string_buffer(n)
        got = self._check('reading', self._blocking(lambda: self.lib.cs_read(self.h, buf, n)))
        return buf.raw[:got]

    def end(self):
        self._check('end', self.lib.cs_end(self.h))

    def abandon(self):
        """Dopo un errore o un annullamento: ferma la scansione (carrello a casa) e chiude."""
        if self.h:
            try:
                self.lib.cs_end(self.h)
            except Exception:
                pass
            self.close()

    def close(self):
        if self.h:
            self.lib.cs_close(self.h)
            self.h = None


class EmuDriver:
    """Driver Canon originale nell'emulatore PowerPC (riserva, per confronto)."""
    API_OPEN, API_CLOSE, API_INIT = 0, 2, 3
    API_LAMP, API_SETPARAM, API_SHADING, API_START, API_READ, API_END = 7, 9, 11, 12, 13, 14
    API_SET_GAIN, API_GET_GAIN = 20, 21
    STALL_S = 60

    def __init__(self, log):
        sys.path.insert(0, os.path.join(ROOT, 're', 'emu'))
        from canon_emu import CanonEmu, RealScanner, TOC
        self.TOC = TOC
        emu = CanonEmu(RealScanner(), log=log, trace_regs=False)
        emu.record_usb = False
        self.emu = emu
        self.cancel_check = None
        self.reading = False
        emu.initialize()
        self._check('open', emu.api(self.API_OPEN, 0x10000000))
        self._check('initialize', emu.api(self.API_INIT, timeout_s=300))
        self._param = emu.alloc(0x40)
        self._lamp = emu.alloc(16)
        self._buf, self._bufn = None, 0

        def abort_check():
            if self.cancel_check and self.cancel_check():
                raise Cancelled()
            if self.reading and time.time() - emu.last_bulk > self.STALL_S:
                raise ScanStalled('the scanner stopped sending data (no data for %d s): '
                                  'the scan was aborted by the scanner' % self.STALL_S)
        emu.abort_check = abort_check

    def _err(self):
        return self.emu.r32(self.emu.r32(self.TOC - 0x7f6c))

    def _check(self, what, r):
        if not r:
            code = self._err()
            raise ScanError('%s: %s (0x%x)' % (what, ERRORS.get(code, 'error'), code))

    def lamp(self, source, film_byte):
        emu = self.emu
        emu.uc.mem_write(self._lamp, bytes([0, 0, 0, 0 if source == 'flatbed' else 1, 0,
                                            1 if source == 'ir' else 0, 0, 0,
                                            film_byte, 0, 0, 0, 0]))
        if emu.api(self.API_LAMP, self._lamp, timeout_s=120):
            return True
        code = self._err()
        if code != ERR_WARMING:
            raise ScanError('lamp: %s (0x%x)' % (ERRORS.get(code, 'error'), code))
        return False

    def set_scan(self, dpi, ydpi, x, y, w, h, bits, gains):
        emu = self.emu
        emu.uc.mem_write(self._param, struct.pack('>8H', dpi, ydpi, x, y, w, h, 0, 0) +
                         bytes([4 if bits in (24, 48) else 2, 0, bits]) + bytes(0x20 - 19) +
                         bytes([1 if gains else 0]) + bytes(3))
        if gains:
            g = emu.alloc(0x40)
            emu.api(self.API_GET_GAIN, g)
            vals = list(struct.unpack('>22H', emu.uc.mem_read(g, 0x2c)))
            for i, v in gains.items():
                vals[i] = v
            emu.uc.mem_write(g, struct.pack('>22H', *vals))
            self._check('gain', emu.api(self.API_SET_GAIN, g))
            emu.free(g)
        self._check('parameters', emu.api(self.API_SETPARAM, self._param))

    def calibrate(self, source):
        self._check('calibration', self.emu.api(self.API_SHADING,
                                                {'film': 1, 'ir': 2}.get(source, 0), timeout_s=600))

    def start(self):
        self._check('start', self.emu.api(self.API_START, timeout_s=600))
        self.emu.last_bulk = time.time()
        self.reading = True

    def read(self, n):
        emu = self.emu
        if self._bufn < n:
            if self._buf:
                emu.free(self._buf)
            self._buf, self._bufn = emu.alloc(n), n
        if not emu.api(self.API_READ, 0, self._buf, n, timeout_s=300):
            raise ScanError('reading: 0x%x' % self._err())
        return bytes(emu.uc.mem_read(self._buf, n))

    def end(self):
        self.reading = False
        self.emu.api(self.API_END, timeout_s=120)

    def abandon(self):
        # la libreria e' rimasta a meta' di una chiamata: si butta l'emulatore
        self.reading = False
        try:
            self.emu.backend.close()
        except Exception:
            pass

    def close(self):
        try:
            self.emu.api(self.API_CLOSE, timeout_s=60)
        except Exception:
            pass
        try:
            self.emu.backend.close()
        except Exception:
            pass


class Scanner:
    """Sessione con lo scanner. Tutti i metodi sono bloccanti: chiamarli da un thread di lavoro."""

    def __init__(self, log=None):
        self._log = log or (lambda s: None)
        self.drv = None
        self.source = None      # 'film' | 'flatbed'
        self.gain_patch = {}   # indice -> valore nella struttura guadagni (API 20/21)
        self.film_byte = 4      # byte 8 della struttura lampada: 4 = positivo
        self.lock = threading.Lock()

    # ------------------------------------------------------------ base
    def connect(self, status=lambda s: None, source='film'):
        """The native driver does the film adapter; the flatbed still needs Canon's library
        in the emulator (or CS8000F_DRIVER=emu for everything)."""
        status('Opening and initializing scanner…')
        if os.environ.get('CS8000F_DRIVER') == 'emu' or source == 'flatbed':
            try:
                self.drv = EmuDriver(self._log)
            except ImportError as e:
                raise ScanError('Flatbed scanning is not in the native driver yet: it needs the '
                                'emulator (Canon driver files and the unicorn package, see '
                                'README), which is not available here (%s). For film choose '
                                '"Film / slides (lid lamp)".' % e)
        else:
            self.drv = NativeDriver(self._log)

    def _drop(self):
        """Abbandona la sessione dopo un errore: alla prossima scansione si riapre."""
        if self.drv:
            self.drv.abandon()
            self.drv = None
            self.source = None

    @property
    def connected(self):
        return self.drv is not None

    def close(self):
        if self.drv:
            self.drv.close()
            self.drv = None

    # ------------------------------------------------------------ lampada
    def prepare_lamp(self, source, status=lambda s: None, cancel=lambda: False):
        """Seleziona la sorgente e attende che la lampada sia stabile."""
        t0 = time.time()
        self.drv.cancel_check = cancel
        while not self.drv.lamp(source, self.film_byte):
            if time.time() - t0 > 300:
                raise ScanError('lamp: warm-up took too long')
            status('Warming up %s… %d s' % ({'film': 'film lamp', 'ir': 'infrared LED'}.get(
                source, 'flatbed lamp'), time.time() - t0))
            if cancel():
                raise Cancelled()
            time.sleep(1)
        self.source = source

    # ------------------------------------------------------------ scansione
    CHUNK_LINES = 32  # righe lette per chiamata al driver
    GROUP_GAP = 15 * UNITS / 25.4   # colonne di fotogrammi piu' distanti: passate separate

    def _scan_stream(self, area, dpi, ydpi, bits, source, on_rows, status, progress, cancel):
        """Una passata del carrello su area=(x, y, w, h). on_rows(first_line, data, nlines, bpl)
        riceve blocchi di righe. Ritorna (x, y, pixel per riga, righe) effettivi."""
        with self.lock:
            if self.connected and (source == 'flatbed') != isinstance(self.drv, EmuDriver) \
                    and os.environ.get('CS8000F_DRIVER') != 'emu':
                self.close()  # switch between native (film) and emulator (flatbed)
                self.source = None
            if not self.connected:
                self.connect(status, source)
            drv = self.drv
            drv.cancel_check = cancel
            try:
                self.prepare_lamp(source, status, cancel)
                x, y, w, h = (int(round(v)) for v in area)
                x, y = max(0, x), max(0, y)
                w, h = min(w, BED_W - x), min(h, BED_H - y)
                px, lines = w * dpi // UNITS, h * ydpi // UNITS
                if px < 8 or lines < 1:
                    raise ScanError('area too small')
                drv.set_scan(dpi, ydpi, x, y, w, h, bits, self.gain_patch)
                status('Calibrating…')
                drv.calibrate(source)
                status('Starting scan…')
                drv.start()
                bpl = px * BYTES_PER_PIXEL[bits]
                i = 0
                while i < lines:
                    if cancel():
                        raise Cancelled()
                    n = min(self.CHUNK_LINES, lines - i)
                    on_rows(i, drv.read(bpl * n), n, bpl)
                    i += n
                    progress(i / lines)
                    status('Scanning %d×%d dpi: line %d of %d' % (dpi, ydpi, i, lines))
                drv.end()
            except BaseException:
                # stato del driver non affidabile: carrello a casa, si riapre alla prossima
                self._drop()
                raise
            finally:
                drv.cancel_check = None
            return x, y, px, lines

    def scan(self, area, dpi, source='film', status=lambda s: None, progress=lambda f: None,
             cancel=lambda: False, bits=24, ydpi=None):
        """Scansiona area=(x, y, w, h) in 1/2400" a dpi, bits 24 o 48 (colore) o 16 (grigio).
        source 'ir': LED infrarosso della pellicola (bits=16): mappa di polvere e graffi.
        Ritorna (larghezza, altezza, bytes RGB o grigi: 8 o 16 bit big-endian per campione)."""
        out = bytearray()
        _, _, px, lines = self._scan_stream(area, dpi, ydpi or dpi, bits, source,
                                            lambda i, d, n, bpl: out.extend(d),
                                            status, progress, cancel)
        return px, lines, bytes(out)

    def scan_regions(self, regions, dpi, source='film', status=lambda s: None,
                     progress=lambda f: None, cancel=lambda: False, bits=48, ydpi=None):
        """Scansiona piu' aree con il minimo di passate del carrello: le aree che stanno nella
        stessa colonna (orizzontalmente vicine) vanno in una sola passata. Cosi' un riquadro
        isolato non allarga la passata degli altri (righe larghe = lente da leggere).
        Ritorna [(larghezza, altezza, bytes)] nell'ordine di regions."""
        order = sorted(range(len(regions)), key=lambda i: regions[i][0])
        groups = []
        for i in order:
            x, _, w, _ = regions[i]
            if groups and x <= groups[-1][0] + self.GROUP_GAP:
                groups[-1][0] = max(groups[-1][0], x + w)
                groups[-1][1].append(i)
            else:
                groups.append([x + w, [i]])
        res = [None] * len(regions)
        for g, (_, idx) in enumerate(groups):
            tag = ('[pass %d/%d] ' % (g + 1, len(groups))) if len(groups) > 1 else ''
            out = self._scan_one_pass([regions[i] for i in idx], dpi, source,
                                      lambda s: status(tag + s),
                                      lambda f: progress((g + f) / len(groups)),
                                      cancel, bits, ydpi)
            for i, r in zip(idx, out):
                res[i] = r
        return res

    def _scan_one_pass(self, regions, dpi, source, status, progress, cancel, bits, ydpi):
        """Una passata sull'area che contiene tutte le regions, ritagliate al volo."""
        ydpi = ydpi or dpi
        bx0 = max(0, min(r[0] for r in regions))
        by0 = max(0, min(r[1] for r in regions))
        # +1 pixel/riga per non perdere nulla negli arrotondamenti ai bordi
        bx1 = min(BED_W, max(r[0] + r[2] for r in regions) + -(-UNITS // dpi))
        by1 = min(BED_H, max(r[1] + r[3] for r in regions) + -(-UNITS // ydpi))
        bpp = BYTES_PER_PIXEL[bits]
        # posizione di ogni area in pixel/righe dentro la passata
        crops = []
        for x, y, w, h in regions:
            c0 = int(round((max(x, bx0) - bx0) * dpi / UNITS))
            l0 = int(round((max(y, by0) - by0) * ydpi / UNITS))
            crops.append([c0, l0, int(w * dpi // UNITS), int(h * ydpi // UNITS), bytearray()])

        def on_rows(first, data, n, bpl):
            for c0, l0, cw, ch, out in crops:
                lo, hi = max(first, l0), min(first + n, l0 + ch)
                for line in range(lo, hi):
                    row = (line - first) * bpl
                    out += data[row + c0 * bpp: row + min(bpl, (c0 + cw) * bpp)]

        _, _, px, lines = self._scan_stream((bx0, by0, bx1 - bx0, by1 - by0), dpi, ydpi, bits,
                                            source, on_rows, status, progress, cancel)
        res = []
        for c0, l0, cw, ch, out in crops:
            cw = min(cw, px - c0)
            res.append((cw, len(out) // (cw * bpp), bytes(out)))
        return res

    def measure_lamp(self, area=LAMP_REF_AREA, **kw):
        """Misura la luce della lampada pellicole attraverso la finestrella di calibrazione.
        Ritorna la mediana per canale (16 bit) e la frazione di pixel saturi."""
        import numpy as np
        w, h, data = self.scan(area, 300, 'film', bits=48, **kw)
        a = np.frombuffer(data, dtype='>u2').reshape(h, w, 3)
        med = [float(np.median(a[..., c])) for c in range(3)]
        return med, float((a >= 65535).mean())

    def preview(self, source='film', dpi=75, **kw):
        return self.scan((0, 0, BED_W, BED_H), dpi, source, **kw)
