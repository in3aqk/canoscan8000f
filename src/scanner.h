// Native driver for the Canon CanoScan 8000F.
//
// Re-implements, on top of the documented register interface (asic.h), what Canon's driver
// does: initialisation, lamps, AFE/shading calibration, scan set-up, data read-out.
// Constant tables (motor ramps, CCD timing) are read from the user's Canon library (canon_data.h).
#pragma once
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "asic.h"
#include "canon_data.h"

namespace cs8000f {

struct ScanError : std::runtime_error {
    ScanError(const std::string& what, int code) : std::runtime_error(what), code(code) {}
    int code;  // Canon's error code (0x9b USB, 0xb0 carriage, ...)
};

class Scanner {
public:
    Scanner(Asic& asic, const CanonData& data);

    // InitializeScanner: carriage home, registers, gamma, motor tables, carriage unlock check
    void initialize();

    bool filmMode() const { return film_; }

private:
    // --- initialisation helpers
    void waitCarriageAtHome();
    void initialParameters();
    void writeWarmup();
    void flatbedLampOn();
    void setLampOffCount(unsigned count);
    void downloadFirstGamma();
    void downloadSecondGamma();
    void buildGoHomeMotorTable(uint32_t table, unsigned n);
    void buildGoHomeMotor() { buildGoHomeMotorTable(kGoHomeTable, kGoHomeSteps); }
    void buildShortGoHomeMotor() { buildGoHomeMotorTable(kShortGoHomeTable, kShortGoHomeSteps); }
    void detectBlackMark(int mode);
    void detectCarriageUnlock();
    void delayMs(unsigned ms) { a_.transport().sleepMs(ms); }
    [[noreturn]] void fail(const std::string& what, int code);

    // addresses of constant tables in Canon's data section
    static constexpr uint32_t kRegisterDefaults = 0x1001f938;  // initial shadow registers
    static constexpr uint32_t kGoHomeTable = 0x1001e6b8;
    static constexpr unsigned kGoHomeSteps = 0x49a;
    static constexpr uint32_t kShortGoHomeTable = 0x1001cbe0;
    static constexpr unsigned kShortGoHomeSteps = 0xd0;
    static constexpr double kMotorScale = 20.8;   // table units per motor clock

    Asic& a_;
    const CanonData& d_;
    bool film_ = false;              // film adapter (lid lamp) selected
    bool flatbedWarm_ = false;       // warm-up flags kept in the scanner's RAM ('M' / 'B')
    bool filmWarm_ = false;
    unsigned filmPwm_ = 0x320, flatbedPwm_ = 0x320;
    unsigned lampOffCount_ = 12;
    bool unlockChecked_ = false;
};

}  // namespace cs8000f
