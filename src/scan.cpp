// Scanning: parameters (Canon API 9), start (API 12), data read-out (API 13), end.
#include <algorithm>
#include <cstring>

#include "scanner.h"

namespace cs8000f {

namespace {
constexpr unsigned kReadChunk = 0x10000;  // Canon reads image data in 64 KiB blocks
constexpr unsigned kRingPixels = 0x2968;

int afeGainCode(double ratio) {
    if (ratio < 1.0) return 0x4b;
    if (ratio < 7.4) return int(283.0 - 208.0 / ratio);
    return 0xff;
}
}  // namespace

// SetParameter + SetScanCondition: the scan set-up as Canon's driver keeps it
void Scanner::setParameters(const ScanParams& p) {
    if (p.colourBits != 24 && p.colourBits != 48 && p.colourBits != 16)
        throw ScanError("only 24/48-bit colour and 16-bit grey supported", 0x97);
    ScanSetup& s = setup_;
    s = ScanSetup{};
    const bool grey = p.colourBits == 16;
    s.mode = grey ? 1 : 2;
    s.channels = grey ? 1 : 3;
    s.xres = p.xres;
    s.yres = p.yres;
    s.x = p.x;
    s.y = p.y;
    s.pixels = uint16_t(unsigned(p.width) * p.xres / 2400);
    s.lines = uint16_t(unsigned(p.height) * p.yres / 2400);
    s.bits = uint16_t(grey ? 16 : p.colourBits / 3);
    s.invert = false;
    s.film = sourceIsFilm_;
    s.filmKind = uint16_t(lampMode_);
    s.exposure = p.exposure;
    if (p.exposure) {
        s.expMaster = p.master;
        s.expR = p.red;
        s.expG = p.green;
        s.expB = p.blue;
    }
    // bytes per output "pack" (Canon delivers a colour line as three packs)
    s.packBytes = unsigned(s.pixels) * (s.bits == 16 ? 2 : 1);
}

// si_StartScan
void Scanner::startScan() {
    ScanSetup& s = setup_;
    if (!s.film && !flatbedCalibrated_) throw ScanError("calibrate before scanning", 0xfc);
    delayMs(500);  // Canon API 12 waits after a new SetParameter
    const unsigned xres = s.xres, yres = s.yres;
    unsigned lines = s.lines;
    unsigned decel;
    switch (yres) {
    case 75: case 150: decel = 0x445; break;
    case 300: decel = 0x131; break;
    case 600: decel = 0x6f; break;
    case 1200: decel = 7; break;
    default: decel = 0;
    }
    (void)decel;  // used by continuous scans only
    if (usb2_) {
        a_.flag(0x01, 5, true);  // by pixel
        planar_ = false;
        s.byPixelData = false;
    } else {
        a_.flag(0x01, 5, false);
        planar_ = true;
        s.byPixelData = true;
    }
    film_ = s.film;
    if (film_) filmKind_ = s.filmKind;
    const bool ir = film_ && filmKind_ == 3;
    if (ir) {
        loadRefPositions();  // get_ref_position
        writeIni();
    }
    if (film_ && (ir ? irWhiteRef_ : whiteRef_).empty()) throw ScanError("calibrate before scanning", 0xfc);
    std::vector<uint16_t> white, black;
    if (film_) {
        white = ir ? irWhiteRef_ : whiteRef_;
        black = ir ? irBlackRef_ : blackRef_;
        white.resize(0x1f400 / 2, 0);
        black.resize(0x1f400 / 2, 0);
    }
    checkCarriageAtLock();

    halfRes_ = false;
    if (xres < 0x4b0) {
        halfRes_ = true;
        quarterRes_ = false;
    }
    scanActive_ = false;  // value left by the previous scan's end
    if (film_) {
        // the flatbed scans with the table its calibration downloaded
        if (!halfRes_) {
            if (xres == 1200 || ir) scanShading(xres, white, black);
        } else {
            scanShading(600, white, black);
        }
        if (filmKind_ == 0 && !s.exposure)
            for (unsigned i = 0; i < 0xf870; ++i) white[i] = black[i] < white[i] ? uint16_t(white[i] - black[i]) : 1;
    }

    lampSelected_ = false;
    readIni();
    if (ir) {
        ledOn();
    } else if (film_) {
        filmLampOn();
        a_.lampPwm(filmPwm_, 0);
    } else {
        flatbedLampOn();
        a_.lampPwm(0, flatbedPwm_);
    }
    lampSelected_ = true;
    int pos = (int(ini_[1]) + int(int16_t(ini_[2]))) / 2;
    const int iniX = int(int16_t(ini_[0]));
    int firstPixel;
    if (!film_) {
        if (xres == 2400)
            firstPixel = int(s.x) + iniX * 2 + 0x43;
        else if (xres == 1200)
            firstPixel = (int(s.x) / 2 + int(ini_[0])) / int(0x4b0 / xres);
        else
            firstPixel = (int(s.x) / 2 + int(ini_[0]) + 10) / int(0x4b0 / xres);
    } else if (xres == 2400)
        firstPixel = int(s.x) + (iniX - 0x17) * 2 + 0x43;
    else if (xres == 1200)
        firstPixel = (int(s.x) / 2 + (int(ini_[0]) - 0x17)) / int(0x4b0 / xres);
    else
        firstPixel = (int(s.x) / 2 + (int(ini_[0]) - 0xd)) / int(0x4b0 / xres);
    pos += s.y;

    // exposure: master gain stretches the line time, the per-channel gains the dummy pixels
    float g, gr, gg, gb;
    if (!film_) {
        g = gr = gg = gb = 1.0f;
    } else if (s.exposure) {
        g = float(s.expMaster) / 4096.0f;
        gr = float(s.expR) / 4096.0f;
        gg = float(s.expG) / 4096.0f;
        gb = float(s.expB) / 4096.0f;
    } else if (filmKind_ == 0) {
        g = gr = gg = gb = negGain_;
    } else if (ir) {
        g = gr = gg = gb = 2.5f;
        if (!irPwmLater_) {
            varosPwm_ = 0x15e;
            a_.irPwm(varosPwm_, 0x29a);
        }
        irOnMs_ = msOf(ticks());
    } else {
        g = gr = gg = gb = 1.0f;
    }
    double dr = double(g - gr), dg = double(g - gg), db = double(g - gb);
    if (dr != 0.0 || dg != 0.0 || db != 0.0) {
        if (xres < 2400) {
            if (dr < 1.0) dr = 1.0;
            if (dg < 1.0) dg = 1.0;
            if (db < 1.0) db = 1.0;
        } else {
            for (double d : {dr, dg, db}) {
                (void)d;
            }
            if (dr < 2.0) { dr = double(float(dr + 1.0)); dg = double(float(dg + 1.0)); db = double(float(db + 1.0)); }
            if (dg < 2.0) { dr = double(float(dr + 1.0)); dg = double(float(dg + 1.0)); db = double(float(db + 1.0)); }
            if (db < 2.0) { dr = double(float(dr + 1.0)); dg = double(float(dg + 1.0)); db = double(float(db + 1.0)); }
        }
        g = float(dr + double(gr));
        if (g < float(dg + double(gg))) g = float(dg + double(gg));
        if (g < float(db + double(gb))) g = float(db + double(gb));
    }
    motor_.speed = g;
    a_.baseTime(1);
    unsigned basePeriod = halfRes_ ? 0x2a00 : quarterRes_ ? 0x1500 : 0x5400;
    motor_.halfPeriod = yres > 0x95;
    const float fp = float(double(basePeriod));
    motor_.period = int(uint32_t(double(fp * g)) & 0xffffffe0u);
    uint32_t dumR = uint32_t(double(float(double(fp) * dr)));
    uint32_t dumG = uint32_t(double(float(double(fp) * dg)));
    uint32_t dumB = uint32_t(double(float(double(fp) * db)));
    const bool noDummy = dumR == 0 && dumG == 0 && dumB == 0;
    a_.flag(0x01, 2, noDummy);  // normal shift
    a_.lineTime((uint32_t(motor_.period) >> 4) & 0xffff);
    if (noDummy)
        a_.processTime((uint32_t(motor_.period) >> 4) & 0xffff);
    else if (xres < 0x4b1)
        a_.processTime(basePeriod >> 4);
    else
        a_.processTime(basePeriod >> 3);
    a_.dummyPixels((dumR >> 4) & 0xffff, (dumG >> 4) & 0xffff, (dumB >> 4) & 0xffff);

    scanActive_ = false;
    if (film_ && filmKind_ != 0 && xres < 0x259 && !s.exposure) {
        irLed_ = ir;
        afeOffset(600);
        irLed_ = false;
    }
    if (!film_) {
        // flatbed: the AFE as calibrated
    } else if (ir) {
        for (int c = 0; c < 3; ++c) a_.afe(uint8_t(0x20 + c), irAfeOffsets_[c]);
        for (int c = 0; c < 3; ++c) a_.afe(uint8_t(0x28 + c), irAfeGain_[c]);
    } else if (!s.exposure && filmKind_ == 0) {
        a_.afe(0x28, negAfe_[0]);
        a_.afe(0x29, negAfe_[1]);
        a_.afe(0x2a, negAfe_[2]);
        scanActive_ = true;
    } else if (s.exposure) {
        // download_gain: AFE gains from the AG data (1.0 unless changed)
        for (int c = 0; c < 3; ++c)
            a_.afe(uint8_t(0x28 + c), uint8_t(afeGainCode(double(float(double(agAfe_[c])) / 4096.0f))));
        smoothShading_ = true;
        scanActive_ = true;
    }
    // Canon keeps the AFE gain ratios in its AG data; an exposure scan reuses them
    if (film_ && !s.exposure && !ir)
        for (int c = 0; c < 3; ++c)
            agAfe_[c] = uint16_t(int16_t(4096.0f * (filmKind_ == 0 ? negRatio_[c] : afeRatio_[c])));
    if (scanActive_) {
        if (xres == 2400) res2400_ = true;
        shadingData(false, black);
        scanShading(xres, white, black);
    }
    smoothShading_ = false;

    a_.analogReduce(halfRes_);
    if (!quarterRes_) {
        if (!halfRes_) {
            a_.ccdMode(xres == 2400 ? 1 : 0);
            a_.analogReduce(false);
            ccdSetting(0);
        } else {
            a_.ccdMode(0);
            a_.analogReduce(true);
            ccdSetting(1);
        }
    } else {
        a_.ccdMode(1);
        a_.analogReduce(true);
        ccdSetting(2);
    }
    a_.invert(s.invert);
    a_.wpc(true);
    a_.scanMotorStep(motor_.halfPeriod ? 2 : 1);
    a_.fetchOpticalBlack(false);
    a_.outputFormat(false);
    a_.autoGoHome(true);
    waitCarriageAtHome();
    motor_.doubleStep = false;
    a_.skipLine(0);
    if (yres >= 300 && !film_ && !usb2_) a_.skipLine(1);
    buildGoHomeMotor();
    buildScanMotorTables(yres, unsigned(pos) & 0xffff);
    if (xres >= 2400) firstPixel = (int(int16_t(firstPixel)) >> 1) << 1;
    a_.pixelCount(s.pixels);
    a_.firstPixel(unsigned(firstPixel) & 0xffff);
    if (!s.byPixelData && s.bits == 8)
        a_.compression(1);
    else if (s.byPixelData && s.bits == 8)
        a_.compression(0);
    else if (s.bits == 14 || s.bits == 16)
        a_.compression(3);
    if (quarterRes_)
        a_.averaging((300 / xres) & 0xff);
    else if (halfRes_)
        a_.averaging(xres == 400 ? 0xf : (600 / xres) & 0xff);
    else
        a_.averaging(xres < 2400 ? (0x4b0 / xres) & 0xff : 1);
    a_.p4a4(false);
    if (yres == 2400)
        lines += 4;
    else if (yres == 4800)
        lines += 8;
    a_.moveSteps(lines);
    unsigned lineOffset = yres == 4800 ? 0x40 : 0x20 / (2400 / yres);
    a_.lineOffset(uint8_t(lineOffset));
    uint8_t step;
    switch (yres) {
    case 4800: case 2400: step = 0x88; break;
    case 1200: step = 0x90; break;
    case 600: step = halfRes_ ? 0x60 : 0x30; break;
    case 300: step = 0x90; break;
    default: step = 0xc0;
    }
    a_.forwardSteps(step);
    a_.backwardSteps(step);
    if (film_) {
        for (int i = 0; i < 3; ++i) a_.digitalGain(0x400);
    } else {
        a_.digitalGain(0x46e);
        a_.digitalGain(0x469);
        a_.digitalGain(0x447);
    }
    if (s.mode == 1) {
        a_.colourMode(2);           // grey
        a_.field(0x05, 6, 2, 1);    // from the green channel
    } else {
        a_.colourMode(1);
    }
    a_.flag(0x01, 3, true);             // white shading
    a_.flag(0x01, 4, true);             // black shading
    a_.flag(0x01, 7, s.bits != 16);     // second gamma
    a_.flag(0x01, 6, film_);            // first gamma
    setRamSegment(s.pixels, lineOffset);
    a_.moveSpeed(0x10);
    if (yres < 0x96) {
        a_.vss(0);
        a_.vs(0);
    } else {
        a_.vss(4);
        a_.vs(4);
    }
    identityColourMatrix();
    if (ir && irPwmLater_) {
        // the LED settles for 2 s after switching on before its PWM is lowered
        for (unsigned i = 0; i < 200; ++i) {
            if (kTickMs * double(ticks()) - double(irOnMs_) > 2000.0) break;
            delayMs(10);
        }
        varosPwm_ = 0x15e;
        a_.irPwm(varosPwm_, 0x29a);
    }
    a_.fbfx(yres < 0x4b0 ? 2 : 0);
    a_.ledActive(true);
    a_.scan(true);
    a_.ramSelect();

    // read-out state (Canon: AllocateScanBuffer, readline)
    rd_ = Reader{};
    rd_.lineBytes = s.packBytes * s.channels;
    // buffer limit: SetParameter's 1 MiB, raised by SetRefFreeMemory to a third of the free
    // memory, at most 2 MiB (always 2 MiB on a machine of this century)
    unsigned cap = std::min(0x200000u, s.packBytes * (unsigned(s.lines) >> 3));
    rd_.groupBytes = rd_.lineBytes * (cap / rd_.lineBytes);
    if (rd_.groupBytes == 0) throw ScanError("scan too short", 0x98);
    rd_.remaining = size_t(rd_.lineBytes) * s.lines;
    rd_.buf.resize(kReadChunk);
    rd_.bufPos = kReadChunk;
    rd_.stagger = xres == 2400 && yres >= 2400;
    rd_.active = true;
}

// stream of image bytes, read from the scanner in 64 KiB blocks as Canon's getbyte does
uint8_t Scanner::nextByte() {
    if (rd_.bufPos == kReadChunk) {
        a_.bridge().bulkRead(rd_.buf.data(), kReadChunk);
        rd_.bufPos = 0;
    }
    return rd_.buf[rd_.bufPos++];
}

// get_one_line: one line of samples per channel (R, G, B)
void Scanner::getOneLine(std::vector<uint16_t> (&ch)[3]) {
    const unsigned n = setup_.pixels;
    const bool wide = setup_.bits == 16;
    for (auto& c : ch)
        if (c.size() < n + 1) c.resize(n + 1, 0);
    auto sample = [&]() -> uint16_t {
        if (!wide) return nextByte();
        uint16_t hi = nextByte();
        return uint16_t(hi << 8 | nextByte());
    };
    const int nc = int(setup_.channels);
    if (!planar_) {
        for (unsigned i = 0; i < n; ++i)
            for (int c = 0; c < nc; ++c) ch[c][i] = sample();
    } else {
        for (int c = 0; c < nc; ++c)
            for (unsigned i = 0; i < n; ++i) ch[c][i] = sample();
    }
}

// readline: at full resolution the CCD's even and odd pixels come from rows a few lines
// apart; Canon delays the even ones in a ring buffer
void Scanner::readLine(std::vector<uint16_t> (&out)[3]) {
    const unsigned n = setup_.pixels;
    std::vector<uint16_t> (&line)[3] = rd_.line;
    if (!rd_.stagger) {
        getOneLine(line);
        for (int c = 0; c < 3; ++c) out[c].assign(line[c].begin(), line[c].begin() + n);
        return;
    }
    if (!rd_.ringReady) {
        const unsigned d = (setup_.yres / 2400) * 4;
        rd_.delay = d;
        for (auto& r : rd_.ring) r.assign(size_t(d + 2) * kRingPixels, 0);
        unsigned prefill = setup_.yres == 4800 ? 8 : 4;
        for (unsigned k = 0; k < prefill; ++k) {
            getOneLine(line);
            for (unsigned i = 0; i < n; i += 2)
                for (int c = 0; c < 3; ++c) rd_.ring[c][size_t(k) * kRingPixels + i / 2] = line[c][i];
        }
        rd_.cur = d;
        rd_.ringReady = true;
    }
    const unsigned d = rd_.delay;
    getOneLine(line);
    for (unsigned i = 0; i < n; i += 2)
        for (int c = 0; c < 3; ++c) {
            rd_.ring[c][size_t(rd_.cur) * kRingPixels + i / 2] = line[c][i];
            rd_.ring[c][size_t(d + 1) * kRingPixels + i / 2] = line[c][i + 1];
        }
    rd_.cur = (rd_.cur + 1) % (d + 1);
    for (int c = 0; c < 3; ++c) {
        out[c].resize(n);
        unsigned j = 0;
        for (; j < n / 2; ++j) {
            out[c][2 * j] = rd_.ring[c][size_t(rd_.cur) * kRingPixels + j];
            out[c][2 * j + 1] = rd_.ring[c][size_t(d + 1) * kRingPixels + j];
        }
        if (n & 1) out[c][2 * j] = rd_.ring[c][size_t(rd_.cur) * kRingPixels + j];
    }
}

// Canon API 13: image bytes, colour pixels as R G B, 16-bit samples big-endian
size_t Scanner::read(uint8_t* dst, size_t n) {
    size_t done = 0;
    while (done < n) {
        if (rd_.outPos == rd_.out.size()) {
            if (rd_.remaining == 0) break;
            // ReadDataToBuffer: a group of lines at a time
            size_t bytes = std::min(rd_.remaining, size_t(rd_.groupBytes));
            rd_.out.clear();
            rd_.outPos = 0;
            std::vector<uint16_t> px[3];
            for (size_t l = 0; l < bytes / rd_.lineBytes; ++l) {
                readLine(px);
                for (unsigned i = 0; i < setup_.pixels; ++i)
                    for (int c = 0; c < int(setup_.channels); ++c) {
                        rd_.out.push_back(uint8_t(px[c][i]));
                        if (setup_.bits == 16) rd_.out.push_back(uint8_t(px[c][i] >> 8));
                    }
            }
            rd_.remaining -= bytes;
            if (rd_.remaining == 0) endScan(true);
        }
        size_t k = std::min(n - done, rd_.out.size() - rd_.outPos);
        std::memcpy(dst + done, rd_.out.data() + rd_.outPos, k);
        rd_.outPos += k;
        done += k;
    }
    return done;
}

// si_CancelScan
void Scanner::endScan(bool finished) {
    if (!rd_.active) return;
    rd_.active = false;
    a_.ledActive(false);
    if (rd_.linesOut < setup_.lines || finished) {
        a_.scan(false);
        a_.autoGoHome(true);
    }
    a_.preset(0x02, a_.shadow(0x02) & 0xfd);
    scanActive_ = false;
    a_.p4a4(false);
    a_.varos(false);
    a_.ir(false);
    a_.vf(0);
    a_.vs(0);
    a_.vss(0);
    a_.vh(0);
    irPwmLater_ = true;
    varosPwm_ = 0x29a;
    lampSelected_ = false;
    if (film_ && filmKind_ == 3) filmLampOn();  // back to the lamp after an IR scan
    lampSelected_ = true;
    rd_.ring[0].clear();
    rd_.ring[1].clear();
    rd_.ring[2].clear();
    if (finished) scanEnded_ = true;  // EndScan
}

// CalculateShadingData: shading table for the scan resolution from the full-resolution references
void Scanner::scanShading(unsigned res, const std::vector<uint16_t>& white, const std::vector<uint16_t>& black) {
    const unsigned n = res >= 0x4b1 ? 0x52d0 : (halfRes_ ? 0x14b4 : 0x2968);
    std::vector<uint16_t> w(size_t(n) * 3 + 500, 0), b(size_t(n) * 3 + 500, 0);
    res2400_ = res == 2400;
    if (res == 2400 || (res != 1200 && !halfRes_)) {
        std::copy(white.begin(), white.begin() + n * 3, w.begin());
        std::copy(black.begin(), black.begin() + n * 3, b.begin());
    } else if (res == 1200) {
        for (unsigned c = 0; c < 3; ++c) {
            unsigned o = c * n;
            for (unsigned i = (c * n * 2 + 0x44) & 0xffff; i < n * (c + 1) * 2; i += 2, ++o) {
                w[o] = white[i];
                if (!scanActive_) b[o] = black[i];
            }
        }
        if (scanActive_) std::copy(black.begin(), black.begin() + n * 3, b.begin());
    } else {
        for (unsigned c = 0; c < 3; ++c) {
            unsigned o = c * n;
            for (unsigned i = (c * n * 4 + 0x3c) & 0xffff; i < n * (c + 1) * 4; i += 4, ++o) {
                w[o] = uint16_t((white[i] >> 1) + (white[i + 2] >> 1));
                if (!scanActive_) b[o] = uint16_t((black[i] >> 1) + (black[i + 2] >> 1));
            }
        }
        if (scanActive_) std::copy(black.begin(), black.begin() + n * 3, b.begin());
    }
    std::vector<uint8_t> t = shadingTable(w, b);
    a_.ramWrite(0xffffff, t);
}

}  // namespace cs8000f
