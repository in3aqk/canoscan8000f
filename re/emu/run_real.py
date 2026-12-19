"""Esegue l'inizializzazione del driver Canon sullo scanner VERO e salva la traccia USB."""
import sys, os, time
from canon_emu import CanonEmu, RealScanner

os.makedirs('traces', exist_ok=True)
path = time.strftime('traces/init-%Y%m%d-%H%M%S.log')
f = open(path, 'w')
def log(s):
    f.write(s + '\n'); f.flush()
e = CanonEmu(RealScanner(), log=log)
if '-t' in sys.argv:
    e.enable_call_trace([x for x in sys.argv[sys.argv.index('-t') + 1].split(',')] if len(sys.argv) > sys.argv.index('-t') + 1 else 'all')
t0 = time.time()
print('init CFM ->', e.initialize())
print('API0 open ->', e.api(0, 0x10000000))
r = e.api(3, timeout_s=300)
print('API3 InitializeScanner -> %d  errore 0x%x  (%.1f s)' % (r, e.error_code(), time.time() - t0))
print('traccia:', os.path.abspath(path), '-', len(e.usb_log), 'trasferimenti')
