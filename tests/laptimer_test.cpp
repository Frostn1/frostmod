// The model lap timer's pure part (src/laptimer.h): finding the template among uploads, which
// way up it is, the clock, and the face. Pure C++, runs anywhere.

#include "../src/laptimer.h"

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

using namespace laptimer;

// The template as a modder ships it: bands top and bottom, anything in between.
static std::vector<uint8_t> Template(int w, int h, int bpp, bool flipped) {
    Image im;
    Render(im, w, h, View{});
    im.fill(0, h / kBandDiv, w, h - h / kBandDiv, Rgba{200, 30, 30, 255});   // their own face
    if (flipped) ToUpload(im.px, w, h, BOTTOM_FIRST);
    if (bpp == 4) return im.px;
    std::vector<uint8_t> rgb;
    for (size_t i = 0; i < im.px.size(); i += 4) rgb.insert(rgb.end(), {im.px[i], im.px[i + 1], im.px[i + 2]});
    return rgb;
}

static void detect() {
    auto t = Template(512, 256, 4, false);
    CHECK(Detect(t.data(), 512, 256, 4, 512 * 4) == TOP_FIRST, "the template, image top first");
    auto f = Template(512, 256, 4, true);
    CHECK(Detect(f.data(), 512, 256, 4, 512 * 4) == BOTTOM_FIRST, "the template stored bottom-up");
    auto r = Template(256, 128, 3, false);
    CHECK(Detect(r.data(), 256, 128, 3, 256 * 3) == TOP_FIRST, "RGB");

    // The game's texture-quality setting halves it, twice: still found.
    Image im;
    Render(im, 1024, 512, View{});
    std::vector<uint8_t> a = im.px, b;
    int w = 1024, h = 512, ow, oh;
    for (int i = 0; i < 2; ++i) { Half(a, w, h, b, ow, oh); a = b; w = ow; h = oh; }
    CHECK(Detect(a.data(), w, h, 4, size_t(w) * 4) == TOP_FIRST, "downscaled to %dx%d", w, h);

    // Ordinary textures are not timers.
    std::vector<uint8_t> grey(512 * 256 * 4, 128), black(512 * 256 * 4, 0);
    CHECK(Detect(grey.data(), 512, 256, 4, 512 * 4) == NOT_A_TIMER, "flat grey");
    CHECK(Detect(black.data(), 512, 256, 4, 512 * 4) == NOT_A_TIMER, "black");
    // An eight-square checker (a flag texture) is not one either.
    Image flag;
    flag.init(512, 256);
    for (int c = 0; c < 8; ++c) {
        flag.fill(c * 64, 0, c * 64 + 64, 256, (c & 1) ? Rgba{240, 240, 240, 255} : Rgba{16, 16, 16, 255});
    }
    CHECK(Detect(flag.px.data(), 512, 256, 4, 512 * 4) == NOT_A_TIMER, "an 8-cell flag");
    // Too small, or see-through bands.
    CHECK(Detect(t.data(), 32, 16, 4, 32 * 4) == NOT_A_TIMER, "too small");
    auto clear = Template(512, 256, 4, false);
    for (size_t i = 3; i < clear.size(); i += 4) clear[i] = 0;
    CHECK(Detect(clear.data(), 512, 256, 4, 512 * 4) == NOT_A_TIMER, "transparent");
}

