// Register level of the scanner chip behind the GL640 bridge.
//
// The chip registers are written one whole byte at a time; the driver keeps a shadow copy so
// that a field can be changed without reading the register back (as Canon's driver does).
// Register map (from the names of Canon's register setters, set_<name>_p<reg>):
//   01 b0 EPP width, b2 normal shift, b3 white shading, b4 black shading, b5 by pixel,
//      b6 first gamma, b7 second gamma
//   02 b0 MTST (motor test), b1 scan, b2 MMV, b3 MMVT, [4:2] FB/FX, b6 motor dir, b7 auto go home
//   03 b0 error blink, b2 WPC, b3 at home (read)        04 watchdog timer
//   05 [0:2] colour mode, b2 analog reduce, [3:2] CCD mode, b5 D1M, [6:2] CSEL
//   06 b0 invert, b3 output format, [4:2] compression, b6 fetch optical black, b7 HERCS
//   07 [0:4] pixel averaging, b4 P4A4                    08 base time
//   09/0a line time   0b/0c process time   10/11 first pixel   12/13 pixel count
//   14 CCD line offset   15/16 limits   17/18 offset RAM   19/1a image RAM (read: lines buffered)
//   1b/1c move steps   1d move speed   1e/1f forward/backward steps
//   20 [0:4] skip line, [4:2] scan motor step, [6:2] go-home motor step
//   21/22/23 RAM address, 24 RAM data port   25/26 AFE address/data
//   29 [0:4] flatbed lamp timeout, b4 flatbed lamp   2a [0:4] film lamp timeout, b4 film lamp
//   2b/2c/2d lamp PWM   2e limit step / buttons   2f LED   30 channel select
//   33/34 digital gain   34/35 max (read)   36 go-home steps / 36/37 min (read)   37/38 matrix
//   40..47 RAM segments   48/49 VS/VF/VSS/VH   50 CCD signal polarities   52..55 CCD reset/clamp
//   60 b0 VAROS, b1 IR, [4:2] clock, b7 AFE clamp   61..63 PWM VAROS/IR
//   64 b0 PKAS, b1 PK, b2 PKBS, [3:2] PK_LSEL, b6 ALOCK (read)   65..6d black mark / lock
//   70..75 dummy pixels R/G/B
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gl640.h"

namespace cs8000f {

class Asic {
public:
    explicit Asic(Gl640& bridge) : b_(bridge) {}
    Gl640& bridge() { return b_; }
    Transport& transport() { return b_.transport(); }

    // writes (shadowed)
    void byte(uint8_t reg, uint8_t v);                         // whole register
    void field(uint8_t reg, int shift, int width, unsigned v);  // bit field
    void flag(uint8_t reg, int bit, bool on);
    void word(uint8_t lo, uint8_t hi, unsigned v) {             // little-endian pair
        byte(lo, v & 0xff);
        byte(hi, (v >> 8) & 0xff);
    }
    uint8_t shadow(uint8_t reg) const { return sh_[reg]; }
    void preset(uint8_t reg, uint8_t v) { sh_[reg] = v; }   // shadow only, no USB

    // reads (from the chip)
    uint8_t read(uint8_t reg) { return b_.readRegister(reg); }
    bool readFlag(uint8_t reg, int bit) { return (read(reg) >> bit) & 1; }

    // chip RAM (gamma, shading, motor tables, scratch): the address registers hold the
    // address of the byte *before* the first one transferred
    void ramWrite(uint32_t addr, const uint8_t* data, size_t n);
    void ramWrite(uint32_t addr, const std::vector<uint8_t>& d) { ramWrite(addr, d.data(), d.size()); }
    void ramRead(uint32_t addr, uint8_t* data, size_t n);
    void ramSetAddress(uint32_t addr);
    void ramSelect() { b_.selectRegister(0x24); }

