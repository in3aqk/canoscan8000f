// Replays a session recorded from Canon's driver (re/emu/capture.py) as a Transport:
// reads return the recorded answers, writes must match the recorded ones byte for byte.
// The test drives the native driver through the same sequence of API calls; each call must
// consume exactly the USB traffic and clock readings Canon's driver produced for it.
#pragma once
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "transport.h"

namespace cs8000f {

struct Event {
    std::string k, f, d;
    long r = -1, v = -1, wv = -1, wi = -1, n = -1, off = -1, err = -1;
    std::vector<long> args;
};

class ReplayTransport : public Transport {
public:
    explicit ReplayTransport(const std::string& dir);

    // move to the next recorded call of API `api` (calls of other APIs in between are an error
    // unless skipOthers); returns false at the end of the session
    bool beginCall(int api, bool skipOthers = false);
    // checks that the call consumed all its traffic; returns Canon's result code (r)
    // and stores Canon's error code in lastErr()
    long endCall();
    long lastErr() const { return lastErr_; }
    int peekNextApi() const;                       // next API index in the trace (-1 at end)
    std::string scanSpec() const;                  // last "scan" marker seen
    bool lampIr() const { return lampIr_; }        // last "lamp" marker: IR LED selected
    bool lampFilm() const { return lampFilm_; }    // last "lamp" marker: film adapter (or flatbed)
    long arg(size_t i) const;                      // argument i of the current call

    void controlOut(uint16_t code, uint16_t index, const uint8_t* data, uint16_t len) override;
    void controlIn(uint16_t code, uint16_t index, uint8_t* data, uint16_t len) override;
    void bulkOut(const uint8_t* data, size_t len) override;
    void bulkIn(uint8_t* data, size_t len) override;
    void sleepMs(unsigned ms) override;  // must match Canon's pauses
    uint32_t ticks() override;   // the recorded TickCount values, in order

    size_t matched() const { return matched_; }
    std::string context() const;

private:
    const Event& next(const char* what);
    [[noreturn]] void mismatch(const std::string& msg) const;

    std::vector<Event> ev_;
    size_t pos_ = 0, matched_ = 0, tickPos_ = 0, callEnd_ = 0, callStart_ = 0;
    int callApi_ = -1;
    long lastErr_ = 0;
    uint8_t sel_ = 0;
    std::string spec_;
    bool lampIr_ = false, lampFilm_ = true;
    std::ifstream bin_;
    std::vector<std::string> recentFn_;
};

}  // namespace cs8000f
