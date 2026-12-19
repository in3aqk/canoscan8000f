#include "replay.h"

#include <cstdio>
#include <cstring>
#include <sstream>

namespace cs8000f {

namespace {

long num(const std::string& s, const char* key) {
    std::string pat = std::string("\"") + key + "\":";
    size_t p = s.find(pat);
    if (p == std::string::npos) return -1;
    return std::strtol(s.c_str() + p + pat.size(), nullptr, 10);
}

std::string str(const std::string& s, const char* key) {
    std::string pat = std::string("\"") + key + "\":\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return {};
    p += pat.size();
    return s.substr(p, s.find('"', p) - p);
}

std::string hex(const uint8_t* d, size_t n) {
    static const char* h = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += h[d[i] >> 4];
        s += h[d[i] & 15];
    }
    return s;
}

bool isUsb(const std::string& k) {
    return k == "w" || k == "r" || k == "co" || k == "ci" || k == "bo" || k == "bi";
}

}  // namespace

ReplayTransport::ReplayTransport(const std::string& dir) : bin_(dir + "/bulk_in.bin", std::ios::binary) {
    std::ifstream f(dir + "/events.jsonl");
    if (!f) throw std::runtime_error("cannot open " + dir + "/events.jsonl");
    std::string line;
    while (std::getline(f, line)) {
        std::string k = str(line, "k");
        if (!isUsb(k) && k != "fn" && k != "t" && k != "api" && k != "ret" && k != "scan" && k != "sleep" && k != "lamp") continue;
        Event e;
        e.k = k;
        e.f = k == "scan" ? str(line, "spec") : str(line, "f");
        e.d = str(line, "d");
        e.r = num(line, "r");
        e.v = num(line, "v");
        e.wv = num(line, "wv");
        e.wi = num(line, "wi");
        e.n = num(line, "n");
        e.off = num(line, "off");
        e.err = num(line, "err");
        if (k == "sleep") e.v = num(line, "ms");
        if (k == "lamp") {
            e.v = line.find("\"ir\":true") != std::string::npos;
            e.n = line.find("\"film\":false") == std::string::npos;  // older traces: film only
        }
        if (k == "api") {
            size_t a = line.find("\"args\": [");
            if (a == std::string::npos) a = line.find("\"args\":[");
            if (a != std::string::npos) {
                a = line.find('[', a) + 1;
                size_t b = line.find(']', a);
                std::string list = line.substr(a, b - a);
                size_t p = 0;
                while (p < list.size()) {
                    size_t q = list.find(',', p);
                    if (q == std::string::npos) q = list.size();
                    std::string item = list.substr(p, q - p);
                    if (item.find_first_of("0123456789") != std::string::npos) e.args.push_back(std::stol(item));
                    p = q + 1;
                }
            }
        }
        ev_.push_back(e);
    }
}

int ReplayTransport::peekNextApi() const {
    for (size_t i = pos_; i < ev_.size(); ++i)
        if (ev_[i].k == "api") return int(ev_[i].n);
    return -1;
}

std::string ReplayTransport::scanSpec() const { return spec_; }

bool ReplayTransport::beginCall(int api, bool skipOthers) {
    for (;;) {
        while (pos_ < ev_.size() && ev_[pos_].k != "api") {
            if (isUsb(ev_[pos_].k)) mismatch("USB traffic outside an API call");
            if (ev_[pos_].k == "scan") spec_ = ev_[pos_].f;
            if (ev_[pos_].k == "lamp") {
                lampIr_ = ev_[pos_].v == 1;
                lampFilm_ = ev_[pos_].n == 1;
            }
            ++pos_;
        }
        if (pos_ >= ev_.size()) return false;
        if (ev_[pos_].n == api) break;
        if (!skipOthers)
            mismatch("expected a call of API " + std::to_string(api) + ", trace has API " +
                     std::to_string(ev_[pos_].n));
        // skip the whole other call (it must not have USB traffic we care about)
        while (pos_ < ev_.size() && !(ev_[pos_].k == "ret")) ++pos_;
        ++pos_;
    }
    callApi_ = api;
    callStart_ = pos_;
    ++pos_;
    tickPos_ = pos_;
    callEnd_ = pos_;
    while (callEnd_ < ev_.size() && !(ev_[callEnd_].k == "ret" && ev_[callEnd_].n == api)) ++callEnd_;
    return true;
}

long ReplayTransport::endCall() {
    while (pos_ < callEnd_ && !isUsb(ev_[pos_].k)) {
        if (ev_[pos_].k == "sleep") mismatch("driver finished the call, Canon still paused " + std::to_string(ev_[pos_].v) + " ms");
        ++pos_;
    }
    if (pos_ < callEnd_) mismatch("driver finished the call, Canon did more USB traffic");
    for (size_t i = tickPos_; i < callEnd_; ++i)
        if (ev_[i].k == "t") mismatch("driver finished the call, Canon read the clock more times");
    if (callEnd_ >= ev_.size()) mismatch("call has no recorded return");
    lastErr_ = ev_[callEnd_].err;
    pos_ = callEnd_ + 1;
    return ev_[callEnd_].r;
}

