// Unpacks the Canon data section and compares it with a reference image (Ghidra export).
#include "canon_data.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
    cs8000f::CanonData d(argc > 1 ? argv[1] : cs8000f::CanonData::find());
    std::ifstream f(argc > 2 ? argv[2] : "re/image/CNQL2403_Library/1001c3e0.bin", std::ios::binary);
    std::vector<unsigned char> ref((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t diff = 0;
    for (size_t i = 0; i < ref.size(); ++i)
        if (d.u8(d.base() + i) != ref[i]) {
            if (diff < 8) std::printf("diff at %08zx: %02x vs %02x\n", d.base() + i, d.u8(d.base() + i), ref[i]);
            ++diff;
        }
    std::printf("%zu bytes compared, %zu different\n", ref.size(), diff);
    std::printf("gohome table[0] = %08x, scale = %g\n", d.u32(0x1001e6b8), 0.0);
    return 0;
}
