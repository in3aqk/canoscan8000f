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

    // Light source (Canon API 7). Returns true when the lamp is ready; false while it is still
    // warming up (call again about once a second). Throws ScanError on failure.
    struct LampRequest {
        bool film = true;        // lid lamp (film adapter) or flatbed lamp
        bool infrared = false;   // IR LED of the film adapter
        uint8_t filmType = 4;    // 0/4 colour positive, other values = negative (Canon's byte 8)
    };
    bool lamp(const LampRequest& req);

    // Calibration (Canon API 11): AFE gain/offset, white and black references, shading table
    // downloaded to the scanner. Sources as Canon's: 0 flatbed (at the resolution class of the
    // scan set up with setParameters: 600, 1200 or 2400), 1 film adapter, 2 the adapter's
    // infrared LED (references kept apart from the lamp's; select the LED with lamp() first).
    // Film and IR calibrate at full resolution.
    enum Source { kFlatbed = 0, kFilm = 1, kInfrared = 2 };
    void calibrate(int source);

    // Scan of an area of the flatbed or of the film adapter. Coordinates and sizes in 1/2400 inch; resolutions
    // 75..2400 dpi. With exposure set, the gains are 4096 = 1.0 (master stretches the line time).
    struct ScanParams {
        unsigned xres = 2400, yres = 2400;
        unsigned x = 0, y = 0, width = 0, height = 0;
        unsigned colourBits = 48;    // 24 or 48 colour, 16 grey (green channel; IR scans)
        bool exposure = false;
        uint16_t master = 4096, red = 4096, green = 4096, blue = 4096;
    };
    void setParameters(const ScanParams& p);       // Canon API 9
    void startScan();                              // Canon API 12
    size_t read(uint8_t* dst, size_t n);           // Canon API 13: RGB or grey, 16-bit big-endian
    void endScan(bool finished);
    unsigned scanPixels() const { return setup_.pixels; }
    unsigned scanLines() const { return setup_.lines; }

    bool filmMode() const { return film_; }

    // the carriage returns home this many times slower than with Canon's driver (1 = as Canon,
    // needed by the replay tests); ramps get gentler by its square
    double returnSlowdown = 1.0;
    // Canon's preferences file with the carriage reference positions (CNQ2403w.shd format),
    // restored into the scanner after a power cycle; empty = none
    std::string refPositionsFile;

    // motor tables (also used by calibration and scanning)
    struct MotorState {
        int period = 16000;      // base line period (chip clocks)
        float speed = 1.0f;      // deceleration table scale
        bool doubleStep = false; // half-step motor mode (Canon flag at 0x10067e98)
        bool halfPeriod = false; // halves the scan period (Canon flag at 0x10067f80)
    } motor_;
    void buildScanMotorTables(unsigned dpi, unsigned steps);

