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

ReplayTransport::ReplayTransport(const std::string& dir, int api, int occurrence)
    : bin_(dir + "/bulk_in.bin", std::ios::binary) {
    std::ifstream f(dir + "/events.jsonl");
    if (!f) throw std::runtime_error("cannot open " + dir + "/events.jsonl");
    std::string line;
    int seen = -1;
    bool in = false;
    while (std::getline(f, line)) {
        std::string k = str(line, "k");
        if (k == "api" && num(line, "n") == api) {
            if (++seen == occurrence) {
                in = true;
                continue;
            }
        }
        if (!in) continue;
        if (k == "ret" && num(line, "n") == api) break;
        if (!isUsb(k) && k != "fn") continue;
        Event e;
        e.k = k;
        e.f = str(line, "f");
        e.d = str(line, "d");
        e.r = num(line, "r");
        e.v = num(line, "v");
        e.wv = num(line, "wv");
        e.wi = num(line, "wi");
        e.n = num(line, "n");
        e.off = num(line, "off");
        ev_.push_back(e);
    }
    if (!in) throw std::runtime_error("API call not found in trace");
}

const Event& ReplayTransport::next(const char* what) {
    while (pos_ < ev_.size() && ev_[pos_].k == "fn") {
        recentFn_.push_back(ev_[pos_].f);
        if (recentFn_.size() > 6) recentFn_.erase(recentFn_.begin());
        ++pos_;
    }
    if (pos_ >= ev_.size()) mismatch(std::string("trace finished, driver still doing ") + what);
    ++matched_;
    return ev_[pos_++];
}

size_t ReplayTransport::remaining() const {
    size_t n = 0;
    for (size_t i = pos_; i < ev_.size(); ++i) n += isUsb(ev_[i].k);
    return n;
}

std::string ReplayTransport::context() const {
    std::string s = "after " + std::to_string(matched_) + " matched transfers; Canon was in:";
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
