"""Esegue init, apertura e InitializeScanner del driver Canon su uno scanner SIMULATO."""
import sys
from canon_emu import CanonEmu, SimScanner

e = CanonEmu(SimScanner())
if '-t' in sys.argv:
    e.enable_call_trace()
print('init CFM ->', e.initialize())
print('API0 open ->', e.api(0, 0x10000000))
print('API3 InitializeScanner ->', e.api(3, timeout_s=60), 'errore 0x%x' % e.error_code())
