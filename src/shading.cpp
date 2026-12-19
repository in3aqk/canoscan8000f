// Calibration (Canon API 11): AFE gain and offset, white and black shading, shading download.
#include <cstdlib>

#include "scanner.h"

namespace cs8000f {

namespace {
constexpr int kErrLampDark = 0xb2;
constexpr unsigned kLines = 20;  // lines averaged for each shading reference

// AFE gain register value for a wanted amplification (Canon's empirical curve)
int afeGainCode(double ratio) {
    if (ratio < 1.0) return 0x4b;
    if (ratio < 7.4) return int(283.0 - 208.0 / ratio);
    return 0xff;
}
}  // namespace

// API 11 + si_GetOpticalResShading(source, resolution)
void Scanner::calibrate(int source) {
    if (source < kFlatbed || source > kInfrared) throw ScanError("unknown light source", 0x97);
    const bool infrared = source == kInfrared, flatbed = source == kFlatbed;
    // the flatbed calibrates at the CCD resolution class of the scan set up
    const unsigned res = !flatbed || setup_.xres == 2400 ? 2400 : setup_.xres == 1200 ? 1200 : 600;
    waitCarriageAtHome();
    shadingDone_ = true;
    res2400_ = res == 2400;
    halfRes_ = false;
    if (res < 600)
        quarterRes_ = true;
    else if (res < 1200) {
        halfRes_ = true;
        quarterRes_ = false;
    }
    irLed_ = false;
    irPwmLater_ = false;
    film_ = !flatbed;
    if (infrared) {
        ledOn();
        irLed_ = true;
        filmKind_ = 3;
        loadRefPositions();  // get_ref_position
        writeIni();
    } else {
        filmKind_ = 0;
    }
    std::vector<uint16_t> white, black;
    shadingData(true, white);
    shadingData(false, black);
    std::vector<uint8_t> table = shadingTable(white, black);
    a_.ramWrite(0xffffff, table);
    irLed_ = false;
    if (flatbed) {
        // the flatbed scans with this table as it is
        flatbedCalibrated_ = true;
        return;
    }
    (infrared ? irWhiteRef_ : whiteRef_) = std::move(white);
    (infrared ? irBlackRef_ : blackRef_) = std::move(black);

    skipHome_ = false;
    a_.autoGoHome(true);
    waitCarriageAtHome();
    oneLineScanStart(0, 0, false);
    a_.fbfx(3);
    a_.moveSteps(1);
    a_.pixelCount(2);
    a_.scan(true);
    a_.ramSelect();
    uint8_t dummy[10];
    a_.bridge().bulkRead(dummy, sizeof dummy);
    checkCarriageAtLock();
    a_.preset(0x02, a_.shadow(0x02) & 0xfd);
}

void Scanner::checkCarriageAtLock() {
    // initial_parameters marks the lock sensor as absent, so Canon never polls it here
    if (noLockSensor_) return;
    for (unsigned i = 0; i < 1000; ++i) {
        if (a_.readFlag(0x64, 6)) return;
        if (a_.watchdog() == 0x84) fail("scanner not responding", 0x9b);
        delayMs(20);
    }
    fail("carriage did not reach the lock position", 0xb0);
}

void Scanner::allLampsOff() {
    a_.ir(false);
    a_.flag(0x29, 4, false);
    a_.flag(0x2a, 4, false);
}

void Scanner::shadingFlagsOff() {
    a_.flag(0x01, 4, false);  // black shading
    a_.flag(0x01, 3, false);  // white shading
    a_.flag(0x01, 7, false);  // second gamma
    a_.flag(0x01, 6, false);  // first gamma
}

// get_shading_data: 20 lines of the white reference (lamp on) or black (lamp off),
// averaged per pixel; out = R[n], G[n], B[n]
void Scanner::shadingData(bool white, std::vector<uint16_t>& out) {
    // flatbed black reference: the lamp is switched off for it; its level is noted first so
    // that Canon can wait for it to come back
    const unsigned lampLevel = !film_ && !white ? lampCheck() : 0;
    a_.flag(0x01, 5, false);  // by pixel
    planar_ = true;
    a_.ledActive(true);
    lampSelected_ = false;
    const unsigned n = res2400_ ? 0x52d0 : 0x2968;
    unsigned pixels = n;
    detectBlackMark(3);
    for (int i = 0; i < 3; ++i) a_.digitalGain(0x400);
    unsigned period;
    if (!scanActive_) {
        motor_.halfPeriod = false;
        a_.dummyPixels(0, 0, 0);
        period = 0x5400;
        a_.baseTime(0xa8);
        a_.lineTime(8);
        a_.processTime(8);
        a_.flag(0x01, 2, true);  // normal shift
    } else {
        // black reference taken while a scan is set up: same CCD timing as the scan
        afeOffset(setup_.xres < 0x259 ? 600 : 0x4b0);
        period = unsigned(motor_.period);
    }
    if (irLed_) {
        // the IR LED is dimmer: longer line time
        period = 0xd200;
        a_.lineTime(0x14);
        a_.processTime(0x14);
        a_.baseTime(0xa8);
        a_.flag(0x01, 2, true);  // normal shift
        a_.dummyPixels(0, 0, 0);
    }
    shadingFlagsOff();
    a_.analogReduce(false);
    if (!skipHome_) waitCarriageAtHome();
    if (white) {
        readIni();
        if (irLed_) {
            ledOn();
        } else if (film_) {
            filmLampOn();
            a_.lampPwm(filmPwm_, 0);
        } else {
            flatbedLampOn();
            a_.lampPwm(0, flatbedPwm_);
        }
        afeGain();
        if (!halfRes_)
            afeOffset(0x4b0);
        else {
            a_.lineTime(4);
            a_.processTime(4);
            afeOffset(600);
        }
    }
    a_.hercs(false);
    a_.outputFormat(true);
    if (!skipHome_) a_.autoGoHome(true);
    a_.compression(3);
    a_.averaging(1);
    a_.p4a4(false);
    a_.ccdMode(res2400_ ? 1 : 0);
    if (quarterRes_) {
        pixels = 0xa5a;
        period /= 4;
        if (!scanActive_) {
            a_.lineTime(2);
            a_.processTime(2);
        }
        a_.ccdMode(1);
        ccdSetting(2);
        a_.analogReduce(true);
    } else if (halfRes_) {
        pixels = 0x14b4;
        period /= 2;
        if (!scanActive_) {
            a_.lineTime(4);
            a_.processTime(4);
        }
        a_.analogReduce(true);
        ccdSetting(1);
    } else {
        ccdSetting(0);
    }
    a_.fetchOpticalBlack(false);
    identityColourMatrix();
    a_.lineOffset(0);
    a_.skipLine(0);
    if (white) a_.skipLine(0xb);
    if (!film_ || !white || skipHome_) {
        // carriage stands still: one constant-speed table entry
        a_.vf(0);
        a_.vs(0);
        a_.vss(0);
        a_.vh(0);
        unsigned div;
        if (!halfRes_ && !quarterRes_) {
            if (!res2400_) {
                a_.skipLine(3);
                div = 6;
            } else {
                a_.skipLine(1);
                div = 12;
            }
        } else {
            a_.skipLine(5);
            div = 4;
        }
        uint32_t v = (period * 24) / div;
        uint8_t t[12] = {uint8_t((v >> 24) | 0x80), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v), 0x80};
        a_.ramWrite(0x803fff, t, sizeof t);
    } else {
        // white reference of the film adapter: the carriage moves over the adapter's window
        motor_.period = int(period);
        readIni();
        motor_.speed = irLed_ ? 12.0f : res2400_ ? 6.0f : 2.0f;
        buildScanMotorTables(600, ini_[4] >> 1);
        a_.skipLine(3);
    }
    a_.moveSteps(0x14);
    a_.scanMotorStep((!film_ || skipHome_) ? 0 : 1);
    if (noLockSensor_) a_.scanMotorStep(1);
    if (white)
        lightOn();
    else
        allLampsOff();
    a_.colourMode(1);
    a_.firstPixel(0);
    a_.pixelCount(pixels);
    if (usb2_) {
        a_.flag(0x01, 5, true);  // by pixel: R G B interleaved
        planar_ = false;
    } else {
        a_.flag(0x01, 5, false);
        planar_ = true;
    }
    setRamSegment(0x52d0, 0);
    detectBlackMark(3);
    a_.fbfx(white ? 0 : 3);
    if (res2400_ && film_) a_.moveSpeed(0x10);
    a_.scan(true);
    a_.ramSelect();

