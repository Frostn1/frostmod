#pragma once
// The overlay's GL bitmap font (EnsureFont in frostmod.cpp): when to build the glyph lists and how.
//
// wglUseFontBitmaps fails, with no GetLastError, when the context already holds a GL error: it
// reads glGetError after making the lists and takes the old error for its own. The game leaves
// one pending at the main menu (GL_INVALID_VALUE, every start on the lab seat), so the first build
// failed and the menu showed boxes with no letters for the whole session. BuildLists clears the
// pending errors first. A build that still fails is tried again a few times, a second apart,
// instead of never; a new size starts over. Pure, so CI runs it (tests/fontbuild_test.cpp).
#include <cstdint>

namespace frostmod::fontbuild {

constexpr int      kTries   = 4;      // builds per size before the text stays hidden
constexpr uint64_t kRetryMs = 1000;   // between two of them
constexpr int      kDrain   = 16;     // glGetError calls at most (each returns one flag)

// getErr() returns glGetError(), build() makes the lists and says whether it worked.
template <class GetErr, class Build>
bool BuildLists(GetErr getErr, Build build) {
    for (int i = 0; i < kDrain && getErr() != 0; ++i) {}
    return build();
}

struct State {
    int      px = 0;        // size of the last build (0 = none yet)
    int      tries = 0;     // failed builds at that size
    bool     ready = false;
    uint64_t nextMs = 0;    // the earliest time of the next try after a failure
};

inline bool ShouldBuild(const State& s, int px, uint64_t nowMs) {
    if (px != s.px) return true;
    if (s.ready || s.tries >= kTries) return false;
    return nowMs >= s.nextMs;
}

enum class Note { None, Ready, GaveUp };

// Records a build's result. Returns what to log: each success, and the last failure only.
inline Note Record(State& s, int px, bool ok, uint64_t nowMs) {
    if (px != s.px) { s.px = px; s.tries = 0; }
    s.ready = ok;
    if (ok) return Note::Ready;
    s.nextMs = nowMs + kRetryMs;
    return ++s.tries >= kTries ? Note::GaveUp : Note::None;
}

}  // namespace frostmod::fontbuild
