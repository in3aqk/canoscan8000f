// C interface of the native driver (cs8000f.h).
#include "cs8000f.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "scanner.h"

using namespace cs8000f;

namespace {

struct CancelledError : std::runtime_error {
    CancelledError() : std::runtime_error("cancelled") {}
};

// USB transport that can be interrupted from another thread
class CancellableTransport : public Transport {
public:
    std::atomic<bool> cancel{false};
    void controlOut(uint16_t code, uint16_t index, const uint8_t* d, uint16_t n) override {
        check();
        usb_.controlOut(code, index, d, n);
    }
    void controlIn(uint16_t code, uint16_t index, uint8_t* d, uint16_t n) override {
        check();
        usb_.controlIn(code, index, d, n);
    }
    void bulkOut(const uint8_t* d, size_t n) override {
        check();
        usb_.bulkOut(d, n);
    }
    void bulkIn(uint8_t* d, size_t n) override {
        check();
        usb_.bulkIn(d, n);
    }
    void sleepMs(unsigned ms) override {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            check();
            std::this_thread::sleep_for(std::min(std::chrono::milliseconds(20),
                std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now())));
        }
    }
    uint32_t ticks() override { return usb_.ticks(); }

private:
    void check() {
        if (cancel) throw CancelledError();
    }
    UsbTransport usb_;
};

}  // namespace

struct cs_scanner {
    std::unique_ptr<CanonData> data;
    std::unique_ptr<CancellableTransport> usb;
    std::unique_ptr<Gl640> bridge;
    std::unique_ptr<Asic> asic;
    std::unique_ptr<Scanner> scanner;
    std::string error;
    int code = 0;
};

namespace {
template <class F>
int guard(cs_scanner* s, F f) {
    s->usb->cancel = false;
    try {
        return f();
    } catch (const CancelledError&) {
        s->error = "cancelled";
        s->code = CS_CANCELLED;
    } catch (const ScanError& e) {
        s->error = e.what();
        s->code = e.code;
    } catch (const UsbError& e) {
        s->error = std::string("USB: ") + e.what();
        s->code = 0x9b;
    } catch (const std::exception& e) {
        s->error = e.what();
        s->code = -1;
    }
    return -1;
}
// Gentle on an old mechanism by default; CS8000F_RETURN_SLOWDOWN=1 is Canon's own speed.
double returnSlowdown() {
    const char* env = std::getenv("CS8000F_RETURN_SLOWDOWN");
    const double v = env ? std::atof(env) : 2.0;
    return v >= 1.0 && v <= 3.0 ? v : 2.0;
}
}  // namespace

extern "C" {

cs_scanner* cs_open(const char* canon_library, const char* prefs_dir, char* err, size_t errlen) {
    auto s = std::make_unique<cs_scanner>();
    try {
        s->data = std::make_unique<CanonData>(canon_library ? std::string(canon_library) : CanonData::find());
        s->usb = std::make_unique<CancellableTransport>();
        s->bridge = std::make_unique<Gl640>(*s->usb);
        s->asic = std::make_unique<Asic>(*s->bridge);
        s->scanner = std::make_unique<Scanner>(*s->asic, *s->data);
        if (prefs_dir) s->scanner->refPositionsFile = std::string(prefs_dir) + "/CNQ2403w.shd";
        s->scanner->returnSlowdown = returnSlowdown();
        s->scanner->initialize();
    } catch (const std::exception& e) {
        if (err && errlen) {
            std::strncpy(err, e.what(), errlen - 1);
            err[errlen - 1] = 0;
        }
        return nullptr;
    }
    return s.release();
}

void cs_close(cs_scanner* s) { delete s; }
const char* cs_error(cs_scanner* s) { return s->error.c_str(); }
int cs_error_code(cs_scanner* s) { return s->code; }
void cs_cancel(cs_scanner* s) { s->usb->cancel = true; }

int cs_lamp(cs_scanner* s, int source, int film_type) {
    return guard(s, [&] {
        return s->scanner->lamp({source != CS_FLATBED, source == CS_INFRARED, uint8_t(film_type)}) ? 1 : 0;
    });
}

int cs_set_scan(cs_scanner* s, unsigned xres, unsigned yres, unsigned x, unsigned y, unsigned width,
                unsigned height, unsigned bits, int exposure, unsigned master, unsigned red,
                unsigned green, unsigned blue) {
    return guard(s, [&] {
        Scanner::ScanParams p;
        p.xres = xres;
        p.yres = yres;
        p.x = x;
        p.y = y;
        p.width = width;
        p.height = height;
        p.colourBits = bits;
        p.exposure = exposure != 0;
        p.master = uint16_t(master);
        p.red = uint16_t(red);
        p.green = uint16_t(green);
        p.blue = uint16_t(blue);
        s->scanner->setParameters(p);
        return 0;
    });
}

int cs_calibrate(cs_scanner* s, int source) {
    return guard(s, [&] {
        s->scanner->calibrate(source);
        return 0;
    });
}

int cs_start(cs_scanner* s) {
    return guard(s, [&] {
        s->scanner->startScan();
        return 0;
    });
}

unsigned cs_scan_pixels(cs_scanner* s) { return s->scanner->scanPixels(); }
unsigned cs_scan_lines(cs_scanner* s) { return s->scanner->scanLines(); }

long cs_read(cs_scanner* s, uint8_t* buf, size_t n) {
    long got = -1;
    if (guard(s, [&] {
            got = long(s->scanner->read(buf, n));
            return 0;
        }) < 0)
        return -1;
    return got;
}

int cs_end(cs_scanner* s) {
    return guard(s, [&] {
        s->scanner->endScan(false);
        return 0;
    });
}

}  // extern "C"
