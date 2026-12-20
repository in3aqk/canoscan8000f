#include "scanner.h"

#include <cmath>

namespace cs8000f {

namespace {
constexpr int kErrUsb = 0x9b;
constexpr int kErrCarriage = 0xb0;
constexpr uint8_t kWatchdogDead = 0x84;   // watchdog value meaning the chip stopped answering
constexpr uint8_t kWatchdogPowerOn = 0x07;
}  // namespace

Scanner::Scanner(Asic& asic, const CanonData& data) : a_(asic), d_(data) {
    // Canon starts from a table of register values; the shadow copy must match it so that
    // the first field updates produce the same bytes.
    for (unsigned r = 0; r < 256; ++r) a_.preset(uint8_t(r), d_.u8(kRegisterDefaults + r));
    lampSelected_ = d_.u32(0x1001f930) != 0;
    flatbedPwm_ = d_.u16(0x1001f934);
    filmPwm_ = d_.u16(0x1001f936);
    irPwmLater_ = d_.u32(0x1001f924) != 0;
    varosPwm_ = d_.u16(0x1001f928);
}

void Scanner::fail(const std::string& what, int code) {
    try {
        a_.errorBlink(true);
    } catch (...) {
    }
    throw ScanError(what, code);
}

// ------------------------------------------------------------------ initialisation
void Scanner::initialize() {
    a_.motorTest(false);
    delayMs(100);
    waitCarriageAtHome();
    a_.motorTest(false);
    initialParameters();
    bool powerOn = false;
    if (a_.watchdog() == kWatchdogPowerOn) {
        a_.setWatchdog(8);
        powerOn = true;
    }
    if (powerOn || !unlockChecked_) {
        detectCarriageUnlock();
        unlockChecked_ = true;
    }
}

void Scanner::waitCarriageAtHome() {
    for (int i = 0; i < int(1000 * returnSlowdown); ++i) {
        if (a_.atHome()) return;
        if (a_.watchdog() == kWatchdogDead) fail("scanner not responding", kErrUsb);
        delayMs(20);
    }
    fail("carriage did not reach the home position", kErrCarriage);
}

void Scanner::initialParameters() {
    a_.afeClamp(true);
    a_.ccdReset(0x0f, 0x11);
    a_.ccdClamp(0x13, 0x15);
    a_.flag(0x01, 0, true);  // EPP width
    a_.clock(2);
    uint8_t conn = 0;
    a_.transport().controlIn(0x8e, 0, &conn, 1);
    uint8_t v = 4;
    usb2_ = conn != 1;
    if (usb2_) a_.transport().controlOut(0x8c, 0x10, &v, 1);
    a_.transport().controlOut(0x8c, 0x10, &v, 1);
    v = 0x0f;
    a_.transport().controlOut(0x8c, 0x01, &v, 1);
    noLockSensor_ = true;
    a_.d1m(false);
    a_.vf(0);
    a_.vs(0);
    a_.vss(0);
    a_.vh(0);
    if (!film_) {
        bool on = a_.flatbedLampOn();
        flatbedLampOn();
        if (!on) {
            filmWarm_ = flatbedWarm_ = false;
            writeWarmup();
        }
    }
    setLampOffCount(lampOffCount_);
    downloadFirstGamma();
    downloadSecondGamma();
    a_.goHomeMotorStep(1);
    a_.flag(0x01, 2, true);  // normal shift
    a_.scanMotorStep(1);
    a_.analogReduce(false);
    a_.outputFormat(true);
    a_.flag(0x01, 3, false);  // white shading
    a_.flag(0x01, 4, false);  // black shading
    a_.flag(0x01, 7, false);  // second gamma
    a_.flag(0x01, 6, false);  // first gamma
    a_.baseTime(0xa8);
    a_.lineTime(8);
    a_.processTime(8);
    a_.dummyPixels(0, 0, 0);
    detectBlackMark(3);
    for (int bit = 7; bit >= 2; --bit) a_.flag(0x50, bit, false);  // CCD signal polarities
    buildGoHomeMotor();
    a_.led(1, 2);
    a_.wpc(true);
}

// Book_LampOn
void Scanner::flatbedLampOn() {
    if (lampSelected_ && !a_.flatbedLampOn()) {
        flatbedWarm_ = false;
        writeWarmup();
    }
    a_.lampPwm(filmPwm_, flatbedPwm_);
    a_.flatbedLamp(true);
}

void Scanner::writeWarmup() {
    // warm-up state survives in the scanner's RAM between sessions
    uint8_t buf[10] = {uint8_t(flatbedWarm_ ? 'M' : 'B'), uint8_t(filmWarm_ ? 'M' : 'B')};
    a_.ramWrite(0x803eff, buf, sizeof buf);
}

void Scanner::setLampOffCount(unsigned count) {
    a_.flatbedLampTimeout((count >> 2) & 0xf);
    a_.filmLampTimeout((count >> 2) & 0xf);
}

void Scanner::downloadFirstGamma() {
    // identity curve, 16 bit big-endian; Canon writes channels 0..3 to these addresses
    std::vector<uint8_t> g(0x20000);
    for (unsigned i = 0; i < 0x10000; ++i) {
        g[2 * i] = uint8_t(i >> 8);
        g[2 * i + 1] = uint8_t(i);
    }
    for (uint32_t addr : {0x83ffffu, 0x81ffffu, 0x83ffffu, 0x85ffffu}) a_.ramWrite(addr, g);
}

void Scanner::downloadSecondGamma() {
    std::vector<uint8_t> g(0x8000);
    for (unsigned i = 0; i < 0x4000; ++i) {
        unsigned v = i * 4;
        g[2 * i] = uint8_t(v >> 8);
        g[2 * i + 1] = uint8_t(v);
    }
    for (uint32_t addr : {0x80ffffu, 0x807fffu, 0x80ffffu, 0x817fffu}) a_.ramWrite(addr, g);
}

void Scanner::buildGoHomeMotorTable(uint32_t table, unsigned n, double slowdown) {
    std::vector<uint8_t> t(4 * n);
    for (unsigned i = 0; i < n; ++i) {
        uint32_t v = uint32_t(slowdown * (double(float(double(d_.u32(table + 4 * i)))) / kMotorScale));
        t[4 * i] = uint8_t(v >> 24);
        t[4 * i + 1] = uint8_t(v >> 16);
        t[4 * i + 2] = uint8_t(v >> 8);
        t[4 * i + 3] = uint8_t(v);
    }
    t[0] |= 0x80;          // first and last entries are marked
    t[4 * (n - 1)] |= 0x80;
    a_.goHomeSteps(uint8_t(int(n) / 8 - 10));
    a_.ramWrite(0x7fffff, t);
}

void Scanner::detectBlackMark(int mode) {
    if (mode == 3) a_.flag(0x64, 0, false);  // PKAS off
    // modes 0..2 (lock/black mark search) are used by calibration: added there
}

void Scanner::detectCarriageUnlock() {
    a_.vf(0);
    a_.vs(0);
    a_.vss(0);
    a_.vh(0);
    a_.limitStep(0x28);
    a_.moveSteps(20000);
    a_.scanMotorStep(1);
    buildShortGoHomeMotor();
    waitCarriageAtHome();
    // nudge the carriage away from home: if it is unlocked it comes back after a while
    a_.motorTest(true);
    delayMs(1000);
    a_.motorTest(false);
    // (timing arithmetic as in Canon's driver: ms = 16.66 * ticks)
    uint32_t t0 = msOf(ticks());
    for (;;) {
        if (a_.atHome()) break;
        if (kTickMs * ticks() - t0 > 2000) break;
    }
    if (kTickMs * ticks() - t0 < 500)
        fail("carriage locked: slide the lock switch under the scanner to unlock", kErrCarriage);
    buildGoHomeMotor();
    a_.limitStep(0xff);
}

}  // namespace cs8000f
