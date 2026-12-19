// Replays a session recorded from Canon's driver (re/emu/capture.py) as a Transport:
// reads return the recorded answers, writes must match the recorded ones byte for byte.
#pragma once
#include <cstdint>
#include <deque>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "transport.h"

namespace cs8000f {

struct Event {
    std::string k, f, d;
    long r = -1, v = -1, wv = -1, wi = -1, n = -1, off = -1;
};

class ReplayTransport : public Transport {
public:
    // dir: trace directory; api: public API index; occurrence: 0 = first call of that API
    ReplayTransport(const std::string& dir, int api, int occurrence = 0);

    void controlOut(uint16_t code, uint16_t index, const uint8_t* data, uint16_t len) override;
    void controlIn(uint16_t code, uint16_t index, uint8_t* data, uint16_t len) override;
    void bulkOut(const uint8_t* data, size_t len) override;
    void bulkIn(uint8_t* data, size_t len) override;
    void sleepMs(unsigned ms) override { now_ += ms; }
    double nowMs() override { return now_ += 1.0; }

    size_t matched() const { return matched_; }
    size_t remaining() const;   // USB events not consumed
    std::string context() const;

private:
    const Event& next(const char* what);
    [[noreturn]] void mismatch(const std::string& msg) const;

    std::vector<Event> ev_;
    size_t pos_ = 0, matched_ = 0;
    uint8_t sel_ = 0;
    double now_ = 0;
    std::ifstream bin_;
    std::vector<std::string> recentFn_;
};

}  // namespace cs8000f
