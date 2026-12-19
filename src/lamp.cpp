// Light sources: flatbed lamp, film adapter lamp and IR LED; warm-up and PWM adjustment
// (Canon API 7).
//
// The warm-up runs as a state machine advanced by repeated lamp() calls (the caller polls
// about once a second): each call does one step and reports whether the lamp is ready.
#include <cstdlib>
#include <fstream>

#include "scanner.h"

namespace cs8000f {

namespace {
constexpr int kErrUsb = 0x9b;
constexpr int kErrNoFilmAdapter = 0x6b;
constexpr int kErrLampDark = 0xb2;
constexpr uint8_t kWatchdogDead = 0x84;
constexpr uint8_t kWatchdogPowerOn = 0x07;
constexpr uint8_t kWatchdogAfterInit = 0x08;
constexpr uint8_t kWatchdogNormal = 0x86;
constexpr uint32_t kLampSelected = 0x1001f930;  // Canon flag: initial value from the data section

bool allBelow(const unsigned v[3], unsigned limit) { return v[0] < limit && v[1] < limit && v[2] < limit; }
bool anyAbove(const unsigned v[3], unsigned limit) { return v[0] > limit || v[1] > limit || v[2] > limit; }
bool allAbove(const unsigned v[3], unsigned limit) { return v[0] > limit && v[1] > limit && v[2] > limit; }
}  // namespace

// Canon API 7. Returns true when the light source is ready.
bool Scanner::lamp(const LampRequest& req) {
    if (scanEnded_) {
        // after a finished scan Canon lets the carriage get back home first
        delayMs(1000);
        scanEnded_ = false;
        const uint32_t t0 = ticks();
        bool waited = false;
        while (!a_.atHome()) {
            waited = true;
            if (ticks() - t0 > 30000) fail("carriage did not return home", 0xb0);
            delayMs(1000);
        }
        if (waited) delayMs(500);
    }
    if (!req.film) return flatbedLamp();
    // Canon finds the preferences file of an earlier film session here and skips the first
    // flatbed warm-up
    flatbedFirstDone_ = true;
    if (warming_ && !sourceIsFilm_) {
        cancelWarmup();  // the flatbed lamp was still warming up
        warming_ = false;
    }
    if (!filmAdapterPresent()) throw ScanError("film adapter not connected", kErrNoFilmAdapter);
    const bool first = !sourceIsFilm_;
    sourceIsFilm_ = true;
    if (req.infrared) {
        // the IR LED needs no warm-up: Canon only reports "warming" on the first call
        lampMode_ = 3;
        ledOn();
        return !first;
    }
    lampMode_ = (req.filmType == 0 || req.filmType == 4) ? 2 : 0;
    if (!a_.filmLampOn()) filmLampOn();
    if (first) return false;
    if (justInitialized_) {
        justInitialized_ = false;
        return false;
    }
    warming_ = true;
    bool done = checkFilmLampWarmup();
    if (done) warming_ = false;
    return done;
}

// API 7 with the flatbed lamp
bool Scanner::flatbedLamp() {
    if (!flatbedFirstDone_) {
        // first flatbed request of the session: two calls only report "warming"
        if (!a_.flatbedLampOn()) flatbedLampOn();
        if (justInitialized_ || firstCalls_ < 2) {
            justInitialized_ = false;
            ++firstCalls_;
            return false;
        }
        warming_ = true;
        if (!checkFlatbedLampWarmup()) return false;
        flatbedFirstDone_ = true;
        warming_ = false;
        return true;
    }
    if (warming_ && sourceIsFilm_) {
        cancelWarmup();  // the film lamp was still warming up
        warming_ = false;
    }
    if (sourceIsFilm_) {
        // switching from the film adapter: lamp on, report "warming" once
        sourceIsFilm_ = false;
        if (!a_.flatbedLampOn()) flatbedLampOn();
        return false;
    }
    if (!a_.flatbedLampOn()) flatbedLampOn();
    if (justInitialized_) {
        justInitialized_ = false;
        return false;
    }
    warming_ = true;
    if (!checkFlatbedLampWarmup()) return false;
    warming_ = false;
    return true;
}

// si_check_Book_Lamp_warmup
bool Scanner::checkFlatbedLampWarmup() {
    if (flatbedCounter_ == 0) {
        film_ = false;
        readWarmup();
        filmWarm_ = false;
        writeWarmup();
        a_.errorBlink(false);
        bool fresh = false;
        uint8_t wd = a_.watchdog();
        if (wd == kWatchdogPowerOn || a_.watchdog() == kWatchdogAfterInit) {
            // after a power cycle Canon clears the reference positions kept in the scanner
            for (auto& v : ini_) v = 0;
            writeIni();
            fresh = true;
        }
        readWarmup();
        bool on = a_.flatbedLampOn();
        if (on && flatbedWarm_ && !fresh) {
            if (!shadingDone_ && lineScanPending_) {
                oneLineScanStart(0, 0x2968, true);
                oneLineScanEnd();
            }
            lineScanPending_ = false;
            shadingDone_ = true;
            writeWarmup();
            return true;
        }
        detectCarriageUnlock();
    }
    ++flatbedCounter_;
    bool done = false;
    try {
        done = lampWarmupStep(false);
    } catch (...) {
        cancelWarmup();
        throw;
    }
    if (done) {
        a_.setWatchdog(kWatchdogNormal);
        lineScanPending_ = false;
        flatbedWarm_ = true;
        flatbedCounter_ = 0;
        writeWarmup();
    }
    return done;
}

// Lamp_check: brightest green of one line, lamp as it is (used around the black reference)
unsigned Scanner::lampCheck() {
    const bool half = halfRes_;
    a_.scan(false);
    oneLineScanStart(0, 0x2968, false);
    a_.fbfx(3);
    MinMax m = measureLine();
    oneLineScanEnd();
    a_.scan(false);
    a_.fbfx(0);
    halfRes_ = half;
    return m.max[1];
}

bool Scanner::filmAdapterPresent() {
    if (!(a_.read(0x2e) & 2)) return true;
    delayMs(100);
    return !(a_.read(0x2e) & 2);
}

void Scanner::filmLampOn() {
    if (lampSelected_ && !a_.filmLampOn()) {
        filmWarm_ = false;
        writeWarmup();
    }
    a_.lampPwm(filmPwm_, flatbedPwm_);
    a_.filmLamp(true);
    a_.ir(false);
}

// si_LEDOn: the film adapter's infrared LED (VAROS on, lamps off)
void Scanner::ledOn() {
    allLampsOff();
    a_.irPwm(varosPwm_, 0x29a);
    a_.varos(true);
    a_.ir(true);
}

void Scanner::readWarmup() {
    if (a_.watchdog() == kWatchdogPowerOn) {
        flatbedWarm_ = filmWarm_ = false;
        return;
    }
    uint8_t buf[14];
    a_.ramRead(0x803f00, buf, sizeof buf);
    flatbedWarm_ = buf[0] == 'M';
    filmWarm_ = buf[1] == 'M';
}

void Scanner::readIni() {
    uint8_t b[14];
    a_.ramRead(0x803e00, b, sizeof b);
    auto be = [&](int i) { return uint16_t(b[2 * i] << 8 | b[2 * i + 1]); };
    for (int i = 0; i < 5; ++i) ini_[i] = be(i);
    flatbedPwm_ = be(5);
    filmPwm_ = be(6);
}

void Scanner::writeIni() {
    uint16_t v[7] = {ini_[0], ini_[1], ini_[2], ini_[3], ini_[4], uint16_t(flatbedPwm_), uint16_t(filmPwm_)};
    uint8_t b[14];
    for (int i = 0; i < 7; ++i) {
        b[2 * i] = uint8_t(v[i] >> 8);
        b[2 * i + 1] = uint8_t(v[i]);
    }
    a_.ramWrite(0x803dff, b, sizeof b);
}

void Scanner::saveRefPositions() {
    if (refPositionsFile.empty()) return;
    std::ofstream f(refPositionsFile, std::ios::binary | std::ios::trunc);
    static const int slot[5] = {1, 2, 3, 0, 4};
    uint8_t b[10];
    for (int i = 0; i < 5; ++i) {
        b[2 * i] = uint8_t(ini_[slot[i]] >> 8);
        b[2 * i + 1] = uint8_t(ini_[slot[i]]);
    }
    f.write(reinterpret_cast<const char*>(b), sizeof b);
}

// detect_Bohol_mark: 200 grey lines of the left edge of the flatbed (230 pixels at 300 dpi)
// find the reference mark under the glass; the carriage positions derived from it go into
// the scanner's RAM and Canon's preferences file
void Scanner::detectBohMark() {
    readIni();
    oneLineScanStart(0, 0, false);
    buildShortGoHomeMotor();
    a_.flag(0x01, 5, false);  // by pixel
    a_.averaging(4);
    a_.fbfx(0);
    a_.colourMode(2);         // grey
    a_.field(0x05, 6, 2, 1);  // green channel
    a_.compression(1);
    a_.moveSteps(200);
    a_.firstPixel(0);
    a_.scanMotorStep(1);
    constexpr unsigned kPx = 0xe6, kLines = 200;
    a_.pixelCount(kPx);
    for (uint8_t r : {0x28, 0x29, 0x2a}) a_.afe(r, 0xb3);
    a_.autoGoHome(true);
    const bool planar = planar_;
    const unsigned bits = segBits_, ch = segChannels_;
    planar_ = true;
    segBits_ = 8;
    segChannels_ = 1;
    setRamSegment(kPx, 0);
    planar_ = planar;
    segBits_ = bits;
    segChannels_ = ch;
    a_.scan(true);
    a_.ramSelect();
    std::vector<uint8_t> img(size_t(kPx) * kLines);
    rd_ = Reader{};
    rd_.buf.resize(0x10000);  // Canon's 64 KiB read block
    rd_.bufPos = rd_.buf.size();
    for (auto& v : img) v = nextByte();
    rd_ = Reader{};
    a_.scan(false);

    auto px = [&](unsigned line, unsigned i) { return unsigned(img[size_t(line) * kPx + i]); };
    unsigned peak = 0;
    for (unsigned i = 0; i < kPx; ++i) peak = std::max(peak, px(0, i));
    const long long third = (long long)peak / 3;
    unsigned line = 0, sum = 0;
    for (int k = 0; k < 4; ++k) {
        ++line;
        unsigned i = 0;
        while (i < kPx && (long long)px(line, i) <= third) ++i;
        sum += i;
    }
    const unsigned edge = sum >> 2;
    bool fallback = edge < 2 || peak < 0x28;
    if (!fallback) {
        unsigned run = 0, k = 0;
        const unsigned half = sum >> 3;
        for (; k < 0xb8; ++k) {
            ++line;
            unsigned long long acc = 0;
            for (unsigned i = (half - 1) & 0xffff; (i & 0xffff) < edge; ++i) acc += px(line, i & 0xffff);
            if (third < (long long)(acc / half)) {
                if (++run > 3) break;
            } else {
                run = 0;
            }
        }
        if (k > 0xb7) fallback = true;
    }
    uint16_t x, y;
    if (fallback) {
        x = 0x128;
        y = 0x9ea;
    } else {
        x = uint16_t(edge * 4 + 0x5e);
        y = uint16_t(line * 8 + 0x874);
    }
    ini_[1] = 0;
    ini_[2] = y;
    ini_[4] = uint16_t(y + 0x1490);
    ini_[0] = x;
    ini_[3] = uint16_t(x + 0xd96);
    writeIni();
    buildGoHomeMotor();
    saveRefPositions();
}

bool Scanner::loadRefPositions() {
    // Canon keeps the carriage reference positions in a preferences file (5 big-endian u16,
    // stored in the order ini[1], ini[2], ini[3], ini[0], ini[4]); they are put back into the
    // scanner's RAM after a power cycle.
    if (refPositionsFile.empty()) return false;
    std::ifstream f(refPositionsFile, std::ios::binary);
    uint8_t b[10];
    if (!f.read(reinterpret_cast<char*>(b), sizeof b)) return false;
    static const int slot[5] = {1, 2, 3, 0, 4};
    for (int i = 0; i < 5; ++i) ini_[slot[i]] = uint16_t(b[2 * i] << 8 | b[2 * i + 1]);
    return true;
}

// si_check_FAU_Lamp_warmup
bool Scanner::checkFilmLampWarmup() {
    if (wu_.counter == 0) {
        a_.errorBlink(false);
        film_ = true;
        readWarmup();
        flatbedWarm_ = false;
        writeWarmup();
        uint8_t wd = a_.watchdog();
        if (wd == kWatchdogPowerOn || a_.watchdog() == kWatchdogAfterInit) {
            loadRefPositions();
            writeIni();
            writeIni();  // Canon writes them twice (get_ref_position + caller)
            a_.setWatchdog(kWatchdogNormal);
        }
        bool on = a_.filmLampOn();
        readWarmup();
        if (on && filmWarm_) {
            writeWarmup();
            return true;
        }
    }
    ++wu_.counter;
    bool done = false;
    try {
        done = lampWarmupStep(false);
    } catch (...) {
        cancelWarmup();
        throw;
    }
    if (done) {
        filmWarm_ = true;
        wu_.counter = 0;
        writeWarmup();
    }
    return done;
}

void Scanner::cancelWarmup() {
    // simplified si_Cancel_warmup: stop the one-line scan and forget the warm-up state
    try {
        a_.ledActive(false);
        lampWarmupStep(true);
        filmWarm_ = flatbedWarm_ = false;
        writeWarmup();
    } catch (...) {
    }
    wu_.counter = 0;
}

uint32_t Scanner::elapsedMs() {
    return uint32_t(kTickMs * double(ticks()) - double(wu_.t0));
}
void Scanner::resetClock() { wu_.t0 = msOf(ticks()); }

// lamp_warmup_procedure: one step per call; returns true when the lamp is stable
bool Scanner::lampWarmupStep(bool cancel) {
    Warmup& w = wu_;
    if (cancel) {
        w = Warmup{};
        a_.ledActive(false);
        oneLineScanEnd();
        return true;
    }
    if (!w.started) {
        a_.ledActive(true);
        resetClock();
        w.longWarm = false;
        flatbedPwm_ = filmPwm_ = 800;
        lampSelected_ = false;
        waitCarriageAtHome();
        if (film_) {
            filmLampOn();
            a_.lampPwm(filmPwm_, 0);
        } else {
            flatbedLampOn();
            a_.lampPwm(0, flatbedPwm_);
        }
        lampSelected_ = true;
        if (film_) moveToFilmShadingPosition();
        oneLineScanStart(0, 0x2968, true);
        w.started = true;
        return false;
    }
    uint8_t wd = a_.watchdog();
    if (wd != kWatchdogNormal && wd != kWatchdogPowerOn && wd != kWatchdogAfterInit)
        fail("scanner not responding", kErrUsb);

    if (!w.wait1) {
        if (elapsedMs() > 3999) {
            resetClock();
            w.wait1 = true;
        }
        return false;
    }
    if (!w.measured1) {
        w.measured1 = true;
        MinMax m = measureLine();
        if (anyAbove(m.max, 0x77)) w.wait2 = true;
        return false;
    }
    if (!w.wait2) {
        if (elapsedMs() > 3999) {
            resetClock();
            w.wait2 = true;
        }
        return false;
    }
    if (!w.checked) {
        if (elapsedMs() < 5000) {
            MinMax m = measureLine();
            if (allBelow(m.max, 8)) fail("lamp does not light up", kErrLampDark);
            if (allBelow(m.max, 0x29) && film_) {
                w.longWarm = true;
                w.checked = true;
                w.longWaitMs = allBelow(m.max, 0x15) ? 180000 : allBelow(m.max, 0x1f) ? 80000 : 20000;
                resetClock();
            } else {
                if (allAbove(m.max, 0xd1)) w.checked = true;
                delayMs(300);
            }
        } else {
            resetClock();
            w.checked = true;
        }
        return false;
    }
    if (w.longWarm && !w.longWaitDone) {
        if (double(w.longWaitMs) <= kTickMs * double(ticks()) - double(w.t0)) w.longWaitDone = true;
        return false;
    }
    if (!w.pwmDone) {
        lampPwmAdjust();
        MinMax m = measureLine();
        if (allBelow(m.max, 8)) fail("lamp does not light up", kErrLampDark);
        resetClock();
        w.pwmDone = true;
        return false;
    }
    if (!w.stable) {
        delayMs(1000);
        if (elapsedMs() < 10000) {
            MinMax m = measureLine();
            if (allBelow(m.max, 8)) fail("lamp does not light up", kErrLampDark);
            if (w.readings == 0) {
                for (int c = 0; c < 3; ++c) w.cur[c] = m.max[c];
                ++w.readings;
            } else if (w.readings == 1) {
                for (int c = 0; c < 3; ++c) {
                    w.prev[c] = w.cur[c];
                    w.cur[c] = m.max[c];
                }
                ++w.readings;
            } else {
                ++w.readings;
                for (int c = 0; c < 3; ++c) w.last[c] = m.max[c];
                bool steady = true;
                for (int c = 0; c < 3; ++c)
                    if (std::abs(int(w.last[c]) - int(w.cur[c])) >= 3 ||
                        std::abs(int(w.cur[c]) - int(w.prev[c])) >= 3 ||
                        std::abs(int(w.last[c]) - int(w.prev[c])) >= 3)
                        steady = false;
                if (steady) {
                    if (++w.stableCount > 2) {
                        oneLineScanEnd();
                        w.stable = true;
                        return false;
                    }
                } else {
                    w.stableCount = 0;
                }
                for (int c = 0; c < 3; ++c) {
                    w.prev[c] = w.cur[c];
                    w.cur[c] = w.last[c];
                }
            }
        } else {
            resetClock();
            w.stable = true;
            oneLineScanEnd();
        }
        return false;
    }
    // done: carriage back home, state reset
    if (film_) {
        a_.preset(0x02, 0);
        a_.autoGoHome(true);
        waitCarriageAtHome();
        a_.preset(0x02, a_.shadow(0x02) & 0xfd);
    } else {
        // flatbed: Canon does not wait for home here; the mark search below starts at once
        a_.autoGoHome(true);
        detectBohMark();
    }
    w = Warmup{};
    shadingDone_ = true;  // Canon [-0x1f88]
    a_.ledActive(false);
    return true;
}

// Lamp_PWM_adjust: binary search of the PWM giving a maximum just under 200
void Scanner::lampPwmAdjust() {
    unsigned& pwm = film_ ? filmPwm_ : flatbedPwm_;
    pwm = 0;
    int step = 0x200;
    for (int i = 0; i < 10; ++i) {
        int s = int(int16_t(step));
        pwm = uint16_t(pwm + s);
        if (film_) a_.lampPwm(pwm, 0); else a_.lampPwm(0, pwm);
        delayMs(300);
        MinMax m = measureLine();
        step >>= 1;
        if (anyAbove(m.max, 200)) pwm = uint16_t(pwm - s);
    }
    if (pwm > 800) {
        pwm = 800;
        if (film_) a_.lampPwm(800, 0); else a_.lampPwm(0, 800);
    }
    writeIni();
}

// get_min_max_value: scan one line and read the chip's per-channel max/min
Scanner::MinMax Scanner::measureLine(bool sixteenBit) {
    a_.scan(true);
    for (;;) {
        unsigned hi = a_.read(0x1a) & 0x1f;
        unsigned n = hi << 8 | a_.read(0x19);
        if (n != 0) break;
        if (!a_.readFlag(0x02, 1)) break;
    }
    a_.scan(false);
    MinMax m{};
    for (int c = 0; c < 3; ++c) {
        a_.channelSelect(uint8_t(c));
        if (sixteenBit) {
            m.max[c] = a_.maxValue();
            m.min[c] = a_.minValue();
        } else {
            m.max[c] = a_.read(0x35);
            m.min[c] = a_.read(0x37);
        }
    }
    return m;
}

void Scanner::ccdSetting(int mode) {
    if (mode == 2) {
        a_.afe(3, 0x2f);
        a_.ccdReset(0x0f, 0x01);
        a_.ccdClamp(0x13, 0x15);
    } else if (mode == 1) {
        a_.afe(3, 0x2f);
        a_.ccdReset(0x0c, 0x14);
        a_.ccdClamp(0x16, 0x00);
    } else {
        a_.afe(3, 0x1f);
        a_.ccdReset(0x0c, 0x0e);
        a_.ccdClamp(0x10, 0x12);
    }
}

void Scanner::defaultAfeGain() {
    a_.afe(4, 0);
    a_.afe(1, 0x23);
    a_.afe(2, 0x2c);
    a_.afe(3, 0x1f);
    for (uint8_t r : {0x20, 0x21, 0x22}) a_.afe(r, 0x80);
    for (uint8_t r : {0x28, 0x29, 0x2a}) a_.afe(r, 0x4b);
}

void Scanner::identityColourMatrix() {
    for (int i = 0; i < 9; ++i) a_.colourMatrix(i % 4 == 0 ? 0x2000 : 0);
}

void Scanner::oneLineScanStart(unsigned firstPixel, unsigned pixels, bool defaultGain) {
    detectBlackMark(3);
    a_.ccdMode(0);
    a_.analogReduce(false);
    ccdSetting(0);
    a_.flag(0x01, 2, true);  // normal shift
    a_.dummyPixels(0, 0, 0);
    a_.analogReduce(false);
    halfRes_ = false;
    a_.baseTime(0xa8);
    a_.lineTime(8);
    a_.processTime(8);
    a_.autoGoHome(false);
    a_.p4a4(false);
    a_.averaging(1);
    a_.moveSteps(1);
    motor_.halfPeriod = false;
    motor_.speed = 1.0f;
    motor_.period = 16000;
    buildScanMotorTables(600, 0);
    a_.hercs(false);
    identityColourMatrix();
    a_.maxImageRam(1);
    if (defaultGain) defaultAfeGain();
    a_.lineOffset(0);
    a_.fetchOpticalBlack(false);
    a_.colourMode(1);
    a_.compression(1);
    a_.scanMotorStep(0);
    a_.firstPixel(firstPixel);
    a_.pixelCount(pixels);
    a_.fbfx(defaultGain ? 3 : 0);
    a_.motorDir(false);
    a_.flag(0x01, 5, false);  // by pixel
}

void Scanner::oneLineScanEnd() {
    a_.moveSteps(3000);
    a_.fbfx(0);
    a_.scanMotorStep(1);
}

void Scanner::moveToFilmShadingPosition() {
    readIni();
    a_.autoGoHome(false);
    a_.moveSpeed(0x40);
    buildShortGoHomeMotor();
    motorMove(uint16_t(ini_[4] + ini_[1]), false);
}

void Scanner::motorMove(unsigned steps, bool backward) {
    a_.vf(0);
    a_.vs(0);
    a_.vss(0);
    a_.vh(0);
    a_.motorDir(backward);
    a_.moveSteps(steps);
    a_.moveSpeed(0x10);
    a_.scanMotorStep(1);
    a_.flag(0x02, 3, (steps & 0xffff) >= 0x259);  // MMVT
    a_.flag(0x02, 2, true);                       // MMV
    for (unsigned i = 0; i < 1000 && !a_.readFlag(0x02, 2); ++i) {
        if (a_.watchdog() == kWatchdogDead) fail("scanner not responding", kErrUsb);
        delayMs(10);
    }
    a_.flag(0x02, 2, false);
    a_.motorDir(false);
}

}  // namespace cs8000f
