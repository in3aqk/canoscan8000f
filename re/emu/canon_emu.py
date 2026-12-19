"""Esegue la libreria PowerPC originale Canon (CNQL2403_Library.shlb) in Unicorn.

Le funzioni Carbon importate sono sostituite da stub Python; le funzioni di trasporto
USB della libreria (SendCommand/SendRead/SendWrite) sono intercettate e girate a un
"backend": lo scanner vero (pyusb) oppure uno scanner simulato. Ogni trasferimento
viene registrato, cosi' otteniamo la sequenza esatta di comandi del driver Canon.
"""
import struct
import time, sys, os
from unicorn import Uc, UcError, UC_ARCH_PPC, UC_MODE_PPC32, UC_MODE_BIG_ENDIAN, UC_HOOK_CODE, \
    UC_HOOK_MEM_INVALID
from unicorn import ppc_const as P

HERE = os.path.dirname(os.path.abspath(__file__))
IMG = os.path.join(HERE, '..', 'image', 'CNQL2403_Library')

TOC = 0x100243e0
IMPORTS = 0x10067ff0
IMPORT_NAMES = ['FSClose', 'FindFolder', 'DisposeHandle', 'CFURLCreateWithFileSystemPath', 'FSpCreate',
                'BlockZero', 'CFBundleGetFunctionPointerForName', 'NewHandleClear', 'HLockHi',
                'TempNewHandle', 'CFBundleLoadExecutable', 'FSpDirCreate', 'FlushVol', 'CFBundleCreate',
                'Gestalt', 'FSRead', 'FSpOpenDF', 'MaxBlock', 'FSMakeFSSpec', 'FSpDelete', 'FSWrite',
                '__CFStringMakeConstantString', 'TickCount', 'HUnlock', 'TempFreeMem', 'DisposePtr',
                'RecoverHandle', 'NewPtrClear']

# funzioni della libreria che intercettiamo (indirizzo -> nome)
LIB_HOOKS = {
    0x1001a4a0: 'load_driver',
    0x1001a6c0: 'OpenUSBScannerDriver',
    0x1001a740: 'CloseUSBScannerDriver',
    0x1001a7c0: 'SendCommand',
    0x1001a840: 'SendRead',
    0x1001a8c0: 'SendWrite',
}

DISPATCH = 0x10029a7c  # theShlbDispatchTable: [0x30000, TV0, TV1, ...]
INIT_ENTRY = 0x1001b430

MEM_BASE, MEM_SIZE = 0x10000000, 0x00100000
HEAP_BASE, HEAP_SIZE = 0x20000000, 0x30000000   # 768 MB per i buffer di scansione
STACK_BASE, STACK_SIZE = 0x60000000, 0x00100000
STUB_BASE, STUB_SIZE = 0x70000000, 0x00010000
RET_MAGIC = STUB_BASE + 0xff00

GL640_NAMES = {0x82: 'BULK_SETUP', 0x83: 'EPP_ADDR', 0x84: 'EPP_READ', 0x85: 'EPP_WRITE', 0x8a: 'GPIO',
               0x8c: 'REG_WRITE', 0x8e: 'CONN_TYPE'}

class EmuStop(Exception):
    pass

