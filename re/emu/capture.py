"""Registra una sessione completa del driver Canon sullo scanner vero, per il driver nativo.

Uscita in traces/<nome>/:
  events.jsonl  un evento per riga:
                {"k":"api","n":idx,"args":[...]}            chiamata API pubblica
                {"k":"ret","n":idx,"r":r,"err":e}           ritorno
                {"k":"fn","f":"nome"}                        funzione Canon attraversata
                {"k":"w","r":reg,"v":val} / {"k":"r","r":reg,"v":val}   registro ASIC (via EPP)
                {"k":"ci"/"co","wv":..,"wi":..,"d":hex}      altro controllo GL640
                {"k":"bo","d":hex}                           bulk OUT (tabelle, shading, gamma)
                {"k":"bi","n":len,"off":offset}              bulk IN (dati in bulk_in.bin)
                {"k":"out","api":13,"n":len,"off":offset}   dati restituiti dalla libreria (out.bin)
  bulk_in.bin, out.bin

Uso: capture.py nome --source film|flatbed scan1 [scan2 ...]
     ogni scan: dpi,ydpi,bits,x,y,w,h[,ag]   (coordinate in 1/2400"; ag = esposizione x per R,G,B 'r:g:b')
     bits 24/48 colore, 8/16 grigi; 'ir' / 'rgb' al posto di uno scan cambia sorgente (LED IR / lampada),
     'film' / 'flatbed' passa all'adattatore pellicole o al piano
"""
import argparse
import json
import os
import struct
import time

from canon_emu import CanonEmu, RealScanner, TOC

ap = argparse.ArgumentParser()
ap.add_argument('name')
ap.add_argument('--source', default='film')
ap.add_argument('--fn', default='all', help="prefissi di funzioni da tracciare ('all' o lista,separata)")
ap.add_argument('scans', nargs='*')
args = ap.parse_args()

out_dir = os.path.join('traces', args.name)
os.makedirs(out_dir, exist_ok=True)
ev = open(os.path.join(out_dir, 'events.jsonl'), 'w')
bin_in = open(os.path.join(out_dir, 'bulk_in.bin'), 'wb')
bin_out = open(os.path.join(out_dir, 'out.bin'), 'wb')


def emit(**k):
    ev.write(json.dumps(k, separators=(',', ':')) + '\n')


class Rec(RealScanner):
    sel = None

    def control_out(self, rq, wv, wi, data):
        super().control_out(rq, wv, wi, data)
        if wv == 0x83:
            self.sel = data[0]
        elif wv == 0x85:
            emit(k='w', r=self.sel, v=data[0])
        else:
            emit(k='co', wv=wv, wi=wi, d=bytes(data).hex())

    def control_in(self, rq, wv, wi, n):
        d = super().control_in(rq, wv, wi, n)
        if wv == 0x84:
            emit(k='r', r=self.sel, v=d[0])
        else:
            emit(k='ci', wv=wv, wi=wi, d=d.hex())
        return d

    def bulk_in(self, n):
        d = super().bulk_in(n)
        emit(k='bi', n=len(d), off=bin_in.tell())
        bin_in.write(d)
        return d

    def bulk_out(self, data):
        super().bulk_out(data)
        emit(k='bo', d=bytes(data).hex())


# funzioni chiamate per ogni pixel/byte: non tracciate (lentissimo e inutile)
HOT = ('DelayTime', 'delay_mini_second', 'getbyte', 'getrow', 'avmemcpy', 'incmac', 'decmac', 'get_flag', 'set_flag', 'get_value',
       'set_value', 'FUN_', '.glue', 'kNewPtr', 'kDisposePtr', 'Lineart_calculate')
e = CanonEmu(Rec(), log=lambda s: None, trace_regs=False)
e.record_usb = False
e.func_names = {}
for line in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'image',
                              'CNQL2403_Library', 'symbols.txt')):
    p = line.split()
    if len(p) >= 4 and p[1] == 'Function' and not p[0].startswith('EXTERNAL'):
        nm = p[-1].replace('.debug::.', '').split('__F')[0]
        a = int(p[0], 16)
        if a in (0x1001a4a0, 0x1001a6c0, 0x1001a740, 0x1001a7c0, 0x1001a840, 0x1001a8c0):
            continue
        if nm.startswith(HOT) or (args.fn != 'all' and not nm.startswith(tuple(args.fn.split(',')))):
            continue
        e.func_names[a] = nm
        e.uc.hook_add(__import__('unicorn').UC_HOOK_CODE,
                      lambda uc, addr, size, _: emit(k='fn', f=e.func_names[addr]), begin=a, end=a)


# attese della libreria (cicli attivi su TickCount): sostituite da un'attesa vera + evento
from unicorn import UC_HOOK_CODE as _HC


def _make_sleep(name):
    def hook(uc, addr, size, _):
        ms = e.reg(3)
        emit(k='sleep', f=name, ms=ms)
        time.sleep(ms / 1000.0)
        e._ret(0)
    return hook