static void kinds() {
    for (int k = 0; k < K_COUNT; ++k) {
        Image im;
        Render(im, 256, 128, View{}, Kind(k));
        Kind got = K_COUNT;
        CHECK(Detect(im.px.data(), 256, 128, 4, 256 * 4, &got) == TOP_FIRST && got == k, "kind %s found as %d",
              KindName(k), int(got));
        ToUpload(im.px, 256, 128, BOTTOM_FIRST);
        got = K_COUNT;
        CHECK(Detect(im.px.data(), 256, 128, 4, 256 * 4, &got) == BOTTOM_FIRST && got == k, "kind %s flipped",
              KindName(k));
        // Halved twice by the game's texture quality: still the same kind.
        Image a;
        Render(a, 1024, 512, View{}, Kind(k));
        std::vector<uint8_t> x = a.px, y;
        int w = 1024, h = 512, ow, oh;
        for (int i = 0; i < 2; ++i) { Half(x, w, h, y, ow, oh); x = y; w = ow; h = oh; }
        got = K_COUNT;
        CHECK(Detect(x.data(), w, h, 4, size_t(w) * 4, &got) == TOP_FIRST && got == k, "kind %s downscaled",
              KindName(k));
    }
    std::string big, small2;
    View v;
    v.pos = 3, v.of = 12, v.pb = 61.5, v.racebest = 60.25, v.last = 62.0;
    Lines(v, K_POSITION, big, small2);
    CHECK(big == "P3/12", "%s", big.c_str());
    Lines(v, K_PB, big, small2);
    CHECK(big == "1:01.500", "%s", big.c_str());
    Lines(v, K_RACEBEST, big, small2);
    CHECK(big == "1:00.250", "%s", big.c_str());
    Lines(v, K_LAST, big, small2);
    CHECK(big == "1:02.000", "%s", big.c_str());
    CHECK(Position(0, 0) == "P-", "no classification yet");
}

static void race() {
    Laps l;
    l.set_pb(61.0);
    int32_t lap[4] = {1, 0, 62000, 0};
    CHECK(!l.on_lap(lap, sizeof(lap)), "slower than the saved PB is not a new one");
    CHECK(std::fabs(l.view().pb - 61.0) < 1e-9, "PB kept");
    CHECK(std::fabs(l.view().racebest - 62.0) < 1e-9, "own lap counts towards the race best");
    l.on_classification(5, 60500, 2, 8);
    CHECK(std::fabs(l.view().racebest - 60.5) < 1e-9 && l.view().pos == 2 && l.view().of == 8, "classification");
    int32_t fast[4] = {2, 0, 60000, 1};
    CHECK(l.on_lap(fast, sizeof(fast)), "a new PB");
    CHECK(std::fabs(l.view().pb - 60.0) < 1e-9 && std::fabs(l.view().racebest - 60.0) < 1e-9, "PB and race best");
    int32_t cut[4] = {3, 1, 40000, 0};
    CHECK(!l.on_lap(cut, sizeof(cut)) && std::fabs(l.view().pb - 60.0) < 1e-9, "a cut lap is never a PB");
    l.on_classification(6, 0, 1, 8);
    CHECK(l.view().racebest < 0, "a new session starts the race best over");
}

static void custom() {
    for (int ch = 1; ch <= kChannels; ++ch) {
        Image im;
        RenderCustomIdle(im, 256, 128, ch);
        Kind k = K_LAP; int got = 0;
        CHECK(Detect(im.px.data(), 256, 128, 4, 256 * 4, &k, &got) == TOP_FIRST && k == K_CUSTOM && got == ch,
              "custom %d found as kind %d channel %d", ch, int(k), got);
        ToUpload(im.px, 256, 128, BOTTOM_FIRST);
        got = 0;
        CHECK(Detect(im.px.data(), 256, 128, 4, 256 * 4, &k, &got) == BOTTOM_FIRST && k == K_CUSTOM && got == ch,
              "custom %d flipped", ch);
        Image a;
        RenderCustomIdle(a, 1024, 512, ch);
        std::vector<uint8_t> x = a.px, y;
        int w = 1024, h = 512, ow, oh;
        for (int i = 0; i < 2; ++i) { Half(x, w, h, y, ow, oh); x = y; w = ow; h = oh; }
        got = 0;
        CHECK(Detect(x.data(), w, h, 4, size_t(w) * 4, &k, &got) == TOP_FIRST && got == ch, "custom %d downscaled", ch);
    }
    // The built-in kinds never read as custom, and the other way round.
    for (int kk = 0; kk < K_COUNT; ++kk) {
        Image im;
        Render(im, 256, 128, View{}, Kind(kk));
        Kind k = K_CUSTOM; int got = -1;
        Detect(im.px.data(), 256, 128, 4, 256 * 4, &k, &got);
        CHECK(k == Kind(kk) && got == -1, "kind %d stays itself", kk);
    }
    // A frame is stretched over the face, opaque.
    std::vector<uint8_t> f(4 * 2 * 4, 0);
    for (int i = 0; i < 8; ++i) f[i * 4] = uint8_t(i * 30), f[i * 4 + 3] = 0;
    Image out;
    Scale(f.data(), 4, 2, out, 8, 4);
    CHECK(out.px[0] == 0 && out.px[3] == 255, "top-left texel, opaque");
    CHECK(out.px[(size_t(3) * 8 + 7) * 4] == 7 * 30, "bottom-right texel from the source's last one");
}