    std::vector<uint8_t> line(size_t(pixels) * 6);
    std::vector<uint16_t> ch[3];
    for (auto& c : ch) c.resize(size_t(pixels) * kLines);
    for (unsigned l = 0; l < kLines; ++l) {
        a_.bridge().bulkRead(line.data(), line.size());
        size_t base = size_t(pixels) * l;
        for (unsigned p = 0; p < pixels; ++p)
            for (int c = 0; c < 3; ++c) {
                size_t o = planar_ ? (size_t(c) * pixels + p) * 2 : (size_t(p) * 3 + c) * 2;
                ch[c][base + p] = uint16_t(line[o] << 8 | line[o + 1]);
            }
    }
    lightOn();
    if (!film_ && !white) {
        // up to 30 s for the flatbed lamp to get back to 80% of its level
        for (int i = 0; i < 150 && lampCheck() < unsigned(0.8 * double(lampLevel)) ; ++i) delayMs(200);
    }

    unsigned first = 0, count = kLines;
    if (white) {
        // per pixel, sort the 20 readings in descending order and drop the 2 highest and 2 lowest
        for (auto& c : ch)
            for (unsigned p = 0; p < pixels; ++p)
                for (unsigned a = 0; a < kLines - 1; ++a)
                    for (unsigned b = a + 1; b < kLines; ++b) {
                        uint16_t& x = c[size_t(a) * pixels + p];
                        uint16_t& y = c[size_t(b) * pixels + p];
                        if (x < y) std::swap(x, y);
                    }
        first = 2;
        count = 16;
    }
    out.assign(size_t(pixels) * 3, 0);
    for (unsigned p = 0; p < pixels; ++p)
        for (int c = 0; c < 3; ++c) {
            uint32_t sum = 0;
            for (unsigned l = first; l < first + count; ++l) sum += ch[c][size_t(l) * pixels + p];
            out[size_t(c) * pixels + p] = uint16_t(sum / count);
        }
    if ((!white && !film_) || smoothShading_) smoothShading(out, pixels);

