// src/petride.h: when the panel may draw (never while riding) and Pip riding along. Pure, so
// CI runs it.

#include "../src/petride.h"

#include <cstdio>
#include <cstring>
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

using namespace petride;

static void Riding_() {
    CHECK(!Riding(false, 1000, 990), "stopped (RunStop) is paused, even with a fresh sample");
    CHECK(!Riding(true, 1000, 0), "no sample yet is not riding");
    CHECK(Riding(true, 1000, 900), "a sample 100 ms ago is riding");
    CHECK(Riding(true, 1000, 1000 - kTelemetryFreshMs), "the edge of fresh is riding");
    CHECK(!Riding(true, 1000, 1000 - kTelemetryFreshMs - 1), "samples stopped: paused");
    CHECK(Riding(true, 1000, 1005), "a stamp from another thread a moment later counts");

    const char* riding[] = {"mtrackm"};
    const char* esc[] = {"mtrackm", "pause"};
    const char* pits[] = {"chat", "pit", "multi_pit"};
    const char* other[] = {"mtrack"};
    CHECK(TrackOnTop(riding, 1) && TrackOnTop(other, 1), "the track page alone: riding");
    CHECK(!TrackOnTop(esc, 2), "a page over the track (the Esc menu): not riding");
    CHECK(!TrackOnTop(pits, 3) && !TrackOnTop(pits, 0), "pits, or no pages: not riding");
    CHECK(!Riding(0, true, 1000, 990), "online Esc: the page says no while telemetry still flows");
    CHECK(Riding(1, true, 1000, 990) && Riding(-1, true, 1000, 990), "track on top, or unreadable: telemetry decides");
    CHECK(!Riding(1, false, 1000, 990), "offline pause (RunStop) with the track page still on top");
    CHECK(EscMenuOver(2, 0), "Esc menu: UI one deeper, input off");
    CHECK(!EscMenuOver(1, 1) && !EscMenuOver(2, 1) && !EscMenuOver(1, 0), "one signal alone is not the Esc menu");
    CHECK(!EscMenuOver(-1, -1), "unreadable is not the Esc menu");
}

static std::vector<char> Bike(float speed, int crashed, int w0, int w1) {
    std::vector<char> b(200, 0);
    std::memcpy(b.data() + kOffSpeed, &speed, 4);
    std::memcpy(b.data() + kOffCrashed, &crashed, 4);
    std::memcpy(b.data() + kOffWheelMat, &w0, 4);
    std::memcpy(b.data() + kOffWheelMat + 4, &w1, 4);
    return b;
}

static void Read_() {
    Sample s;
    auto b = Bike(12.5f, 0, 3, 3);
    CHECK(Read(b.data(), (int)b.size(), &s) && s.speed == 12.5f && !s.air && !s.crashed, "on the ground");
    b = Bike(20.0f, 0, 0, 0);
    CHECK(Read(b.data(), (int)b.size(), &s) && s.air, "both wheels off: air");
    b = Bike(20.0f, 0, 0, 2);
    CHECK(Read(b.data(), (int)b.size(), &s) && !s.air, "one wheel down: not air");
    b = Bike(0.0f, 1, 0, 0);
    CHECK(Read(b.data(), (int)b.size(), &s) && s.crashed && !s.air, "crashed is not air");
    CHECK(!Read(b.data(), kMinSize - 1, &s), "short payload refused");
    CHECK(!Read(nullptr, 400, &s), "null refused");
}