static void format() {
    CHECK(Format(0) == "0:00.000", "%s", Format(0).c_str());
    CHECK(Format(83.456) == "1:23.456", "%s", Format(83.456).c_str());
    CHECK(Format(605.0) == "10:05.000", "%s", Format(605.0).c_str());
    CHECK(Format(-1) == "-:--.---", "%s", Format(-1).c_str());
}

static void clock() {
    Laps none;
    CHECK(none.view().live < 0, "nothing before the first sample");
    Laps l;
    l.on_sample(10.0f, 0.5f);
    l.on_sample(11.0f, 0.9f);
    CHECK(std::fabs(l.view().live - 1.0) < 1e-3, "the out-lap counts from the first sample, got %f", l.view().live);
    l.on_sample(12.0f, 0.1f);   // crossed at 0.0: 10/20 of the way from 11 to 12
    CHECK(std::fabs(l.view().live - 0.5) < 1e-3, "0.5 s into the lap, got %f", l.view().live);
    l.on_sample(20.0f, 0.4f);
    CHECK(std::fabs(l.view(0.01).live - 8.51) < 1e-3, "8.51 with the time since the sample");

    int32_t lap[4] = {1, 0, 62345, 1};
    l.on_lap(lap, sizeof(lap));
    CHECK(std::fabs(l.view().last - 62.345) < 1e-9 && std::fabs(l.view().best - 62.345) < 1e-9, "last and best");
    int32_t slow[4] = {2, 0, 70000, 0};
    l.on_lap(slow, sizeof(slow));
    CHECK(std::fabs(l.view().last - 70.0) < 1e-9 && std::fabs(l.view().best - 62.345) < 1e-9, "best stays");
    int32_t cut[4] = {3, 1, 50000, 0};
    l.on_lap(cut, sizeof(cut));
    CHECK(std::fabs(l.view().best - 62.345) < 1e-9, "an invalid lap is never the best");

    // Riding back over the line drops the lap.
    l.on_sample(21.0f, 0.05f);
    l.on_sample(22.0f, 0.95f);
    CHECK(l.view().live < 0, "backwards over the line");
    l.restart();
    l.on_sample(30.0f, 0.95f);
    l.on_sample(31.0f, 0.97f);
    CHECK(std::fabs(l.view().live - 1.0) < 1e-3, "a new run counts its out-lap again");
    CHECK(std::fabs(l.view().best - 62.345) < 1e-9, "best survives a new run");
}

static void face() {
    Image im;
    Render(im, 512, 256, View{83.456, 62.345, 61.0});
    CHECK(Detect(im.px.data(), 512, 256, 4, 512 * 4) == TOP_FIRST, "the drawn face still reads as a timer");
    // Something lit in the big row and in the small row.
    auto lit = [&](int y0, int y1) {
        int n = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < 512; ++x) n += im.px[(size_t(y) * 512 + x) * 4] > 100;
        return n;
    };
    CHECK(lit(16, 150) > 2000, "big digits drawn");
    CHECK(lit(150, 240) > 300, "small row drawn");
    std::vector<uint8_t> up = im.px;
    ToUpload(up, 512, 256, BOTTOM_FIRST);
    CHECK(Detect(up.data(), 512, 256, 4, 512 * 4) == BOTTOM_FIRST, "flipped for a bottom-up texture");
}

int main() {
    detect();
    kinds();
    race();
    custom();
    format();
    clock();
    face();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("laptimer: all passed\n");
    return 0;
}
