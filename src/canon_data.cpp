#include "canon_data.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace cs8000f {

namespace {

// The data section is loaded at this address by the Code Fragment Manager in Canon's build;
// all the addresses used by this driver are relative to the library's own layout.
constexpr uint32_t kDataBase = 0x1001c3e0;
constexpr size_t kExpectedSize = 55060;

uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// PEF "pattern-initialized data": a byte code that rebuilds the section.
std::vector<uint8_t> unpackPidata(const uint8_t* p, size_t n, size_t outSize) {
    std::vector<uint8_t> out;
    out.reserve(outSize);
    const uint8_t* end = p + n;
    auto arg = [&]() -> uint32_t {
        uint32_t v = 0;
        for (;;) {
            if (p >= end) throw std::runtime_error("pidata: truncated");
            uint8_t b = *p++;
            v = (v << 7) | (b & 0x7f);
            if (!(b & 0x80)) return v;
        }
    };
    auto copy = [&](uint32_t k) {
        if (size_t(end - p) < k) throw std::runtime_error("pidata: truncated copy");
        out.insert(out.end(), p, p + k);
        p += k;
    };
    while (p < end) {
        uint8_t op = *p >> 5;
        uint32_t count = *p++ & 0x1f;
        if (count == 0) count = arg();
        switch (op) {
        case 0:  // zero fill
            out.insert(out.end(), count, 0);
            break;
        case 1:  // block copy
            copy(count);
            break;
        case 2: {  // repeated block
            uint32_t rep = arg() + 1;
            const uint8_t* blk = p;
            if (size_t(end - p) < count) throw std::runtime_error("pidata: truncated block");
            for (uint32_t i = 0; i < rep; ++i) out.insert(out.end(), blk, blk + count);
            p += count;
            break;
        }
        case 3: {  // common block interleaved with custom blocks
            uint32_t custom = arg(), rep = arg();
            const uint8_t* common = p;
            p += count;
            for (uint32_t i = 0; i < rep; ++i) {
                out.insert(out.end(), common, common + count);
                copy(custom);
            }
            out.insert(out.end(), common, common + count);
            break;
        }
        case 4: {  // zeros interleaved with custom blocks
            uint32_t custom = arg(), rep = arg();
            for (uint32_t i = 0; i < rep; ++i) {
                out.insert(out.end(), count, 0);
                copy(custom);
            }
            out.insert(out.end(), count, 0);
            break;
        }
        default:
            throw std::runtime_error("pidata: bad opcode");
        }
    }
    if (out.size() < outSize) out.resize(outSize, 0);
    return out;
}

}  // namespace

CanonData::CanonData(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open Canon library: " + path);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 40 || std::memcmp(d.data(), "Joy!peff", 8) != 0)
        throw std::runtime_error("not a PEF file: " + path);
    unsigned nsec = d[32] << 8 | d[33];
    for (unsigned i = 0; i < nsec; ++i) {
        const uint8_t* s = d.data() + 40 + 28 * i;
        uint32_t unpacked = be32(s + 12), raw = be32(s + 16), off = be32(s + 20);
        uint8_t kind = s[24];
        if (kind == 2 && data_.empty()) {  // pattern-initialized data section
            if (off + raw > d.size()) throw std::runtime_error("PEF: section out of file");
            data_ = unpackPidata(d.data() + off, raw, unpacked);
            base_ = kDataBase;
        }
    }
    if (data_.size() < kExpectedSize)
        throw std::runtime_error("unexpected Canon library version (data section not found): " + path);
}

std::string CanonData::find() {
    const char* home = std::getenv("HOME");
    std::vector<std::string> cands = {
        "vendor/extracted/CanoScan 8000F/MacOS X/ScanGear CS/English/Into Lib_CFMSupport/"
        "CNQL2403_Library.shlb",
    };
    if (const char* env = std::getenv("CS8000F_CANON_LIBRARY")) cands.insert(cands.begin(), env);
    if (home)
        cands.push_back(std::string(home) +
                        "/Library/Application Support/CanoScan8000F/CNQL2403_Library.shlb");
    for (const auto& c : cands)
        if (std::ifstream(c).good()) return c;
    throw std::runtime_error(
        "Canon driver library CNQL2403_Library.shlb not found: set CS8000F_CANON_LIBRARY or copy "
        "it to ~/Library/Application Support/CanoScan8000F/");
}

const uint8_t* CanonData::ptr(uint32_t addr, size_t n) const {
    if (!contains(addr, n)) throw std::out_of_range("CanonData: address outside data section");
    return data_.data() + (addr - base_);
}
uint8_t CanonData::u8(uint32_t a) const { return *ptr(a, 1); }
uint16_t CanonData::u16(uint32_t a) const {
    const uint8_t* p = ptr(a, 2);
    return uint16_t(p[0] << 8 | p[1]);
}
uint32_t CanonData::u32(uint32_t a) const { return be32(ptr(a, 4)); }
double CanonData::f64(uint32_t a) const {
    const uint8_t* p = ptr(a, 8);
    uint64_t v = uint64_t(be32(p)) << 32 | be32(p + 4);
    double d;
    std::memcpy(&d, &v, 8);
    return d;
}

}  // namespace cs8000f