static void Mood_() {
    Mood m;
    Sample ground{10.0f, false, false}, air{15.0f, true, false}, crash{0.0f, false, true}, still{};
    m.step(ground, true, 0.1f);
    CHECK(m.stride != 0, "running: the feet move");
    for (int i = 0; i < 5; ++i) m.step(air, true, 0.1f);
    CHECK(m.face == WOW && m.hop == 1.0f, "a short flight: wow, up with the bike");
    for (int i = 0; i < 6; ++i) m.step(air, true, 0.1f);
    CHECK(m.face == SCARED, "a long flight: scared");
    m.step(ground, true, 0.1f);
    CHECK(m.face == HAPPY, "landed: happy");
    for (int i = 0; i < 15; ++i) m.step(ground, true, 0.1f);
    CHECK(m.face != HAPPY, "the cheer ends");
    m.step(crash, true, 0.1f);
    CHECK(m.face == SCARED && m.shake != 0.0f, "crashed: scared and shaking");
    for (int i = 0; i < 210; ++i) m.step(still, true, 0.1f);
    CHECK(m.face == SLEEP || m.face == BLINK, "still for 21 s: asleep");
    Mood p;
    p.step(air, false, 0.1f);
    CHECK(p.face != WOW && p.hop == 0.0f && p.stride == 0, "paused: the bike's state is ignored");
    Mood q;
    q.step(ground, true, 5.0f);
    CHECK(q.t == 0.0f, "a long gap (back from pause) does not jump the clock");
}

static void Place_() {
    const Box b = Place(BOTTOM_RIGHT, 16.0f / 9.0f);
    CHECK(b.x0 + b.w < 1.0f && b.y0 + b.h < 1.0f && b.x0 > 0.8f && b.y0 > 0.8f, "bottom right, on screen");
    CHECK(b.w * 16.0f / 9.0f > b.h * 0.99f && b.w * 16.0f / 9.0f < b.h * 1.01f, "square pixels");
    const Box l = Place(BOTTOM_LEFT, 16.0f / 9.0f);
    CHECK(l.x0 < 0.05f, "bottom left");
    const Box t = Place(TOP_RIGHT, 16.0f / 9.0f);
    CHECK(t.y0 < 0.1f && t.x0 > 0.8f, "top right, clear of the standings on the left");
    const Box bad = Place(BOTTOM_RIGHT, 0.0f);
    CHECK(bad.w > 0.0f && bad.x0 + bad.w < 1.0f, "no viewport yet: 16:9");
}

static void Build_() {
    Mood m;
    std::vector<Quad> q;
    Build(q, OFF, 1.7f, m);
    CHECK(q.empty(), "off draws nothing");
    Build(q, BOTTOM_RIGHT, 16.0f / 9.0f, m);
    CHECK(q.size() > 20 && q.size() < 80, "a sprite's worth of quads (%zu), inside the draw budget", q.size());
    for (const Quad& x : q) {
        CHECK(x.x0 >= 0 && x.x1 <= 1 && x.y0 >= 0 && x.y1 <= 1 && x.x0 < x.x1 && x.y0 < x.y1, "on screen and the right way round");
    }
    for (Corner c = BOTTOM_RIGHT; c != OFF; c = NextCorner(c)) CHECK(CornerName(c)[0] != 'o', "named");
    CHECK(NextCorner(TOP_RIGHT) == OFF && NextCorner(OFF) == BOTTOM_RIGHT, "F8 > P walks round to off and back");
}

