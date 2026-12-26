// gi.dlo's mode and settings file (src/standalone.h): standalone on its own, standing down beside
// MXB App's frostmod.dlo, and the app's files untouched for every name the app installs.

#include "../src/standalone.h"

#include <cstdio>
#include <set>
#include <string>

using namespace frostmod::standalone;

static int g_failures = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n");                                                  \
        }                                                                       \
    } while (0)

static Mode In(const char* name, std::set<std::string> folder) {
    return Decide(name, [&](const char* f) { return folder.count(f) > 0; });
}

int main() {
    // On its own.
    CHECK(In("gi.dlo", {"gi.dlo", "gi.ini"}) == Mode::Standalone, "gi.dlo alone is not standalone");
    CHECK(In("GI.DLO", {}) == Mode::Standalone, "the game may hand the name back in any case");

    // Beside the app's copy: the app's copy runs, whatever else is there.
    CHECK(In("gi.dlo", {"frostmod.dlo", "frostmod.dir"}) == Mode::StandDown,
          "gi.dlo beside MXB App's frostmod.dlo must stand down");
    CHECK(In("gi.dlo", {"frostmod.dlo"}) == Mode::StandDown,
          "a hand-installed frostmod.dlo beside gi.dlo would install the same hooks twice");

    // A pointer without the app's copy: gi.dlo works in the app's folder like frostmod.dlo does.
    CHECK(In("gi.dlo", {"frostmod.dir"}) == Mode::App, "frostmod.dir beside gi.dlo is the app's folder");

    // Every name MXB App installs keeps its behaviour, gi.ini or not.
    for (const char* app : {"frostmod.dlo", "frostmod.dll", "frostmod_session.dlo"}) {
        CHECK(In(app, {"gi.dlo", "gi.ini"}) == Mode::App, "%s changed mode next to gi.dlo", app);
        CHECK(In(app, {}) == Mode::App, "%s changed mode", app);
    }

    // Settings: each mode writes its own file and reads the other's until then.
    {
        const auto s = Settings(true, "C:\\MXB\\plugins\\", "C:\\MXB\\plugins\\gi\\");
        CHECK(s.write == "C:\\MXB\\plugins\\gi.ini", "standalone writes %s", s.write.c_str());
        CHECK(s.fallback == "C:\\MXB\\plugins\\frostmod_radar.cfg",
              "a hand-installed frostmod.dlo's settings are not carried over: %s", s.fallback.c_str());
    }
    {
        const auto s = Settings(false, "C:\\MXB\\plugins\\", "C:\\Users\\r\\MXB App\\frostmod\\");
        CHECK(s.write == "C:\\Users\\r\\MXB App\\frostmod\\frostmod_radar.cfg",
              "the app's settings file moved: %s (MXB App writes frostmod_radar.cfg)", s.write.c_str());
        CHECK(s.fallback == "C:\\MXB\\plugins\\gi.ini", "gi.ini is not carried into the app: %s", s.fallback.c_str());
    }

    if (g_failures == 0) {
        std::printf("standalone: all checks passed\n");
        return 0;
    }
    std::printf("standalone: %d check(s) failed\n", g_failures);
    return 1;
}
