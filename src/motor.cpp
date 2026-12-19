// Motor tables: acceleration ramp, constant scan speed, deceleration, parking ramp.
// The ramp shapes are Canon's measured tables (read from the user's Canon library); the way
// they are combined follows Canon's driver so the carriage moves exactly as with it.
#include "scanner.h"

namespace cs8000f {

namespace {
// Canon's data section: ramp tables (u32 entries, in 1/20.8 motor clock units)
constexpr uint32_t kRamp = 0x1001e6b4;        // main ramp (0x49b entries; [1..] = go-home table)
constexpr uint32_t kRampShort = 0x1001cbe0;   // short ramp (0xce entries)
constexpr uint32_t kRampStartA = 0x1001cf20;  // start ramp for short feeds (0x1cf entries)
constexpr uint32_t kRampStartB = 0x1001d730;
constexpr uint32_t kDecel1200 = 0x1001e698;   // deceleration tables per resolution
constexpr uint32_t kDecel600 = 0x1001e4d8;
constexpr uint32_t kDecel300 = 0x1001e010;
constexpr double kScale = 20.8;

void put32(std::vector<uint8_t>& t, uint32_t v) {
    t.push_back(uint8_t(v >> 24));
    t.push_back(uint8_t(v >> 16));
    t.push_back(uint8_t(v >> 8));
    t.push_back(uint8_t(v));
}
void markLast(std::vector<uint8_t>& t) { t[t.size() - 4] |= 0x80; }
}  // namespace

void Scanner::buildScanMotorTables(unsigned dpi, unsigned steps) {
    const MotorState& m = motor_;
    const unsigned div = quarterRes_ ? 2 : 1;
    double speed = m.speed;
    if (m.doubleStep) speed = float(speed * 2.0);

    // constant speed step period
    uint32_t base = uint32_t(m.period) * 24, v;
    if (!m.doubleStep)
        v = base / (4800 / dpi);
    else if (dpi < 4800)
        v = base / (4800 / (dpi * 2));
    else
        v = base * 2;
    if (m.halfPeriod) v /= 2;
    const uint32_t vFlag = v | 0x80000000u;

    auto ramp = [&](uint32_t table, unsigned i) {  // entry / div / 20.8
        return uint32_t(double(float(double(d_.u32(table + 4 * i))) / float(div)) / kScale);
    };
    auto plain = [&](uint32_t table, unsigned i) {  // entry / 20.8
        return uint32_t(double(float(double(d_.u32(table + 4 * i)))) / kScale);
    };
    const uint32_t vClocks = uint32_t(kScale * double(v));

    std::vector<uint8_t> t;
    unsigned head = 0;  // entries before the constant-speed part
    if (steps != 0) {
        unsigned n = 0;
        bool shortStart = false;
        if (steps < 0x514 && !m.halfPeriod) {
            while (n < 0x49b && kScale * double(v) <= double(d_.u32(kRamp + 4 * n) / div)) ++n;
            if (steps <= (n >> 1) + 1u) {
                shortStart = true;
                n = 0;
                while (n < 0x1cf && kScale * double(v) <= double(d_.u32(kRampStartA + 4 * n))) ++n;
            }
            if (n < 10) {
                for (unsigned i = 0; i < 0xce; ++i) put32(t, plain(kRampShort, i));
                markLast(t);
                unsigned j = 0;
                while (j < 0xce && d_.u32(kRampShort + 4 * (0xcd - j)) < vClocks) ++j;
                if (j != 0 && j % 2 == 0) --j;
                put32(t, steps - (film_ ? 0x67 : 0x7b) - ((j + 1) >> 1));
                for (unsigned u = 0; u < j; ++u) put32(t, plain(kRampShort, 0xcd - u));
                head = j + 0xce;
            } else {
                if (n % 2) --n;
                for (unsigned i = 0; i < n; ++i) put32(t, ramp(shortStart ? kRampStartB : kRamp, i));
                markLast(t);
                put32(t, steps - (n >> 1) - 0x14);
                head = n + 1;
            }
        } else {
            for (unsigned i = 0; i < 0x49b; ++i) put32(t, ramp(kRamp, i));
            markLast(t);
            unsigned j = 0;
            while (j < 0x49b && d_.u32(kRamp + 4 * (0x49a - j)) < vClocks) ++j;
            if (j != 0) {
                if (!m.halfPeriod) {
                    if (j % 2 == 0) --j;
                } else {
                    j = (j >> 2) * 4 - 1;
                }
            }
            if (!m.halfPeriod)
                put32(t, steps - ((j + 1) >> 1) - (film_ ? 0x24d : 0x261));
            else
                put32(t, steps - ((j + 1) >> 2) - (film_ ? 0x126 : 0x13a));
            for (unsigned u = 0; u < j; ++u) put32(t, ramp(kRamp, 0x49a - u));
            head = j + 0x49c;
        }
        if (!film_) {
            put32(t, vFlag);
            put32(t, 0x14);
            head += 2;
        }
    }
    put32(t, vFlag);
    put32(t, 0x80000000u);
    put32(t, vFlag);
    const size_t decelStart = t.size();
    unsigned total;
    auto decel = [&](uint32_t table, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            uint32_t a = uint32_t(float(speed * double(float(double(d_.u32(table + 4 * (count - 1 - i)))))));
            put32(t, uint32_t(double(float(double(a))) / kScale));
        }
        markLast(t);
    };
    switch (dpi) {
    case 4800:
    case 2400:
        for (int i = 0; i < 0x13; ++i) put32(t, v);
        markLast(t);
        total = head + 0x16;
        break;
    case 1200:
        decel(kDecel1200, 7);
        total = head + 10;
        break;
    case 600:
        decel(kDecel600, 0x6f);
        total = head + 0x72;
        break;
    case 300:
        decel(kDecel300, 0x131);
        total = head + 0x134;
        break;
    case 75:
    case 150:
        decel(kRamp + 4, 0x47a);  // Canon walks kRamp[0x47a..1]
        total = head + 0x47d;
        break;
    default:
        throw ScanError("unsupported motor resolution " + std::to_string(dpi), 0x97);
    }
    (void)decelStart;
    a_.ramWrite(0x803fff, t.data(), size_t(total) * 4);
    // parking ramp: the last (total - head - 2) entries
    unsigned park = total - (head + 3) + 1;
    a_.ramWrite(0x801fff, t.data() + t.size() - size_t(park) * 4, size_t(park) * 4);
}

}  // namespace cs8000f