class CanonEmu:
    def __init__(self, backend, log=print, trace_regs=True):
        self.backend = backend
        self.log = log
        self.trace_regs = trace_regs
        self.uc = uc = Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN)
        uc.mem_map(MEM_BASE, MEM_SIZE)
        uc.mem_map(HEAP_BASE, HEAP_SIZE)
        uc.mem_map(STACK_BASE, STACK_SIZE)
        uc.mem_map(STUB_BASE, STUB_SIZE)
        for line in open(os.path.join(IMG, 'blocks.txt')):
            name, start, size, init, _ = line.split()
            if init == 'init' and not start.startswith('EXTERNAL'):
                data = open(os.path.join(IMG, start + '.bin'), 'rb').read()
                uc.mem_write(int(start, 16), data)
        # stub per le importazioni Carbon: ogni slot IMPORTS punta a un 'blr' intercettato
        blr = struct.pack('>I', 0x4e800020)
        self.stub_names = {}
        for i, n in enumerate(IMPORT_NAMES):
            addr = STUB_BASE + 4 * i
            uc.mem_write(addr, blr)
            uc.mem_write(IMPORTS + 4 * i, struct.pack('>I', addr))
            self.stub_names[addr] = n
        uc.mem_write(IMPORTS + 4 * len(IMPORT_NAMES), struct.pack('>I', TOC))
        uc.mem_write(RET_MAGIC, blr)
        uc.hook_add(UC_HOOK_CODE, self._on_stub, begin=STUB_BASE, end=STUB_BASE + STUB_SIZE - 1)
        for a in LIB_HOOKS:
            uc.hook_add(UC_HOOK_CODE, self._on_lib, begin=a, end=a)
        uc.hook_add(UC_HOOK_MEM_INVALID, self._on_bad_mem)
        try:
            uc.reg_write(P.UC_PPC_REG_MSR, uc.reg_read(P.UC_PPC_REG_MSR) | 0x2000)  # FPU abilitata
        except UcError:
            pass
        self.heap_ptr = HEAP_BASE + 0x1000
        self.handles = {}
        self.free_blocks = {}
        self.block_size = {}
        self.record_usb = True
        self.dirs = {1: ''}
        self.files = {}
        self.t0 = time.monotonic()
        self.ctx_handle = 0x5c5c0001
        self.usb_log = []
        self.stop_reason = None
        self.trace_stubs = False
        self.call_trace = None  # insieme di prefissi di nomi da tracciare, o 'all'

    def enable_call_trace(self, which='all'):
        names = {}
        for line in open(os.path.join(IMG, 'symbols.txt')):
            p = line.split()
            if len(p) >= 4 and p[1] == 'Function' and not p[0].startswith('EXTERNAL'):
                names[int(p[0], 16)] = p[-1].replace('.debug::.', '').split('__F')[0]
        self.func_names = names
        self.call_trace = which
        for a in names:
            if a not in LIB_HOOKS:
                self.uc.hook_add(UC_HOOK_CODE, self._on_func, begin=a, end=a)

    def _on_func(self, uc, addr, size, _):
        n = self.func_names[addr]
        if self.call_trace != 'all' and not any(n.startswith(x) for x in self.call_trace):
            return
        self.log('-> %s(%s)' % (n, ', '.join('%x' % self.reg(3 + i) for i in range(3))))

    def error_code(self):
        return self.r32(self.r32(TOC - 0x7f80))

    # ---- memoria
    def r32(self, a): return struct.unpack('>I', self.uc.mem_read(a, 4))[0]
    def w32(self, a, v): self.uc.mem_write(a, struct.pack('>I', v & 0xffffffff))
    def r16(self, a): return struct.unpack('>H', self.uc.mem_read(a, 2))[0]
    def reg(self, n): return self.uc.reg_read(P.UC_PPC_REG_0 + n)
    def setreg(self, n, v): self.uc.reg_write(P.UC_PPC_REG_0 + n, v & 0xffffffff)
    def cstr(self, a, n=256):
        b = bytes(self.uc.mem_read(a, n)); return b.split(b'\0')[0].decode('mac_roman')

    def alloc(self, size, clear=True):
        size = (max(size, 1) + 15) & ~15
        free = self.free_blocks.get(size)
        if free:
            p = free.pop()
        else:
            p = self.heap_ptr
            self.heap_ptr += size
            if self.heap_ptr > HEAP_BASE + HEAP_SIZE:
                raise MemoryError('heap emulato esaurito')
        self.block_size[p] = size
        if clear:
            self.uc.mem_write(p, b'\0' * size)
        return p

    def free(self, p):
        size = self.block_size.pop(p, None)
        if size:
            self.free_blocks.setdefault(size, []).append(p)

    # ---- ritorno da una funzione intercettata
    def _ret(self, value):
        self.setreg(3, value)
        self.uc.reg_write(P.UC_PPC_REG_PC, self.uc.reg_read(P.UC_PPC_REG_LR))

    def _on_bad_mem(self, uc, access, addr, size, value, _):
        self.log('ACCESSO MEMORIA NON VALIDO a 0x%08x (pc=0x%08x)' % (addr, uc.reg_read(P.UC_PPC_REG_PC)))
        return False

    def _on_stub(self, uc, addr, size, _):
        if addr == RET_MAGIC:
            uc.emu_stop(); return
        name = self.stub_names.get(addr)
        if name is None:
            return
        a = [self.reg(3 + i) for i in range(6)]
        if self.trace_stubs and name != 'TickCount':
            self.log('   carbon %s(%s)' % (name, ', '.join('%x' % x for x in a[:4])))
        fn = getattr(self, 'c_' + name.lstrip('_'), None)
        if fn is None:
            self.log('stub non implementato: %s' % name)
            self._ret(0); return
        self._ret(fn(*a) or 0)

    def _on_lib(self, uc, addr, size, _):
        name = LIB_HOOKS[addr]
        a = [self.reg(3 + i) for i in range(4)]
        self._ret(getattr(self, 'l_' + name)(*a) or 0)

    # ---- Carbon
    def c_TickCount(self, *a): return int((time.monotonic() - self.t0) * 60) + 1000
    def c_NewPtrClear(self, size, *a): return self.alloc(size)
    def c_DisposePtr(self, p, *a):
        self.free(p); return 0
    def c_NewHandleClear(self, size, *a):
        p = self.alloc(size); h = self.alloc(4); self.w32(h, p); self.handles[p] = h; return h
    def c_TempNewHandle(self, size, err, *a):
        h = self.c_NewHandleClear(size)
        if err: self.uc.mem_write(err, b'\0\0')
        return h
    def c_RecoverHandle(self, p, *a): return self.handles.get(p, 0)
    def c_HLockHi(self, *a): return 0
    def c_HUnlock(self, *a): return 0
    def c_DisposeHandle(self, h, *a):
        if h in self.block_size:
            p = self.r32(h); self.handles.pop(p, None); self.free(p); self.free(h)
        return 0
    def c_TempFreeMem(self, *a): return HEAP_BASE + HEAP_SIZE - self.heap_ptr
    def c_MaxBlock(self, *a): return HEAP_BASE + HEAP_SIZE - self.heap_ptr
    def c_BlockZero(self, p, n, *a):
        if n: self.uc.mem_write(p, b'\0' * n)
        return 0
    def c_Gestalt(self, sel, resp, *a):
        self.log('Gestalt %r' % struct.pack('>I', sel)); return -5551 & 0xffffffff
    # File Manager virtuale: le "preferenze" del driver finiscono in emu/prefs/
    PREFS = os.path.join(HERE, 'prefs')
    def _spec_name(self, spec):
        n = self.uc.mem_read(spec + 6, 1)[0]
        return bytes(self.uc.mem_read(spec + 7, n)).decode('mac_roman').replace('/', '_').replace(':', '_')
    def _spec_path(self, spec):
        parid = self.r32(spec + 2)
        sub = self.dirs.get(parid, '')
        return os.path.join(self.PREFS, sub, self._spec_name(spec))
    def c_FindFolder(self, vref, ftype, create, pvref, pdir, *a):
        self.uc.mem_write(pvref, b'\xff\xff'); self.w32(pdir, 1); return 0
    def c_FSMakeFSSpec(self, vref, dirid, pname, spec, *a):
        n = self.uc.mem_read(pname, 1)[0]
        name = bytes(self.uc.mem_read(pname, n + 1))
        name = name.lstrip(b':') if False else name
        self.uc.mem_write(spec, struct.pack('>HI', vref & 0xffff, dirid))
        # nomi tipo ':cartella:file'
        txt = name[1:].decode('mac_roman')
        parts = [x for x in txt.split(':') if x]
        sub = self.dirs.get(dirid, '')
        if len(parts) > 1:
            sub = os.path.join(sub, *parts[:-1])
        leaf = parts[-1] if parts else ''
        did = self._dir_id(sub)
        self.w32(spec + 2, did)
        b = leaf.encode('mac_roman')
        self.uc.mem_write(spec + 6, bytes([len(b)]) + b)
        return 0 if os.path.exists(self._spec_path(spec)) else (-43 & 0xffffffff)
    def _dir_id(self, sub):
        for k, v in self.dirs.items():
            if v == sub: return k
        k = 100 + len(self.dirs); self.dirs[k] = sub; return k
    def c_FSpDirCreate(self, spec, script, pdir, *a):
        p = self._spec_path(spec); os.makedirs(p, exist_ok=True)
        rel = os.path.relpath(p, self.PREFS)
        if pdir: self.w32(pdir, self._dir_id(rel))
        return 0
    def c_FSpCreate(self, spec, *a):
        p = self._spec_path(spec); os.makedirs(os.path.dirname(p), exist_ok=True)
        if os.path.exists(p): return -48 & 0xffffffff
        open(p, 'wb').close(); return 0
    def c_FSpDelete(self, spec, *a):
        p = self._spec_path(spec)
        if os.path.exists(p): os.remove(p); return 0
        return -43 & 0xffffffff
    def c_FSpOpenDF(self, spec, perm, pref, *a):
        p = self._spec_path(spec)
        if not os.path.exists(p): return -43 & 0xffffffff
        ref = 10 + len(self.files); self.files[ref] = [p, 0]
        self.uc.mem_write(pref, struct.pack('>h', ref)); return 0
    def c_FSRead(self, ref, pcount, buf, *a):
        f = self.files.get(ref & 0xffff)
        if not f: return -51 & 0xffffffff
        n = self.r32(pcount); data = open(f[0], 'rb').read()[f[1]:f[1] + n]
        self.uc.mem_write(buf, data); f[1] += len(data); self.w32(pcount, len(data))
        return 0 if len(data) == n else (-39 & 0xffffffff)
    def c_FSWrite(self, ref, pcount, buf, *a):
        f = self.files.get(ref & 0xffff)
        if not f: return -51 & 0xffffffff
        n = self.r32(pcount); data = bytes(self.uc.mem_read(buf, n))
        old = open(f[0], 'rb').read()
        open(f[0], 'wb').write(old[:f[1]] + data + old[f[1] + n:]); f[1] += n
        return 0
    def c_FSClose(self, ref, *a):
        self.files.pop(ref & 0xffff, None); return 0
    def c_FlushVol(self, *a): return 0
    def c_CFStringMakeConstantString(self, p, *a): return p
    def c_CFURLCreateWithFileSystemPath(self, *a): return 0x0c0c0001
    def c_CFBundleCreate(self, *a): return 0x0c0c0002
    def c_CFBundleLoadExecutable(self, *a): return 1
    def c_CFBundleGetFunctionPointerForName(self, *a): return 0

    # ---- trasporto USB della libreria
    def l_load_driver(self, path, *a):
        self.log('load_driver(%r)' % self.cstr(path)); return 1
    def l_OpenUSBScannerDriver(self, desc, *a):
        self.log('OpenUSBScannerDriver'); return self.ctx_handle
    def l_CloseUSBScannerDriver(self, *a):
        self.log('CloseUSBScannerDriver'); return 0

    # chiamata a ogni richiesta USB della libreria: puo' sollevare un'eccezione per interrompere
    # una chiamata che altrimenti interrogherebbe lo scanner all'infinito (annullo, scanner fermo)
    abort_check = None
    last_bulk = 0.0

    def l_SendCommand(self, ctx, blk, *a):
        if self.abort_check:
            self.abort_check()
        rt, rq = bytes(self.uc.mem_read(blk, 2))
        wv, wi, wl = struct.unpack('>HHH', self.uc.mem_read(blk + 2, 6))
        pdata = self.r32(blk + 8)
        if rt & 0x80:
            data = self.backend.control_in(rq, wv, wi, wl)
            self.uc.mem_write(pdata, bytes(data))
            self._trace('IN ', wv, wi, bytes(data))
        else:
            data = bytes(self.uc.mem_read(pdata, wl))
            self.backend.control_out(rq, wv, wi, data)
            self._trace('OUT', wv, wi, data)
        return 0

    def l_SendRead(self, ctx, buf, plen, *a):
        n = self.r32(plen)
        data = self.backend.bulk_in(n)
        self.last_bulk = time.time()
        self.uc.mem_write(buf, bytes(data))
        if self.record_usb: self.usb_log.append(('BULK_IN', n))
        if self.trace_regs: self.log('  bulk IN  %d byte' % n)
        return 0

    def l_SendWrite(self, ctx, buf, n, *a):
        data = bytes(self.uc.mem_read(buf, n))
        self.backend.bulk_out(data)
        if self.record_usb: self.usb_log.append(('BULK_OUT', data))
        if self.trace_regs: self.log('  bulk OUT %d byte: %s%s' % (n, data[:32].hex(), '...' if n > 32 else ''))
        return 0

    # decodifica a livello di registri (indirizzo EPP + dato)
    def _trace(self, d, wv, wi, data):
        if self.record_usb: self.usb_log.append((d.strip(), wv, wi, data))
        if not self.trace_regs:
            return
        if wv == 0x83:
            self._sel = data[0]; return
        if wv == 0x85:
            self.log('  W reg[%02x] = %02x' % (getattr(self, '_sel', -1), data[0])); return
        if wv == 0x84:
            self.log('  R reg[%02x] -> %02x' % (getattr(self, '_sel', -1), data[0])); return
        self.log('  %s %s wIndex=%x %s' % (d, GL640_NAMES.get(wv, hex(wv)), wi, data.hex()))

    # ---- chiamata di una funzione PPC
    def call(self, addr, *args, toc=TOC, timeout_s=0):
        uc = self.uc
        sp = STACK_BASE + STACK_SIZE - 0x1000
        uc.reg_write(P.UC_PPC_REG_0 + 1, sp)
        self.w32(sp, 0)
        uc.reg_write(P.UC_PPC_REG_0 + 2, toc)
        for i, v in enumerate(args):
            uc.reg_write(P.UC_PPC_REG_0 + 3 + i, v & 0xffffffff)
        uc.reg_write(P.UC_PPC_REG_LR, RET_MAGIC)
        try:
            uc.emu_start(addr, RET_MAGIC, timeout=int(timeout_s * 1e6))
        except UcError as e:
            self.log('ERRORE emulazione: %s pc=0x%08x lr=0x%08x' % (e, uc.reg_read(P.UC_PPC_REG_PC),
                                                                     uc.reg_read(P.UC_PPC_REG_LR)))
            raise
        return self.reg(3)

    def api(self, index, *args, **kw):
        tv = self.r32(DISPATCH + 4 + 4 * index)
        return self.call(self.r32(tv), *args, toc=self.r32(tv + 4), **kw)

    def initialize(self):
        return self.call(INIT_ENTRY, 0)

