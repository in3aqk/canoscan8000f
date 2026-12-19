#include "asic.h"

namespace cs8000f {

void Asic::byte(uint8_t reg, uint8_t v) {
    sh_[reg] = v;
    put(reg);
}

void Asic::field(uint8_t reg, int shift, int width, unsigned v) {
    uint8_t mask = uint8_t(((1u << width) - 1) << shift);
    sh_[reg] = uint8_t((sh_[reg] & ~mask) | ((v << shift) & 0xff));
    put(reg);
}

void Asic::flag(uint8_t reg, int bit, bool on) {
    if (on)
        sh_[reg] |= uint8_t(1u << bit);
    else
        sh_[reg] &= uint8_t(~(1u << bit));
    put(reg);
}

void Asic::ramSetAddress(uint32_t addr) {
    byte(0x21, addr & 0xff);
    byte(0x22, (addr >> 8) & 0xff);
    byte(0x23, (addr >> 16) & 0xff);
}

void Asic::ramWrite(uint32_t addr, const uint8_t* data, size_t n) {
    ramSetAddress(addr);
    ramSelect();
    b_.bulkWrite(data, n);
}

void Asic::ramRead(uint32_t addr, uint8_t* data, size_t n) {
    ramSetAddress(addr);
    ramSelect();
    b_.bulkRead(data, n);
}

}  // namespace cs8000f
