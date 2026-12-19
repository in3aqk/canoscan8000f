"""Backend di scansione per il CanoScan 8000F.

Per ora usa il driver Canon originale eseguito nell'emulatore PowerPC (re/emu/canon_emu.py);
la stessa interfaccia verra' poi implementata dal driver nativo C++.

Unita': le coordinate sul piano sono in 1/2400 di pollice, come nel driver Canon.
"""
import os
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 're', 'emu'))
from canon_emu import CanonEmu, RealScanner, TOC  # noqa: E402

UNITS = 2400                    # unita' per pollice
BED_W, BED_H = 0x4fc0, 0x6da0   # area massima: 8.5" x 11.7"
ERR_WARMING = 0xa4
# finestrella di calibrazione nel coperchio (lampada a vista), parte centrale: x, y, w, h
LAMP_REF_AREA = (8000, 2600, 4000, 300)

API_OPEN, API_CLOSE, API_INIT = 0, 2, 3
API_LAMP, API_SETPARAM, API_SHADING, API_START, API_READ, API_END = 7, 9, 11, 12, 13, 14
API_SET_GAIN, API_GET_GAIN = 20, 21

ERRORS = {
    0x6b: "film adapter not found",
    0x96: "scanner busy",
    0x97: "invalid scan parameters",
    0x98: "out of memory",
    0x9b: "USB communication error",
    0xb0: "carriage locked or home sensor not reached",
    0xfc: "calibration file missing",
}


class ScanError(Exception):
    pass


class Cancelled(Exception):
    pass


class ScanStalled(ScanError):
    pass