# ---------------------------------------------------------------- backend

class SimScanner:
    """Scanner finto: registri in memoria, valori di stato letti dal dispositivo vero."""
    def __init__(self):
        self.regs = bytearray(256)
        for r, v in {0x02: 0x8c, 0x03: 0x9c, 0x04: 0x86, 0x29: 0x03, 0x2a: 0x03, 0x2e: 0x05,
                     0x64: 0x40}.items():
            self.regs[r] = v
        self.sel = 0
    def control_out(self, rq, wv, wi, data):
        if wv == 0x83: self.sel = data[0]
        elif wv == 0x85: self.regs[self.sel] = data[0]
        elif wv == 0x8c: self.regs[wi] = data[0]
    def control_in(self, rq, wv, wi, n):
        if wv == 0x84: return bytes([self.regs[self.sel]])
        if wv == 0x8a: return b'\x3f'
        if wv == 0x8e: return b'\x00'
        return bytes(n)
    def bulk_in(self, n): return bytes(n)
    def bulk_out(self, data): pass

class RealScanner:
    """Scanner vero tramite pyusb."""
    def __init__(self):
        import usb.core, usb.backend.libusb1, glob
        libs = glob.glob('/opt/homebrew/lib/libusb-1.0*.dylib') + glob.glob('/usr/local/lib/libusb-1.0*.dylib')
        be = usb.backend.libusb1.get_backend(find_library=lambda _: libs[0]) if libs else None
        self.dev = usb.core.find(idVendor=0x04a9, idProduct=0x220f, backend=be)
        if self.dev is None:
            raise RuntimeError('CanoScan 8000F non trovato')
        try:
            self.dev.set_configuration()
        except usb.core.USBError:
            pass  # gia' configurato
        import usb.util
        usb.util.claim_interface(self.dev, 0)
    def control_out(self, rq, wv, wi, data):
        self.dev.ctrl_transfer(0x40, rq, wv, wi, data, 5000)
    def control_in(self, rq, wv, wi, n):
        return bytes(self.dev.ctrl_transfer(0xc0, rq, wv, wi, n, 5000))
    def bulk_in(self, n):
        out = bytearray()
        while len(out) < n:
            out += self.dev.read(0x81, n - len(out), 20000)
        return bytes(out)
    def bulk_out(self, data):
        self.dev.write(0x02, data, 20000)
    def close(self):
        import usb.util
        try:
            usb.util.release_interface(self.dev, 0)
        finally:
            usb.util.dispose_resources(self.dev)
