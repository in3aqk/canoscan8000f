// Runs the native driver against a session recorded from Canon's driver, call by call.
// Usage: replay_test <trace dir> [Canon prefs dir]
// Every USB transfer, clock reading and pause of the native driver must be identical to
// Canon's, and so must the image data it returns.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "replay.h"
#include "scanner.h"

using namespace cs8000f;

static Scanner::ScanParams parseSpec(const std::string& spec) {
    // "dpi,ydpi,bits,x,y,w,h[,r:g:b]" as given to re/emu/capture.py
    std::vector<std::string> f;
    std::stringstream ss(spec);
    for (std::string item; std::getline(ss, item, ',');) f.push_back(item);
    Scanner::ScanParams p;
    p.xres = std::stoul(f[0]);
    p.yres = std::stoul(f[1]);
    p.colourBits = std::stoul(f[2]);
    p.x = std::stoul(f[3]);
    p.y = std::stoul(f[4]);
    p.width = std::stoul(f[5]);
    p.height = std::stoul(f[6]);
    if (f.size() > 7) {
        double g[3], mx = 0;
        std::stringstream gs(f[7]);
        std::string v;
        for (int i = 0; i < 3 && std::getline(gs, v, ':'); ++i) {
            g[i] = std::stod(v);
            if (g[i] > mx) mx = g[i];
        }
        p.exposure = true;
        p.master = uint16_t(mx * 0x1000);
        p.red = uint16_t(g[0] * 0x1000);
        p.green = uint16_t(g[1] * 0x1000);
        p.blue = uint16_t(g[2] * 0x1000);
    }
    return p;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: replay_test <trace dir> [Canon prefs dir]\n");
        return 2;
    }
    std::string dir = argv[1];
    CanonData data(CanonData::find());
    ReplayTransport t(dir);
    Gl640 bridge(t);
    Asic asic(bridge);
    Scanner s(asic, data);
    if (argc > 2) s.refPositionsFile = std::string(argv[2]) + "/CNQ2403w.shd";
    std::ifstream canonOut(dir + "/out.bin", std::ios::binary);
    int lampCalls = 0, scans = 0;
    size_t imageBytes = 0, badBytes = 0;
    try {
        for (int api; (api = t.peekNextApi()) >= 0;) {
            t.beginCall(api);
            long r;
            switch (api) {
            case 3:
                s.initialize();
                r = t.endCall();
                std::printf("init: ok\n");
                break;
            case 7: {
                bool ready = s.lamp({t.lampFilm(), t.lampIr(), 4});
                r = t.endCall();
                ++lampCalls;
                if (ready != (r == 1)) {
                    std::fprintf(stderr, "lamp call %d: native %d, Canon %ld\n", lampCalls, ready, r);
                    return 1;
                }
                if (ready) std::printf("lamp: ready after %d calls\n", lampCalls);
                break;
            }
            case 9:
                s.setParameters(parseSpec(t.scanSpec()));
                t.endCall();
                std::printf("scan %d: %s\n", ++scans, t.scanSpec().c_str());
                break;
            case 11:
                s.calibrate(int(t.arg(0)));
                t.endCall();
                std::printf("  calibration: ok\n");
                break;
            case 12:
                s.startScan();
                t.endCall();
                std::printf("  start: ok\n");
                break;
            case 13: {
                size_t n = size_t(t.arg(2));
                std::vector<uint8_t> mine(n), canon(n);
                size_t got = s.read(mine.data(), n);
                t.endCall();
                canonOut.read(reinterpret_cast<char*>(canon.data()), std::streamsize(n));
                for (size_t i = 0; i < n; ++i) badBytes += (i >= got || mine[i] != canon[i]);
                imageBytes += n;
                break;
            }
            case 14:
                t.endCall();
                std::printf("  read: ok, image %zu bytes, %zu differ from Canon's\n", imageBytes, badBytes);
                if (badBytes) return 1;
                imageBytes = badBytes = 0;
                break;
            default:  // calls without USB traffic (open, close, ability, AG data)
                t.endCall();
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    std::printf("whole session identical to Canon's (%zu transfers)\n", t.matched());
    return 0;
}