class Scanner:
    """Sessione con lo scanner. Tutti i metodi sono bloccanti: chiamarli da un thread di lavoro."""

    def __init__(self, log=None):
        self._log = log or (lambda s: None)
        self.emu = None
        self.source = None      # 'film' | 'flatbed'
        self.gain_patch = {}   # indice -> valore nella struttura guadagni (API 20/21)
        self.film_byte = 4      # byte 8 della struttura lampada: 4 = positivo, 1 = negativo (da verificare)
        self.lock = threading.Lock()

    # ------------------------------------------------------------ base
    def _err(self):
        return self.emu.r32(self.emu.r32(TOC - 0x7f6c))

    def _check(self, what, r):
        if not r:
            code = self._err()
            raise ScanError('%s: %s (0x%x)' % (what, ERRORS.get(code, 'error'), code))

    def connect(self, status=lambda s: None):
        status('Opening scanner…')
        emu = CanonEmu(RealScanner(), log=self._log, trace_regs=False)
        emu.record_usb = False
        self.emu = emu
        emu.initialize()
        self._check('open', emu.api(API_OPEN, 0x10000000))
        status('Initializing (carriage and lamp)…')
        self._check('initialize', emu.api(API_INIT, timeout_s=300))
        self._param = emu.alloc(0x40)
        self._lamp = emu.alloc(16)

    def _drop(self):
        """Abbandona l'emulatore senza parlare con la libreria (stato interno non affidabile)."""
        if self.emu:
            try:
                self.emu.backend.close()
            except Exception:
                pass
            self.emu = None
            self.source = None

    @property
    def connected(self):
        return self.emu is not None

    def close(self):
        if self.emu:
            try:
                self.emu.api(API_CLOSE, timeout_s=60)
            except Exception:
                pass
            try:
                self.emu.backend.close()
            except Exception:
                pass
            self.emu = None

    # ------------------------------------------------------------ lampada
    def prepare_lamp(self, source, status=lambda s: None, cancel=lambda: False):
        """Seleziona la sorgente e attende che la lampada sia stabile."""
        emu = self.emu
        emu.uc.mem_write(self._lamp, bytes([0, 0, 0, 1 if source == 'film' else 0, 0, 0, 0, 0,
                                            self.film_byte, 0, 0, 0, 0]))
        t0 = time.time()
        while True:
            if emu.api(API_LAMP, self._lamp, timeout_s=120):
                break
            code = self._err()
            if code != ERR_WARMING:
                raise ScanError('lamp: %s (0x%x)' % (ERRORS.get(code, 'error'), code))
            if time.time() - t0 > 300:
                raise ScanError('lamp: warm-up took too long')
            status('Warming up %s lamp… %d s' % ('film' if source == 'film' else 'flatbed',
                                                      time.time() - t0))
            if cancel():
                raise Cancelled()
            time.sleep(1)
        self.source = source

    # ------------------------------------------------------------ scansione
    CHUNK_LINES = 32  # righe lette per chiamata al driver (meno chiamate all'emulatore)
    STALL_S = 60      # senza dati per tanto durante la lettura: lo scanner ha interrotto
    GROUP_GAP = 15 * UNITS / 25.4   # colonne di fotogrammi piu' distanti: passate separate

    def _scan_stream(self, area, dpi, ydpi, bits, source, on_rows, status, progress, cancel):
        """Una passata del carrello su area=(x, y, w, h). on_rows(first_line, data, nlines, bpl)
        riceve blocchi di righe. Ritorna (x, y, pixel per riga, righe) effettivi."""
        with self.lock:
            if not self.connected:
                self.connect(status)
            self.prepare_lamp(source, status, cancel)
            emu = self.emu
            x, y, w, h = (int(round(v)) for v in area)
            x, y = max(0, x), max(0, y)
            w, h = min(w, BED_W - x), min(h, BED_H - y)
            px, lines = w * dpi // UNITS, h * ydpi // UNITS
            if px < 8 or lines < 1:
                raise ScanError('area too small')
            emu.uc.mem_write(self._param, struct.pack('>8H', dpi, ydpi, x, y, w, h, 0, 0) +
                             bytes([4, 0, bits]) + bytes(0x20 - 19) +
                             bytes([1 if self.gain_patch else 0]) + bytes(3))
            if self.gain_patch:
                g = emu.alloc(0x40)
                emu.api(API_GET_GAIN, g)
                vals = list(struct.unpack('>22H', emu.uc.mem_read(g, 0x2c)))
                for i, v in self.gain_patch.items():
                    vals[i] = v
                emu.uc.mem_write(g, struct.pack('>22H', *vals))
                self._check('gain', emu.api(API_SET_GAIN, g))
                emu.free(g)
            self._check('parameters', emu.api(API_SETPARAM, self._param))
            # da qui ogni attesa nella libreria e' interrompibile
            reading = [False]

            def abort_check():
                if cancel():
                    raise Cancelled()
                if reading[0] and time.time() - emu.last_bulk > self.STALL_S:
                    raise ScanStalled('the scanner stopped sending data (no data for %d s): '
                                      'the scan was aborted by the scanner' % self.STALL_S)
            emu.abort_check = abort_check
            aborted = True
            try:
                status('Calibrating…')
                self._check('calibration', emu.api(API_SHADING, 1 if source == 'film' else 0,
                                                    timeout_s=600))
                status('Starting scan…')
                self._check('start', emu.api(API_START, timeout_s=600))
            except (Cancelled, ScanStalled):
                emu.abort_check = None
                self._drop()
                raise
            bpl = px * (6 if bits == 48 else 3)
            buf = emu.alloc(bpl * self.CHUNK_LINES)
            try:
                emu.last_bulk = time.time()
                reading[0] = True
                i = 0
                while i < lines:
                    if cancel():
                        raise Cancelled()
                    n = min(self.CHUNK_LINES, lines - i)
                    if not emu.api(API_READ, 0, buf, bpl * n, timeout_s=300):
                        raise ScanError('reading line %d: 0x%x' % (i, self._err()))
                    on_rows(i, bytes(emu.uc.mem_read(buf, bpl * n)), n, bpl)
                    i += n
                    progress(i / lines)
                    status('Scanning %d×%d dpi: line %d of %d' % (dpi, ydpi, i, lines))
                aborted = False
            finally:
                emu.abort_check = None
                if aborted:
                    # la libreria e' rimasta a meta' di una chiamata: si butta l'emulatore e alla
                    # prossima scansione si riapre lo scanner (InitializeScanner riporta a casa)
                    self._drop()
                else:
                    emu.api(API_END, timeout_s=120)
                    emu.free(buf)
            return x, y, px, lines

    def scan(self, area, dpi, source='film', status=lambda s: None, progress=lambda f: None,
             cancel=lambda: False, bits=24, ydpi=None):
        """Scansiona area=(x, y, w, h) in 1/2400" a dpi, bits 24 o 48.
        Ritorna (larghezza, altezza, bytes RGB: 8 bit per canale, o 16 bit big-endian)."""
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
        bpp = 6 if bits == 48 else 3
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