private:
    // --- initialisation helpers
    void waitCarriageAtHome();
    void initialParameters();
    void writeWarmup();
    void flatbedLampOn();
    void setLampOffCount(unsigned count);
    void downloadFirstGamma();
    void downloadSecondGamma();
    void buildGoHomeMotorTable(uint32_t table, unsigned n, double slowdown = 1.0);
    void buildGoHomeMotor() { buildGoHomeMotorTable(kGoHomeTable, kGoHomeSteps, returnSlowdown); }
    void buildShortGoHomeMotor() { buildGoHomeMotorTable(kShortGoHomeTable, kShortGoHomeSteps); }
    void detectBlackMark(int mode);
    // lamp
    bool filmAdapterPresent();
    void filmLampOn();
    void ledOn();
    void lightOn() { irLed_ ? ledOn() : film_ ? filmLampOn() : flatbedLampOn(); }
    bool checkFilmLampWarmup();
    bool checkFlatbedLampWarmup();
    bool flatbedLamp();
    unsigned lampCheck();
    bool lampWarmupStep(bool cancel);
    void lampPwmAdjust();
    void cancelWarmup();
    bool loadRefPositions();
    uint32_t elapsedMs();
    void resetClock();
    struct MinMax { unsigned max[3], min[3]; };
    MinMax measureLine(bool sixteenBit = false);
    void oneLineScanStart(unsigned firstPixel, unsigned pixels, bool defaultGain);
    void oneLineScanEnd();
    void moveToFilmShadingPosition();
    void motorMove(unsigned steps, bool backward);
    void readIni();
    void writeIni();
    void readWarmup();
    void ccdSetting(int mode);
    void defaultAfeGain();
    void identityColourMatrix();
    // calibration
    void checkCarriageAtLock();
    void allLampsOff();
    void shadingFlagsOff();
    void shadingData(bool white, std::vector<uint16_t>& out);
    void smoothShading(std::vector<uint16_t>& d, unsigned pixels);
    std::vector<uint8_t> shadingTable(const std::vector<uint16_t>& white, const std::vector<uint16_t>& black);
    void setRamSegment(unsigned pixels, unsigned lines);
    void afeGain();
    void afeOffset(unsigned res);
    // scanning
    void scanShading(unsigned res, const std::vector<uint16_t>& white, const std::vector<uint16_t>& black);
    uint8_t nextByte();
    void getOneLine(std::vector<uint16_t> (&ch)[3]);
    void readLine(std::vector<uint16_t> (&out)[3]);
    void detectCarriageUnlock();
    void detectBohMark();          // detect_Bohol_mark: flatbed reference positions
    void saveRefPositions();
    void delayMs(unsigned ms) { a_.transport().sleepMs(ms); }
    uint32_t ticks() { return a_.transport().ticks(); }
    static constexpr double kTickMs = 16.66;
    static uint32_t msOf(uint32_t t) { return uint32_t(kTickMs * t); }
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
    bool lampSelected_ = false;      // Canon flag 0x1001f930
    bool noLockSensor_ = false;      // set by initialisation: the lock sensor is never polled
    bool usb2_ = false;              // high-speed link: image data comes R,G,B per pixel
    bool planar_ = true;             // image data line by line per channel (Canon 0x1001f92c)
    // resolution class of the current calibration / scan
    bool res2400_ = false;           // full optical resolution (CCD in 4800-pixel mode)
    bool halfRes_ = false;           // < 1200 dpi (Canon 0x10067e9c)
    bool quarterRes_ = false;        // < 600 dpi (Canon 0x10067fb0)
    bool scanActive_ = false;        // calibration requested while a scan is set up
    bool skipHome_ = false;
    bool smoothShading_ = false;
    int filmKind_ = 0;               // Canon 0x10067ea0: 0 negative, 2 positive, 3 infrared
    bool irLed_ = false;             // IR LED is the light of the current measurement (0x10067f88)
    bool irPwmLater_ = true;         // IR scan lowers the LED PWM after 2 s, not at once (0x1001f924)
    unsigned varosPwm_ = 0x29a;      // Canon 0x1001f928
    uint32_t irOnMs_ = 0;            // when the IR scan's LED was switched on (Canon ms clock)
    float negGain_ = 1.0f;           // negative film: master gain from calibration
    uint8_t negAfe_[3] = {};         // negative film: AFE gain codes from calibration
    float negRatio_[3] = {};
    uint16_t agAfe_[3] = {4096, 4096, 4096};  // AG data AFE gains used with exposure
    struct ScanSetup {
        unsigned mode = 2, channels = 3, xres = 0, yres = 0, x = 0, y = 0;
        uint16_t pixels = 0, lines = 0, bits = 16;
        bool byPixelData = false, invert = false, film = true, exposure = false;
        uint16_t filmKind = 2;
        uint16_t expMaster = 4096, expR = 4096, expG = 4096, expB = 4096;
        unsigned packBytes = 0;
    } setup_;
    struct Reader {
        bool active = false, stagger = false, ringReady = false;
        unsigned lineBytes = 0, groupBytes = 0, delay = 0, cur = 0, linesOut = 0;
        size_t remaining = 0;
        std::vector<uint8_t> buf;
        size_t bufPos = 0;
        std::vector<uint16_t> line[3], ring[3];
        std::vector<uint8_t> out;
        size_t outPos = 0;
    } rd_;
    unsigned segBits_ = 16, segChannels_ = 3;  // scan format used by the RAM split
    std::vector<uint16_t> whiteRef_, blackRef_;
    std::vector<uint16_t> irWhiteRef_, irBlackRef_;
    float afeRatio_[3] = {};
    uint8_t afeOffsets_[3] = {};
    uint8_t irAfeOffsets_[3] = {}, irAfeGain_[3] = {};  // AFE settings for the IR LED

    // values the scanner keeps in its RAM (Canon "ini"): positions and lamp PWM
    uint16_t ini_[5] = {};      // [0] ? [1] film shading offset [2] home to lock [3] ? [4] film base
    // lamp state machine (Canon API 7 / lamp_warmup_procedure)
    bool sourceIsFilm_ = false;      // current source selected by API 7
    // flatbed lamp (API 7): the first warm-up of a session goes through its own steps
    bool flatbedFirstDone_ = false;  // Canon 0x7f40 flag: initial flatbed warm-up done
    unsigned firstCalls_ = 0;        // calls of that first warm-up (two report "warming")
    unsigned flatbedCounter_ = 0;    // Canon 0x1001c86e: steps of the flatbed warm-up
    bool shadingDone_ = false;       // a calibration ran (Canon flag set by GetOpticalResShading)
    bool lineScanPending_ = true;    // Canon 0x1001f920: one-line scan due before the first use
    bool flatbedCalibrated_ = false;
    bool scanEnded_ = false;         // a scan ran to its end (Canon 0x10048cfc, set by EndScan)
    bool justInitialized_ = true;    // first lamp call after initialisation only reports warming
    bool warming_ = false;
    bool warmChecked_ = false;
    int lampMode_ = 2;
    struct Warmup {
        bool started = false, wait1 = false, measured1 = false, wait2 = false, checked = false,
             pwmDone = false, stable = false, done = false, longWaitDone = false;
        bool longWarm = false;
        uint32_t t0 = 0, longWaitMs = 80000;
        unsigned readings = 0, stableCount = 0;
        unsigned cur[3] = {}, prev[3] = {}, last[3] = {};
        unsigned counter = 0;
    } wu_;
};

}  // namespace cs8000f