    a_.skipLine(0);
    a_.preset(0x02, a_.shadow(0x02) & 0xfd);
    if (!skipHome_) {
        if (film_ && white) checkCarriageAtLock();
        a_.scan(false);
        waitCarriageAtHome();
    } else {
        a_.scan(false);
    }
    a_.ledActive(false);
    lampSelected_ = true;
}

// replaces each value with the mean of the next 100 (same parity at 4800 dpi) unless it differs
// from it by more than 20, and subtracts 0x100
void Scanner::smoothShading(std::vector<uint16_t>& d, unsigned pixels) {
    const unsigned step = res2400_ ? 2 : 1;
    for (unsigned k = 0; k < step; ++k) {
        std::vector<uint16_t> t[3];
        for (unsigned p = k; p < pixels; p += step)
            for (int c = 0; c < 3; ++c) t[c].push_back(d[size_t(c) * pixels + p]);
        const unsigned m = pixels / step;
        for (unsigned u = 0; u < m; ++u) {
            unsigned w = m - u < 100 ? m - u : 100;
            for (int c = 0; c < 3; ++c) {
                uint32_t sum = 0;
                for (unsigned i = u; i < u + w; ++i) sum += t[c][i];
                uint16_t avg = uint16_t(sum / w);
                if (std::abs(int(avg) - int(t[c][u])) <= 0x14) t[c][u] = avg;
            }
        }
        unsigned i = 0;
        for (unsigned p = k; p < pixels; p += step, ++i)
            for (int c = 0; c < 3; ++c) d[size_t(c) * pixels + p] = uint16_t(t[c][i] - 0x100);
    }
}

// si_CalculateShadingData: per pixel R/G/B white gains (16 bit) followed by the black levels
std::vector<uint8_t> Scanner::shadingTable(const std::vector<uint16_t>& white,
                                           const std::vector<uint16_t>& black) {
    const unsigned n = res2400_ ? 0x52d0 : quarterRes_ ? 0xa5a : halfRes_ ? 0x14b4 : 0x2968;
    const uint32_t target = (film_ && filmKind_ == 3) ? 0x5f000000u : film_ ? 0x78000000u : 0x7d000000u;
    std::vector<uint8_t> t(280000, 0);
    size_t o = 0;
    for (unsigned p = 0; p < n; ++p) {
        uint32_t g[3];
        for (int c = 0; c < 3; ++c) {
            uint32_t w = white[size_t(c) * n + p], b = black[size_t(c) * n + p], d;
            if (!scanActive_)
                d = b < w ? w - b : 1;
            else
                d = w ? w : 1;
            g[c] = target / d;
            if (g[c] > 0x1fffe) g[c] = 0x1fffe;
            g[c] = (g[c] + 1) >> 1;
        }
        for (int c = 0; c < 3; ++c) {
            t[o + 2 * c] = uint8_t(g[c] >> 8);
            t[o + 2 * c + 1] = uint8_t(g[c]);
            uint16_t b = black[size_t(c) * n + p];
            t[o + 6 + 2 * c] = uint8_t(b >> 8);
            t[o + 7 + 2 * c] = uint8_t(b);
        }
        o += 12;
        if ((o & 0x1ff) == 0x1f8) o += 8;  // entries never straddle a 512-byte block
    }
    t.resize(o);
    return t;
}

