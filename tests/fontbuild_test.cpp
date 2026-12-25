// The overlay font (src/fontbuild.h). wglUseFontBitmaps fails when a GL error is already
// pending, and the game leaves one at the main menu; the F8 menu then had no letters for the
// whole session. Pure, so CI runs it.

#include "../src/fontbuild.h"

#include <cstdio>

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

using namespace frostmod::fontbuild;

// A GL context as the game leaves it: some errors pending. wglUseFontBitmaps fails if any
// is pending and eats it (seen in game: ok=0, GetLastError 0, glGetError 0 afterwards).
struct FakeGl {
    int pending = 0, builds = 0;
    unsigned GetError() { if (!pending) return 0; --pending; return 0x501; }
    bool UseFontBitmaps() { ++builds; if (pending) { pending = 0; return false; } return true; }
};

static bool Build(FakeGl& gl) {
    return BuildLists([&] { return gl.GetError(); }, [&] { return gl.UseFontBitmaps(); });
}

int main() {
    // The main-menu case: one error left by the game. The first build works.
    { FakeGl gl; gl.pending = 1; CHECK(Build(gl), "one pending error"); CHECK(gl.builds == 1, "built once"); }
    // Several flags pending (glGetError returns one per call).
    { FakeGl gl; gl.pending = 3; CHECK(Build(gl), "three pending errors"); }
    // Nothing pending: unchanged.
    { FakeGl gl; CHECK(Build(gl), "clean context"); }

    // A failed build is tried again later, never every frame, and never blank for good
    // after a single failure.
    State s;
    CHECK(ShouldBuild(s, 15, 0), "first frame builds");
    CHECK(Record(s, 15, false, 100) == Note::None, "first failure is quiet");
    CHECK(!ShouldBuild(s, 15, 100), "not again the same frame");
    CHECK(!ShouldBuild(s, 15, 100 + kRetryMs - 1), "not before the retry time");
    CHECK(ShouldBuild(s, 15, 100 + kRetryMs), "again a second later");
    CHECK(Record(s, 15, true, 1200) == Note::Ready, "a later success is logged");
    CHECK(!ShouldBuild(s, 15, 99999), "ready: no more builds");

    // A size change (overlay size, resolution) rebuilds at once, with its own tries.
    CHECK(ShouldBuild(s, 20, 1300), "new size builds");
    Note last = Note::None;
    uint64_t t = 1300;
    for (int i = 0; i < kTries; ++i) {
        CHECK(ShouldBuild(s, 20, t), "try %d allowed", i + 1);
        last = Record(s, 20, false, t);
        CHECK(last == (i + 1 == kTries ? Note::GaveUp : Note::None), "try %d note", i + 1);
        t += kRetryMs;
    }
    CHECK(!ShouldBuild(s, 20, t + 100000), "capped: no build per frame after the last try");
    CHECK(ShouldBuild(s, 15, t), "back to the old size builds again");

    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("fontbuild: all checks passed\n");
    return 0;
}
