// Constant tables of the scanner (motor ramps, CCD timing, defaults) read at run time from the
// user's own copy of Canon's driver library (CNQL2403_Library.shlb, a PowerPC PEF container).
// Nothing of Canon's is stored in this project: the data section is unpacked in memory and
// looked up by the addresses the library itself uses.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cs8000f {

class CanonData {
public:
    // path: CNQL2403_Library.shlb. Throws std::runtime_error if it is not the expected file.
    explicit CanonData(const std::string& path);

    // Default locations searched when no path is given (vendor/ in the source tree,
    // ~/Library/Application Support/CanoScan8000F/).
    static std::string find();

    uint32_t base() const { return base_; }
    bool contains(uint32_t addr, size_t n = 1) const {
        return addr >= base_ && addr - base_ + n <= data_.size();
    }
    uint8_t u8(uint32_t addr) const;
    uint16_t u16(uint32_t addr) const;   // big endian, as on the PowerPC
    uint32_t u32(uint32_t addr) const;
    double f64(uint32_t addr) const;
    const uint8_t* ptr(uint32_t addr, size_t n) const;

private:
    uint32_t base_ = 0;
    std::vector<uint8_t> data_;
};

}  // namespace cs8000f