// set_RAM_segment: split of the chip's buffer RAM between line delay and image data
void Scanner::setRamSegment(unsigned pixels, unsigned lines) {
    uint64_t img = (uint64_t(lines & 0xff) * (pixels & 0xffff) + 0x400) >> 10;
    uint64_t mid, lng, imgSeg, maxOff, maxImg;
    if (planar_) {
        mid = ((img * uint64_t(-3) + 0xf7f) & 0xffffffff) / 6;
        lng = mid * 2 + img;
        imgSeg = (mid * 3 + img * 3 + 0x80) & 0xffff;
        maxOff = ((mid & 0x3fffff) << 10) / (pixels & 0xffff) - 3;
        uint64_t lineBytes = segBits_ == 1 ? (((((pixels & 0xffff) + 7) >> 3) + 7) >> 3) << 3
                                           : uint64_t(pixels) * (segBits_ >> 3);
        maxImg = ((0xff6 - imgSeg) & 0x1fffff) << 11;
        maxImg /= uint64_t(segChannels_) * (lineBytes & 0xffff);
    } else {
        mid = ((img * uint64_t(-3) + 0xf7f) & 0xffffffff) / 3;
        lng = mid * 2 + img;
        imgSeg = 0;
        maxOff = ((mid & 0x3fffff) << 10) / (pixels & 0xffff) - 1;
        maxImg = 1;
    }
    a_.word(0x40, 0x41, 0x80);
    a_.word(0x42, 0x43, unsigned((mid + 0x80) & 0xffff));
    a_.word(0x44, 0x45, unsigned((lng + 0x80) & 0xffff));
    a_.word(0x46, 0x47, unsigned(imgSeg));
    maxImg -= 1;
    if ((maxOff & 0xffffffff) > 0xfff) maxOff = 0xfff;
    a_.maxOffsetRam(unsigned(maxOff & 0xffff));
    if ((maxImg & 0xffffffff) > 0x1fff) maxImg = 0x1fff;
    a_.maxImageRam(unsigned(maxImg & 0xffff));
}

// AFEGain: AFE gains so that the brightest pixel of the white reference reaches about 210
void Scanner::afeGain() {
    a_.analogReduce(false);
    if (film_ && !skipHome_) {
        buildShortGoHomeMotor();
        moveToFilmShadingPosition();
    }
    a_.hercs(false);
    identityColourMatrix();
    a_.maxImageRam(1);
    a_.outputFormat(true);
    shadingFlagsOff();
    a_.fetchOpticalBlack(false);
    a_.lineOffset(0);
    a_.colourMode(1);
    a_.compression(1);
    a_.ccdMode(0);
    ccdSetting(0);
    a_.scanMotorStep(1);
    if (irLed_) {
        // the LED lights only the middle of the line
        a_.firstPixel(0x1086);
        a_.pixelCount(0x758);
    } else {
        a_.firstPixel(0);
        a_.pixelCount(0x2968);
    }
    a_.fbfx(3);
    a_.motorDir(false);
    defaultAfeGain();
    MinMax m = measureLine();
    if (m.max[0] > 0xfe || m.max[1] > 0xfe || m.max[2] > 0xfe) {
        lampPwmAdjust();
        delayMs(500);
        m = measureLine();
    }
    bool dark = !irLed_ && m.max[0] < 8 && m.max[1] < 8 && m.max[2] < 8;
    const float target = irLed_ ? 120.0f : 210.0f;
    int code[3];
    float r[3];
    for (int c = 0; c < 3; ++c) {
        r[c] = target / float(m.max[c]);
        code[c] = afeGainCode(double(r[c]));
    }
    if (irLed_)
        for (int c = 0; c < 3; ++c) irAfeGain_[c] = uint8_t(code[c]);
    if (film_ && !irLed_) {
        // negative film: gains relative to the least amplified of R and G (Canon ignores B here)
        for (int c = 0; c < 3; ++c) afeRatio_[c] = r[c];
        float pf = double(r[0]) <= double(r[1]) ? r[0] : r[1];
        if (double(r[0]) < double(pf)) pf = r[0];
        negGain_ = pf;
        for (int c = 0; c < 3; ++c) {
            negRatio_[c] = float(double(r[c]) / double(pf));
            negAfe_[c] = uint8_t(afeGainCode(double(negRatio_[c])));
        }
    }
    a_.afe(0x28, uint8_t(code[0]));
    a_.afe(0x29, uint8_t(code[1]));
    a_.afe(0x2a, uint8_t(code[2]));
    a_.scan(false);
    a_.fbfx(0);
    if ((film_ && !skipHome_) || (noLockSensor_ && !film_)) {
        a_.moveSpeed(0x10);
        a_.autoGoHome(true);
        waitCarriageAtHome();
    }
    if (dark) fail("lamp does not light up", kErrLampDark);
}

