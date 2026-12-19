"""Scansione di prova con il driver Canon emulato sullo scanner VERO.

Uso: run_scan.py [--film|--flatbed] [--dpi N] [--area x,y,w,h (in 1/2400")] [--out file.png]
"""
import argparse, os, struct, subprocess, sys, time
from canon_emu import CanonEmu, RealScanner

ap = argparse.ArgumentParser()
ap.add_argument('--flatbed', action='store_true')
ap.add_argument('--dpi', type=int, default=75)
ap.add_argument('--area', default='0,0,20416,28064')
ap.add_argument('--out', default='scans/prova.png')
ap.add_argument('--trace-carbon', action='store_true')
args = ap.parse_args()

os.makedirs('traces', exist_ok=True); os.makedirs(os.path.dirname(args.out) or '.', exist_ok=True)
logf = open(time.strftime('traces/scan-%Y%m%d-%H%M%S.log'), 'w')
def log(s): logf.write(s + '\n')

e = CanonEmu(RealScanner(), log=log)
e.enable_call_trace(['si_', 'FAU', 'Book_', 'lamp_', 'Lamp', 'start_scanning', 'SetScanCondition',
                     'DesignCalibration', 'SetCalibrationData', 'CalculateShading', 'read_shading',
                     'move_to', 'detect_', 'EndScan', 'motor_move', 'AFE', 'CheckFAU'])
e.trace_stubs = args.trace_carbon
t0 = time.time()
def step(name, r):
    print('%-28s -> %d  err=0x%x  (%.1f s)' % (name, r, e.error_code(), time.time() - t0), flush=True)
    return r

e.initialize()
step('open', e.api(0, 0x10000000))
step('InitializeScanner', e.api(3, timeout_s=300))

# API7: sorgente e lampada. byte3 = 1 pellicola / 0 piano, byte8 = 4 colore
lamp = e.alloc(16)
e.uc.mem_write(lamp, bytes([0, 0, 0, 0 if args.flatbed else 1, 0, 0, 0, 0, 4, 0, 0, 0, 0]))
deadline = time.time() + 300
while True:
    r = e.api(7, lamp, timeout_s=120)
    err = e.error_code() if r == 0 else 0
    lasterr = e.r32(e.r32(0x100243e0 - 0x7f6c))
    if r == 1:
        step('lampada pronta', r); break
    if lasterr != 0xa4 or time.time() > deadline:
        step('lampada ERRORE 0x%x' % lasterr, r); sys.exit(1)
    print('  riscaldamento lampada... (%.0f s)' % (time.time() - t0), flush=True)
    time.sleep(2)

x, y, w, h = (int(v) for v in args.area.split(','))
sp = e.alloc(0x40)
p = struct.pack('>HHHHHHHH', args.dpi, args.dpi, x, y, w, h, 0, 0) + bytes([4, 0, 0x18]) + bytes(0x24 - 19)
e.uc.mem_write(sp, p)
if not step('SetParameter', e.api(9, sp)):
    sys.exit(1)
src = e.r32(e.r32(0x100243e0 - 0x7f64))  # copia interna dei parametri
px, lines = w * args.dpi // 2400, h * args.dpi // 2400
print('  immagine attesa: %d x %d pixel' % (px, lines))

if not step('Calibrazione (shading)', e.api(11, 0 if args.flatbed else 1, timeout_s=600)):
    sys.exit(1)
if not step('StartScan', e.api(12, timeout_s=600)):
    sys.exit(1)
bpl = px * 3
buf = e.alloc(bpl)
img = bytearray()
for i in range(lines):
    r = e.api(13, 0, buf, bpl, timeout_s=120)
    if not r:
        step('lettura riga %d' % i, r); break
    img += e.uc.mem_read(buf, bpl)
    if i % 50 == 0:
        print('  riga %d/%d (%.1f s)' % (i, lines, time.time() - t0), flush=True)
step('EndScan', e.api(14, timeout_s=120))
got = len(img) // bpl
ppm = args.out.rsplit('.', 1)[0] + '.ppm'
with open(ppm, 'wb') as f:
    f.write(b'P6\n%d %d\n255\n' % (px, got)); f.write(img[:got * bpl])
subprocess.run(['sips', '-s', 'format', 'png', ppm, '--out', args.out], capture_output=True)
print('salvata', os.path.abspath(args.out), '%dx%d' % (px, got))
