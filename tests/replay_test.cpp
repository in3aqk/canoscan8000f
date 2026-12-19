// Runs a phase of the native driver against a session recorded from Canon's driver.
// Usage: replay_test <trace dir> <phase>     phase: init
#include <cstdio>
#include <string>

#include "replay.h"
#include "scanner.h"

using namespace cs8000f;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: replay_test <trace dir> init\n");
        return 2;
    }
    std::string dir = argv[1], phase = argv[2];
    CanonData data(CanonData::find());
    try {
        if (phase == "init") {
            ReplayTransport t(dir, 3);
            Gl640 bridge(t);
            Asic asic(bridge);
            Scanner s(asic, data);
            s.initialize();
            std::printf("init: %zu transfers identical to Canon's, %zu left over\n", t.matched(),
                        t.remaining());
            return t.remaining() ? 1 : 0;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    std::fprintf(stderr, "unknown phase %s\n", phase.c_str());
    return 2;
}