// AFEOffset: AFE offsets so that the black level (lamps off) sits at 0x400 +- 0x100
void Scanner::afeOffset(unsigned res) {
    if (res < 0x4b0) {
        a_.analogReduce(true);
        ccdSetting(1);
        a_.pixelCount(0x14b4);
    } else {
        a_.analogReduce(false);
        ccdSetting(0);
        a_.pixelCount(0x2968);
    }
    allLampsOff();
    a_.fetchOpticalBlack(false);
    a_.lineOffset(0);
    a_.colourMode(1);
    a_.compression(3);
    a_.hercs(false);
    identityColourMatrix();
    a_.maxImageRam(1);
    a_.ccdMode(0);
    // a stationary motor table (Canon sends an uninitialised buffer that holds these bytes)
    static const uint8_t table[8] = {0x80, 0x00, 0x03, 0x80, 0x80, 0x00, 0x00, 0x00};
    a_.ramWrite(0x803fff, table, sizeof table);
    a_.moveSteps(1);
    a_.outputFormat(true);
    shadingFlagsOff();
    a_.scanMotorStep(1);
    a_.firstPixel(0);
    a_.averaging(1);
    a_.fbfx(3);
    a_.motorDir(false);

    long val[3] = {0x80, 0x80, 0x80};
    unsigned step[3] = {0x40, 0x40, 0x40};
    bool done[3] = {false, false, false};
    int first[3] = {0, 0, 0};
    for (int it = 0; it < 8; ++it) {
        for (int c = 0; c < 3; ++c)
            if (!done[c]) a_.afe(uint8_t(0x20 + c), uint8_t(val[c]));
        a_.scan(true);
        for (;;) {
            unsigned hi = a_.read(0x1a) & 0x1f;
            if ((hi << 8 | a_.read(0x19)) != 0) break;
            unsigned rhi = a_.read(0x18);
            if ((rhi << 8 | a_.read(0x17)) != 0) break;
        }
        a_.scan(false);
        int16_t mn[3];
        for (int c = 0; c < 3; ++c) {
            a_.channelSelect(uint8_t(c));
            mn[c] = int16_t(a_.minValue());
        }
        if (it == 0) {
            for (int c = 0; c < 3; ++c) {
                first[c] = int16_t(mn[c] - 0x400);
                int a = first[c] < 0 ? -first[c] : first[c];
                if (a < 0x101)
                    done[c] = true;
                else if (first[c] < 1)
                    val[c] = 0x3f;
                else
                    val[c] = long(step[c]) + 0x80;
            }
        } else {
            for (int c = 0; c < 3; ++c) {
                if (done[c]) continue;
                int d = int16_t(mn[c] - 0x400);
                int a = mn[c] < 0x400 ? int16_t(0x400 - mn[c]) : d;
                if (a < 0x101)
                    done[c] = true;
                else if (first[c] > 0 && d < 0)
                    val[c] -= step[c];
                else if (first[c] < 0 && d > 0)
                    val[c] += step[c];
            }
            for (int c = 0; c < 3; ++c) step[c] >>= 1;
            for (int c = 0; c < 3; ++c)
                if (!done[c] && first[c] < 0) val[c] -= step[c];
            for (int c = 0; c < 3; ++c)
                if (!done[c] && first[c] > 0) val[c] += step[c];
        }
    }
    for (int c = 0; c < 3; ++c) a_.afe(uint8_t(0x20 + c), uint8_t(val[c]));
    for (int c = 0; c < 3; ++c) afeOffsets_[c] = uint8_t(val[c]);
    if (irLed_ || (film_ && filmKind_ == 3))
        for (int c = 0; c < 3; ++c) irAfeOffsets_[c] = uint8_t(val[c]);
    lampSelected_ = false;
    if (!scanActive_) lightOn();
    a_.scan(false);
    a_.fbfx(0);
}

}  // namespace cs8000f