static void Look_() {
    Look l;
    CHECK(ParseLookLine("petcolor=5\n", l) && l.colour == 5, "colour read");
    CHECK(ParseLookLine("petcolor=99\n", l) && l.colour == 0, "a colour out of range is the stock yellow");
    CHECK(ParseLookLine("pethat=3\r\n", l) && l.hat == CROWN, "hat read");
    CHECK(ParseLookLine("petsize=2\n", l) && l.size == LARGE, "size read");
    CHECK(ParseLookLine("petsize=-1\n", l) && l.size == MEDIUM, "a bad size is medium");
    CHECK(ParseLookLine("petnameshow=1\n", l) && l.show_name, "show name read");
    CHECK(ParseLookLine("petname=  Cluck\xc3\xa9 Norris The Great Bird\r\n", l), "name read");
    CHECK(std::strcmp(l.name, "Cluck Norris The") == 0, "name: printable ASCII, 16 at most (%s)", l.name);
    CHECK(!ParseLookLine("pet=1\n", l) && !ParseLookLine("petcolorx=1\n", l), "other keys are not the look");

    // Every hat row is the sprite's width; every pixel of every hat and face has a colour.
    for (int h = 0; h < kHats; ++h)
        for (int r = 0; r < kHatRows + 7; ++r) CHECK(std::strlen(HatRows(h)[r]) == (size_t)kW, "hat %d row %d is %d wide", h, r, kW);
    for (int h = 0; h < kHats; ++h)
        for (int f = IDLE; f <= SLEEP; ++f)
            for (int r = -kHatRows; r < kH; ++r) {
                char row[kW]; ComposedRow(r, (Face)f, 0, h, row);
                for (char c : row) { uint32_t x; CHECK(c == '.' || Colour(c, FeathersOf(0), &x), "hat %d: '%c' has a colour", h, c); }
            }
    char row[kW];
    ComposedRow(0, IDLE, 0, CAP, row);
    CHECK(std::memchr(row, 'Y', kW) == nullptr, "the tuft is under the cap");
    ComposedRow(2, IDLE, 0, SUNGLASSES, row);
    CHECK(std::memchr(row, 'O', kW) == nullptr, "sunglasses take the goggles off");
    ComposedRow(5, HAPPY, 0, SUNGLASSES, row);
    CHECK(std::memchr(row, 'S', kW) != nullptr, "sunglasses stay on whatever the face");

    // Colours change the feathers only.
    uint32_t a, b;
    Colour('Y', FeathersOf(5), &a); Colour('Y', FeathersOf(0), &b);
    CHECK(a != b && b == 0xffc93c, "blue body, stock yellow by default");
    Colour('E', FeathersOf(5), &a);
    CHECK(a == 0x1b1b1b, "the eyes stay dark");

    // Sizes, the name and every corner stay on screen and inside the draw budget.
    for (int sz = 0; sz < kSizes; ++sz)
        for (int h = 0; h < kHats; ++h)
            for (Corner c = BOTTOM_RIGHT; c != OFF; c = NextCorner(c)) {
                Look k; k.size = sz; k.hat = h; k.show_name = true; SetName(k, "Pip");
                Mood m; m.hop = 1.0f;
                std::vector<Quad> q;
                Build(q, c, 16.0f / 9.0f, m, k);
                CHECK(q.size() < 100, "size %d hat %d: %zu quads", sz, h, q.size());
                for (const Quad& x : q) CHECK(x.x0 >= 0 && x.x1 <= 1 && x.y0 >= 0 && x.y1 <= 1, "size %d hat %d corner %d on screen", sz, h, (int)c);
                float nx, ny;
                CHECK(NamePos(c, 16.0f / 9.0f, k, &nx, &ny) && ny + kNameH <= 1.0f && ny > 0.0f, "name on screen");
            }
    CHECK(Place(BOTTOM_RIGHT, 1.7f, [] { Look k; k.size = LARGE; return k; }()).h > Place(BOTTOM_RIGHT, 1.7f).h, "large is bigger");
    // A long name near the right edge is pulled in so all of it stays on screen.
    {
        Look k; k.size = LARGE; k.show_name = true; SetName(k, "Cluck Norris The");
        float x, y;
        CHECK(NamePos(BOTTOM_RIGHT, 16.0f / 9.0f, k, &x, &y), "named");
        const float half = 16 * kNameCharW / (16.0f / 9.0f) * 0.5f;
        CHECK(x + half <= 1.0f && x - half >= 0.0f, "the whole name on screen (%.3f +- %.3f)", x, half);
        CHECK(NamePos(BOTTOM_LEFT, 16.0f / 9.0f, k, &x, &y) && x - half >= 0.0f, "left side too");
    }
    Look nameless; nameless.show_name = true;
    float nx, ny;
    CHECK(!NamePos(BOTTOM_RIGHT, 1.7f, nameless, &nx, &ny), "no name, nothing under Pip");
}

