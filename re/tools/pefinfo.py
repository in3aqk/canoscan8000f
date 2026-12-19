"""Elenca sezioni, import ed export di un file PEF (Code Fragment Manager, PowerPC)."""
import struct, sys

def cstr(b, o):
    return b[o:b.index(b'\0', o)].decode('mac_roman')

def parse(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'Joy!peff', 'non PEF'
    nsec = struct.unpack('>H', d[32:34])[0]
    secs = []
    for i in range(nsec):
        o = 40 + 28 * i
        name, addr, exe, init, raw, cont, kind, share, align = struct.unpack('>iIIIIIBBB', d[o:o + 27])
        secs.append(dict(addr=addr, exe=exe, init=init, raw=raw, off=cont, kind=kind))
    ldr = next(s for s in secs if s['kind'] == 4)
    L = ldr['off']
    (mainSec, mainOff, initSec, initOff, termSec, termOff, nLibs, nImp, nRelSec, relInstrOff,
     strOff, hashOff, hashPow, nExp) = struct.unpack('>iIiIiIIIIIIIII', d[L:L + 56])
    strs = L + strOff
    libs = []
    for i in range(nLibs):
        o = L + 56 + 24 * i
        nameOff, oldV, curV, impCount, firstImp = struct.unpack('>IIIII', d[o:o + 20])
        libs.append((cstr(d, strs + nameOff), firstImp, impCount))
    impBase = L + 56 + 24 * nLibs
    imports = []
    for i in range(nImp):
        w = struct.unpack('>I', d[impBase + 4 * i:impBase + 4 * i + 4])[0]
        imports.append(cstr(d, strs + (w & 0xffffff)))
    # tabella hash -> chiavi -> simboli esportati
    hashTab = L + hashOff
    keyTab = hashTab + 4 * (1 << hashPow)
    symTab = keyTab + 4 * nExp
    exports = []
    for i in range(nExp):
        key = struct.unpack('>I', d[keyTab + 4 * i:keyTab + 4 * i + 4])[0]
        nlen = key >> 16
        cls_name, val, sec = struct.unpack('>IIh', d[symTab + 10 * i:symTab + 10 * i + 10])
        name = d[strs + (cls_name & 0xffffff):strs + (cls_name & 0xffffff) + nlen].decode('mac_roman')
        exports.append((name, cls_name >> 24, sec, val))
    return secs, libs, imports, exports, (mainSec, mainOff, initSec, initOff)

if __name__ == '__main__':
    secs, libs, imports, exports, ep = parse(sys.argv[1])
    for i, s in enumerate(secs): print('sec', i, s)
    print('main/init', ep)
    for l in libs: print('lib', l)
    print('imports', len(imports))
    for e in sorted(exports, key=lambda e: e[3]): print('export %-50s class=%d sec=%d off=0x%x' % e)