void ReplayTransport::sleepMs(unsigned ms) {
    // Canon's pauses (DelayTime / delay_mini_second) must come at the same point and last as long
    size_t p = pos_;
    while (p < callEnd_ && !isUsb(ev_[p].k) && ev_[p].k != "sleep") ++p;
    if (p >= callEnd_ || ev_[p].k != "sleep")
        mismatch("driver pauses " + std::to_string(ms) + " ms, Canon did not pause here");
    if (ev_[p].v != long(ms))
        mismatch("driver pauses " + std::to_string(ms) + " ms, Canon paused " + std::to_string(ev_[p].v) + " ms");
    ev_[p].k = "slept";
}

const Event& ReplayTransport::next(const char* what) {
    while (pos_ < callEnd_ && !isUsb(ev_[pos_].k)) {
        if (ev_[pos_].k == "sleep")
            mismatch(std::string("Canon paused ") + std::to_string(ev_[pos_].v) + " ms before this " + what);
        if (ev_[pos_].k == "fn") {
            recentFn_.push_back(ev_[pos_].f);
            if (recentFn_.size() > 6) recentFn_.erase(recentFn_.begin());
        }
        ++pos_;
    }
    if (pos_ >= callEnd_) mismatch(std::string("Canon's call ended, driver still doing ") + what);
    ++matched_;
    return ev_[pos_++];
}

long ReplayTransport::arg(size_t i) const {
    // the current call's api event precedes its traffic
    for (size_t p = callStart_; p < ev_.size(); ++p)
        if (ev_[p].k == "api") return i < ev_[p].args.size() ? ev_[p].args[i] : -1;
    return -1;
}

uint32_t ReplayTransport::ticks() {
    while (tickPos_ < callEnd_ && ev_[tickPos_].k != "t") ++tickPos_;
    if (tickPos_ >= callEnd_) mismatch("driver reads the clock more often than Canon did");
    return uint32_t(ev_[tickPos_++].v);
}

std::string ReplayTransport::context() const {
    std::string s = "API " + std::to_string(callApi_) + ", after " + std::to_string(matched_) +
                    " matched transfers; Canon was in:";
    for (const auto& f : recentFn_) s += " " + f;
    return s;
}

void ReplayTransport::mismatch(const std::string& msg) const {
    throw std::runtime_error("REPLAY MISMATCH: " + msg + "\n  " + context());
}

void ReplayTransport::controlOut(uint16_t code, uint16_t index, const uint8_t* data, uint16_t len) {
    if (code == 0x83) {  // EPP address: not an event by itself
        sel_ = data[0];
        return;
    }
    const Event& e = next("control out");
    char buf[160];
    if (code == 0x85) {
        if (e.k != "w" || e.r != sel_ || e.v != data[0]) {
            std::snprintf(buf, sizeof buf, "driver wrote reg %02x=%02x, Canon: %s r%02lx=%02lx", sel_,
                          data[0], e.k.c_str(), e.r, e.v);
            mismatch(buf);
        }
        return;
    }
    std::string h = hex(data, len);
    if (e.k != "co" || e.wv != code || e.wi != index || e.d != h) {
        std::snprintf(buf, sizeof buf, "driver control out %x/%x:%s, Canon: %s %lx/%lx:%s", code, index,
                      h.c_str(), e.k.c_str(), e.wv, e.wi, e.d.c_str());
        mismatch(buf);
    }
}

void ReplayTransport::controlIn(uint16_t code, uint16_t index, uint8_t* data, uint16_t len) {
    const Event& e = next("control in");
    char buf[160];
    if (code == 0x84) {
        if (e.k != "r" || e.r != sel_) {
            std::snprintf(buf, sizeof buf, "driver read reg %02x, Canon: %s r%02lx", sel_, e.k.c_str(), e.r);
            mismatch(buf);
        }
        data[0] = uint8_t(e.v);
        return;
    }
    if (e.k != "ci" || e.wv != code) {
        std::snprintf(buf, sizeof buf, "driver control in %x, Canon: %s %lx", code, e.k.c_str(), e.wv);
        mismatch(buf);
    }
    for (uint16_t i = 0; i < len && 2 * i + 1 < e.d.size(); ++i)
        data[i] = uint8_t(std::stoi(e.d.substr(2 * i, 2), nullptr, 16));
}

void ReplayTransport::bulkOut(const uint8_t* data, size_t len) {
    const Event& e = next("bulk out");
    std::string h = hex(data, len);
    if (e.k != "bo" || e.d != h) {
        size_t i = 0;
        while (i < h.size() && i < e.d.size() && h[i] == e.d[i]) ++i;
        char buf[200];
        std::snprintf(buf, sizeof buf, "driver bulk out %zu bytes, Canon: %s %zu bytes; first difference at byte %zu (%s vs %s)",
                      len, e.k.c_str(), e.d.size() / 2, i / 2, h.substr(i & ~size_t(1), 16).c_str(),
                      e.d.substr(i & ~size_t(1), 16).c_str());
        mismatch(buf);
    }
}

void ReplayTransport::bulkIn(uint8_t* data, size_t len) {
    const Event& e = next("bulk in");
    if (e.k != "bi" || size_t(e.n) != len) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "driver bulk in %zu bytes, Canon: %s %ld", len, e.k.c_str(), e.n);
        mismatch(buf);
    }
    bin_.seekg(e.off);
    bin_.read(reinterpret_cast<char*>(data), std::streamsize(len));
}

}  // namespace cs8000f
