// Runs the native driver against a session recorded from Canon's driver, call by call.
// Usage: replay_test <trace dir> [prefs dir]
// Every USB transfer the native driver makes must be identical to Canon's.
#include <cstdio>
#include <string>

#include "replay.h"
#include "scanner.h"

using namespace cs8000f;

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
    int calls = 0;
    try {
        t.beginCall(3, true);
        s.initialize();
        t.endCall();
        std::printf("init: ok (%zu transfers)\n", t.matched());
        ++calls;
        for (;;) {
            int api = t.peekNextApi();
            if (api == 5 || api == 21 || api == 0) {  // no USB traffic
                t.beginCall(api, true);
                t.endCall();
                continue;
            }
            if (api != 7) break;
            t.beginCall(7);
            bool ready = s.lamp({true, false, 4});
            long r = t.endCall();
            if (ready != (r == 1)) {
                std::fprintf(stderr, "lamp call %d: native %d, Canon %ld\n", calls, ready, r);
                return 1;
            }
            ++calls;
            if (ready) {
                std::printf("lamp: ready after %d calls (%zu transfers)\n", calls - 1, t.matched());
                break;
            }
        }
        if (t.peekNextApi() == 9) {  // SetParameter: no USB traffic
            t.beginCall(9);
            t.endCall();
        }
        if (t.peekNextApi() == 11) {
            t.beginCall(11);
            s.calibrate();
            t.endCall();
            std::printf("calibration: ok (%zu transfers)\n", t.matched());
        }
        std::printf("next API: %d\n", t.peekNextApi());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "call %d: %s\n", calls, e.what());
        return 1;
    }
    return 0;
}