    // named fields used by the driver
    void motorTest(bool on) { flag(0x02, 0, on); }
    void scan(bool on) { flag(0x02, 1, on); }
    void fbfx(unsigned v) { field(0x02, 4, 2, v); }
    void motorDir(bool on) { flag(0x02, 6, on); }
    void autoGoHome(bool on) { flag(0x02, 7, on); }
    void errorBlink(bool on) { flag(0x03, 0, on); }
    void wpc(bool on) { flag(0x03, 2, on); }
    bool atHome() { return readFlag(0x03, 3); }
    uint8_t watchdog() { return read(0x04); }
    void setWatchdog(uint8_t v) { byte(0x04, v); }
    void colourMode(unsigned v) { field(0x05, 0, 2, v); }
    void analogReduce(bool on) { flag(0x05, 2, on); }
    void ccdMode(unsigned v) { field(0x05, 3, 2, v); }
    void d1m(bool on) { flag(0x05, 5, on); }
    void invert(bool on) { flag(0x06, 0, on); }
    void outputFormat(bool on) { flag(0x06, 3, on); }
    void compression(unsigned v) { field(0x06, 4, 2, v); }
    void fetchOpticalBlack(bool on) { flag(0x06, 6, on); }
    void hercs(bool on) { flag(0x06, 7, on); }
    void averaging(unsigned n) { field(0x07, 0, 4, n); }
    void p4a4(bool on) { flag(0x07, 4, on); }
    void baseTime(uint8_t v) { byte(0x08, v); }
    void lineTime(unsigned v) { word(0x09, 0x0a, v); }
    void processTime(unsigned v) { word(0x0b, 0x0c, v); }
    void firstPixel(unsigned v) { word(0x10, 0x11, v); }
    void pixelCount(unsigned v) { word(0x12, 0x13, v); }
    void lineOffset(uint8_t v) { byte(0x14, v); }
    // Canon keeps only 4 bits of the high byte (bit 12 of a 0x1fff limit is lost)
    void maxOffsetRam(unsigned v) { byte(0x17, v & 0xff); field(0x18, 0, 4, (v >> 8) & 0xf); }
    void maxImageRam(unsigned v) { byte(0x19, v & 0xff); field(0x1a, 0, 5, (v >> 8) & 0xf); }
    unsigned linesInBuffer() { unsigned hi = read(0x1a); return hi << 8 | read(0x19); }
    unsigned linesInRam() { unsigned hi = read(0x18); return hi << 8 | read(0x17); }
    void moveSteps(unsigned v) { word(0x1b, 0x1c, v); }
    void moveSpeed(uint8_t v) { byte(0x1d, v); }
    void forwardSteps(uint8_t v) { byte(0x1e, v); }
    void backwardSteps(uint8_t v) { byte(0x1f, v); }
    void skipLine(unsigned v) { field(0x20, 0, 4, v); }
    void scanMotorStep(unsigned v) { field(0x20, 4, 2, v); }
    void goHomeMotorStep(unsigned v) { field(0x20, 6, 2, v); }
    void afe(uint8_t addr, uint8_t data) { byte(0x25, addr); byte(0x26, data); }
    void flatbedLampTimeout(unsigned v) { field(0x29, 0, 4, v); }
    void filmLampTimeout(unsigned v) { field(0x2a, 0, 4, v); }
    void flatbedLamp(bool on) {
        if (on) filmLamp(false);
        flag(0x29, 4, on);
    }
    void filmLamp(bool on) {
        if (on) flatbedLamp(false);
        flag(0x2a, 4, on);
    }
    bool flatbedLampOn() { return readFlag(0x29, 4); }
    bool filmLampOn() { return readFlag(0x2a, 4); }
    void lampPwm(unsigned film, unsigned flatbed) {
        byte(0x2b, film & 0xff);
        byte(0x2c, flatbed & 0xff);
        byte(0x2d, ((film >> 4) & 0x30) | ((flatbed >> 8) & 3));
    }
    void limitStep(uint8_t v) { byte(0x2e, v); }
    void led(unsigned a, unsigned b) { field(0x2f, 0, 6, (b & 7) | (a & 7) << 3); }
    void ledActive(bool on) { flag(0x2f, 7, on); }
    void channelSelect(uint8_t c) { byte(0x30, c); }
    void digitalGain(unsigned v) { word(0x33, 0x34, v); }
    unsigned maxValue() { unsigned hi = read(0x35); return hi << 8 | read(0x34); }
    void goHomeSteps(uint8_t v) { byte(0x36, v); }
    unsigned minValue() { unsigned hi = read(0x37); return hi << 8 | read(0x36); }
    void colourMatrix(unsigned v) { word(0x37, 0x38, v); }
    void vf(unsigned v) { field(0x48, 1, 3, v); }
    void vs(unsigned v) { field(0x48, 5, 3, v); }
    void vss(unsigned v) { field(0x49, 1, 3, v); }
    void vh(unsigned v) { field(0x49, 5, 3, v); }
    void ccdReset(uint8_t start, uint8_t end) { byte(0x52, start); byte(0x53, end); }
    void ccdClamp(uint8_t start, uint8_t end) { byte(0x54, start); byte(0x55, end); }
    void varos(bool on) { flag(0x60, 0, on); }
    void irPwm(unsigned varos, unsigned ir) {
        byte(0x61, varos & 0xff);
        byte(0x62, ir & 0xff);
        byte(0x63, ((ir >> 4) & 0x30) | ((varos >> 8) & 3));
    }
    void ir(bool on) { flag(0x60, 1, on); }
    void clock(unsigned v) { field(0x60, 4, 2, v); }
    void afeClamp(bool on) { flag(0x60, 7, on); }
    void dummyPixels(unsigned r, unsigned g, unsigned b) {
        word(0x70, 0x71, r);
        word(0x72, 0x73, g);
        word(0x74, 0x75, b);
    }
    bool carriageLocked() { return !readFlag(0x64, 6); }

private:
    void put(uint8_t reg) { b_.writeRegister(reg, sh_[reg]); }
    Gl640& b_;
    uint8_t sh_[256] = {};
};

}  // namespace cs8000f