static void Move_() {
    const float a = 16.0f / 9.0f;
    // The cfg: pet=4 is a spot of one's own at petx / pety; old values keep their meaning.
    CHECK(CornerFromCfg(4) == CUSTOM && CornerFromCfg(2) == BOTTOM_LEFT && CornerFromCfg(9) == OFF && CornerFromCfg(-1) == OFF, "pet= values");
    Look l;
    CHECK(ParseLookLine("petx=0.25\n", l) && l.x == 0.25f, "petx read");
    CHECK(ParseLookLine("pety=1.7\r\n", l) && l.y == 1.0f, "pety kept on screen");
    CHECK(ParseLookLine("petx=abc\n", l) && l.x == 0.25f, "an unreadable petx keeps the last one");

    // A custom spot: x the middle, y the feet, and always fully on screen.
    l = Look(); l.x = 0.5f; l.y = 0.5f;
    Box b = Place(CUSTOM, a, l);
    CHECK(std::fabs(b.x0 + b.w * 0.5f - 0.5f) < 1e-4f && std::fabs(b.y0 + b.h - 0.5f) < 1e-4f, "middle of the screen");
    for (int sz = 0; sz < kSizes; ++sz)
        for (int h = 0; h < kHats; ++h)
            for (float x : {0.0f, 0.5f, 1.0f})
                for (float y : {0.0f, 0.5f, 1.0f}) {
                    Look k; k.size = sz; k.hat = h; k.x = x; k.y = y; k.show_name = true; SetName(k, "Pip");
                    Mood m; m.hop = 1.0f;
                    std::vector<Quad> q;
                    Build(q, CUSTOM, a, m, k);
                    for (const Quad& z : q) CHECK(z.x0 >= 0 && z.x1 <= 1 && z.y0 >= 0 && z.y1 <= 1, "custom %.1f,%.1f size %d hat %d on screen", x, y, sz, h);
                    float nx, ny;
                    CHECK(NamePos(CUSTOM, a, k, &nx, &ny) && ny + kNameH <= 1.0f, "its name too");
                }

    // The quick spots: P walks all of them and comes back; three of them are not corners.
    int n; const Spot* sp = Spots(&n);
    int custom = 0;
    for (int i = 0; i < n; ++i) custom += sp[i].corner == CUSTOM;
    CHECK(custom >= 3, "at least three spots away from the corners (%d)", custom);
    Corner c = BOTTOM_RIGHT; l = Look();
    for (int i = 1; i <= n; ++i) {
        NextSpot(&c, &l);
        CHECK(std::strcmp(SpotName(c, l), sp[i % n].name) == 0, "spot %d is %s (got %s)", i, sp[i % n].name, SpotName(c, l));
    }
    CHECK(c == BOTTOM_RIGHT, "and round to the start");
    Box spd; c = CUSTOM; l.x = 0.909f; l.y = 0.865f;
    spd = Place(c, a, l);
    CHECK(spd.y0 + spd.h <= 0.88f && spd.x0 < 0.909f && spd.x0 + spd.w > 0.909f, "above the speedo stands on the gear box");
    CHECK(std::strcmp(SpotName(CUSTOM, l), "above the speedo") == 0, "named");

    // Arrows: from a corner Pip becomes a spot of its own and moves; at the edge it stops there.
    c = BOTTOM_RIGHT; l = Look();
    const Box from = Place(c, a, l);
    Nudge(&c, &l, a, -0.01f, -0.02f);
    const Box to = Place(c, a, l);
    CHECK(c == CUSTOM && std::fabs((from.x0 - to.x0) - 0.01f) < 1e-4f && std::fabs((from.y0 - to.y0) - 0.02f) < 1e-4f, "nudged from the corner");
    CHECK(std::strcmp(SpotName(c, l), "custom") == 0, "a spot of its own");
    for (int i = 0; i < 200; ++i) Nudge(&c, &l, a, 0.03f, 0.0f);
    const float rightX = l.x;
    Nudge(&c, &l, a, -0.005f, 0.0f);
    CHECK(l.x < rightX, "one arrow back from the edge moves it at once");
    c = OFF; Nudge(&c, &l, a, 0.0f, -0.01f);
    CHECK(c == CUSTOM, "an arrow while off brings Pip back");
}

int main() {
    Riding_();
    Read_();
    Mood_();
    Place_();
    Build_();
    Look_();
    Move_();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("petride: all passed\n");
    return 0;
}