e.uc.hook_add(_HC, _make_sleep('DelayTime'), begin=0x10004f20, end=0x10004f20)
e.uc.hook_add(_HC, _make_sleep('delay_mini_second'), begin=0x1000a120, end=0x1000a120)

# stato interno all'avvio della scansione: struttura parametri (r3, 0x2e byte) e variabili
# globali, per tradurre si_StartScan senza indovinare (byte di stack non inizializzati compresi)
def _dump_start(uc, addr, size, _):
    r3 = e.reg(3)
    emit(k='mem', f='si_StartScan', struct=bytes(uc.mem_read(r3, 0x2e)).hex(),
         bss=bytes(uc.mem_read(0x10067e00, 0x200)).hex(),
         bss2=bytes(uc.mem_read(0x10048c40, 0xc0)).hex(),
         data=bytes(uc.mem_read(0x1001ca70, 0xe0)).hex(),
         regs=bytes(uc.mem_read(0x1001f920, 0x118)).hex())


e.uc.hook_add(_HC, _dump_start, begin=0x10010d60, end=0x10010d60)

# orologio: ogni lettura di TickCount della libreria viene registrata (serve al replay)
_tick = e.c_TickCount
def _tick_rec(*a):
    v = _tick(*a)
    emit(k='t', v=v)
    return v
e.c_TickCount = _tick_rec


def api(n, *a, **kw):
    emit(k='api', n=n, args=list(a))
    r = e.api(n, *a, **kw)
    err = e.r32(e.r32(TOC - 0x7f6c))
    emit(k='ret', n=n, r=r, err=err)
    return r, err


t0 = time.time()
e.initialize()
api(0, 0x10000000)
api(3, timeout_s=300)
ab = e.alloc(0x200)
api(5, ab)
emit(k='ability', d=bytes(e.uc.mem_read(ab, 0x200)).hex())
g = e.alloc(0x40)
api(21, g)
emit(k='agdata', d=bytes(e.uc.mem_read(g, 0x2c)).hex())

lamp = e.alloc(16)
ir_on = False


source = args.source


def set_lamp(ir):
    global ir_on
    ir_on = ir
    e.uc.mem_write(lamp, bytes([0, 0, 0, 1 if source == 'film' else 0, 0, 1 if ir else 0, 0, 0, 4, 0, 0, 0, 0]))
    emit(k='lamp', ir=ir, film=source == 'film')
    while True:
        r, err = api(7, lamp, timeout_s=120)
        if r:
            break
        if err != 0xa4:
            raise SystemExit('lampada: errore 0x%x' % err)
        time.sleep(1)
    print('%s pronta %.0fs' % ('LED IR' if ir else 'lampada', time.time() - t0), flush=True)


set_lamp(False)

param = e.alloc(0x40)
for spec in args.scans:
    if spec in ('ir', 'rgb'):
        set_lamp(spec == 'ir')
        continue
    if spec in ('film', 'flatbed'):
        source = spec
        set_lamp(False)
        continue
    f = spec.split(',')
    dpi, ydpi, bits, x, y, w, h = (int(v) for v in f[:7])
    ag = [float(v) for v in f[7].split(':')] if len(f) > 7 else None
    if ag:
        api(21, g)
        vals = list(struct.unpack('>22H', e.uc.mem_read(g, 0x2c)))
        vals[2] = int(max(ag) * 0x1000)
        vals[18:21] = [int(v * 0x1000) for v in ag]
        e.uc.mem_write(g, struct.pack('>22H', *vals))
        api(20, g)
    e.uc.mem_write(param, struct.pack('>8H', dpi, ydpi, x, y, w, h, 0, 0) + bytes([4 if bits in (24, 48) else 2, 0, bits]) +
                   bytes(0x20 - 19) + bytes([1 if ag else 0]) + bytes(3))
    emit(k='scan', spec=spec)
    api(9, param)
    emit(k='param', d=bytes(e.uc.mem_read(param, 0x24)).hex())
    api(11, (2 if ir_on else 1) if source == 'film' else 0, timeout_s=600)
    api(12, timeout_s=600)
    px, lines = w * dpi // 2400, h * ydpi // 2400
    bpl = px * (6 if bits == 48 else 3 if bits == 24 else 2 if bits == 16 else 1)
    buf = e.alloc(bpl * 16)
    i = 0
    while i < lines:
        n = min(16, lines - i)
        r, err = api(13, 0, buf, bpl * n, timeout_s=300)
        if not r:
            raise SystemExit('lettura: errore 0x%x' % err)
        emit(k='out', n=bpl * n, off=bin_out.tell())
        bin_out.write(bytes(e.uc.mem_read(buf, bpl * n)))
        i += n
    api(14, timeout_s=120)
    e.free(buf)
    print('%s: %d x %d  (%.0fs)' % (spec, px, lines, time.time() - t0), flush=True)
api(2, timeout_s=60)
e.backend.close()
ev.close()
print('fatto', out_dir)
