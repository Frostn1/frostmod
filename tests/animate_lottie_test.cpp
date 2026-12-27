// The Lottie paints' player (src/animate_lottie.cpp) with ThorVG itself. LoadPaints reads every bike's paints at the
// game's start, so one paint with a Lottie that doesn't load must be skipped and never take the game down.
#include "../src/animate_lottie.h"

#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

static int g_failures = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n  (%s)\n", #cond);                                   \
        }                                                                       \
    } while (0)

int main() {
    constexpr int W = 8, H = 8;
    const std::vector<uint8_t> base(W * H * 4, 200), mask(W * H * 4, 0);
    const char* good = "{\"v\":\"5.5.2\",\"fr\":30,\"ip\":0,\"op\":30,\"w\":8,\"h\":8,\"layers\":[]}";
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    for (const char* bad : {"", "not a lottie", "{\"v\":\"5.5.2\""}) {
        std::printf("loading '%s'\n", bad);
        CHECK(!lottie::Make(bad, base.data(), mask.data(), W, H), "a file that isn't a Lottie gives no player");
    }

    // The paint after it still plays: where the mask is 0 the frame is the paint itself.
    const lottie::PlayerPtr p = lottie::Make(good, base.data(), mask.data(), W, H);
    CHECK(p, "a Lottie after a broken one loads");
    if (p) {
        lottie::Advance(*p, 0.1, 0, 0);
        const uint8_t* px = nullptr;
        for (int i = 0; i < 500 && !(px = lottie::Take(*p)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(px && px[0] == 200 && px[3] == 255, "and draws");
    }
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
