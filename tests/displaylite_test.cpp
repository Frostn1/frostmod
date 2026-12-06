// display_lite.dlo's pure part (src/displaylite.h): the creator's ini, the times, the screens.

#include "../src/displaylite.h"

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

using namespace displaylite;

static bool Is(const Image& im, int x, int y, Rgba c) {
    const uint8_t* p = &im.px[(size_t(y) * im.w + x) * 4];
    return p[0] == c.r && p[1] == c.g && p[2] == c.b;
}

static int Count(const Image& im, Rgba c, int y0 = 0, int y1 = -1) {
    int n = 0;
    for (int y = y0; y < (y1 < 0 ? im.h : y1); ++y)
        for (int x = 0; x < im.w; ++x) n += Is(im, x, y, c);
    return n;
}

static double Mean(const Image& im, int y0, int y1) {
    double sum = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = 0; x < im.w; ++x)
            for (int i = 0; i < 3; ++i) sum += im.px[(size_t(y) * im.w + x) * 4 + i];
    return sum / (3.0 * im.w * (y1 - y0));
}

int main() {
    // The ini: sections per channel, case and comments ignored, colours as hex.
    {
        std::string bad;
        const Config c = Parse("; my bike\n[Channel3]\nPreset = Dash ; the bar pad\ncanvas=300x100\nunits=mph\n"
                               "text=#112233\n[channel5]\npreset=single\nwidget=gear\n",
                               &bad);
        CHECK(c.spec[3].preset == P_DASH && c.spec[3].width() == 300 && c.spec[3].height() == 100 && c.spec[3].mph,
              "channel 3 read");
        CHECK(c.spec[3].text.r == 0x11 && c.spec[3].text.g == 0x22 && c.spec[3].text.b == 0x33, "colour read");
        CHECK(c.spec[5].preset == P_SINGLE && c.spec[5].widget == W_GEAR, "channel 5 read");
        CHECK(c.spec[6].preset == P_WATCH && c.spec[6].width() == 232 && c.spec[6].height() == 256,
              "a channel with no section is the watch");
        CHECK(bad.empty(), "nothing flagged: %s", bad.c_str());
    }
    {
        std::string bad;
        const Config c = Parse("preset=dash\n[channel9]\n[channel2]\npreset=dahs\nwidget=rpm\ncanvas=5x5\n", &bad);
        CHECK(c.spec[2].preset == P_WATCH && c.spec[2].widget == W_RPM && c.spec[2].cw == 0,
              "a bad value keeps the default, the good line still counts");
        CHECK(bad == "preset=dash\n[channel9]\npreset=dahs\ncanvas=5x5\n", "every bad line named: %s", bad.c_str());
    }

    // Liveries: rims and number read from the ini, at their template sizes.
    {
        std::string bad;
        const Config c = Parse("[channel6]\npreset=rims\n[channel8]\npreset=number\n", &bad);
        CHECK(c.spec[6].preset == P_RIMS && c.spec[6].width() == 256 && c.spec[6].height() == 128, "rims read");
        CHECK(c.spec[8].preset == P_NUMBER && c.spec[8].width() == 512 && c.spec[8].height() == 256 && c.spec[8].animated(),
              "number read");
        CHECK(bad.empty(), "nothing flagged: %s", bad.c_str());
    }
    {
        Spec s;
        s.preset = P_RIMS;
        Values v;
        v.t = 2.0, v.speed = 0;
        Image still, fast;
        Draw(still, s, v);
        v.speed = 25;
        Draw(fast, s, v);
        const int row = 32;   // the front ring's centre line
        auto litRow = [&](const Image& im) {
            int n = 0;
            for (int x = 0; x < im.w; ++x) n += !Is(im, x, row, s.bg);
            return n;
        };
        CHECK(litRow(still) < still.w / 2, "standing still the ring is broken into arcs: %d of %d", litRow(still), still.w);
        CHECK(litRow(fast) == fast.w, "at speed the ring closes: %d of %d", litRow(fast), fast.w);
        const uint8_t* p = &fast.px[(size_t(row) * fast.w + 3) * 4];
        CHECK(p[0] > p[1], "at speed the ring is accent2 (amber), not accent1 (green): %d %d", p[0], p[1]);
        v.t = 2.3, v.speed = 0;
        Draw(fast, s, v);
        CHECK(fast.px != still.px, "the arcs chase round with time");
    }
    {
        Spec s;
        s.preset = P_NUMBER;
        Values v;
        v.number = "41", v.redline = 12000, v.t = 5.0;
        Image low, high;
        v.rpm = 1000;
        Draw(low, s, v);
        v.rpm = 12000;
        Draw(high, s, v);
        const int cw = low.w / 3;
        for (int cell = 0; cell < 3; ++cell) {
            int lit = 0;
            for (int y = 0; y < low.h; ++y)
                for (int x = cell * cw; x < (cell + 1) * cw; ++x) lit += !Is(low, x, y, s.bg);
            CHECK(lit > cw * low.h / 20, "the number on plate %d: %d px", cell, lit);
        }
        const Rgba empty{56, 56, 56, 255};
        CHECK(Count(low, empty, 0, low.h / 2) > 200 && Count(high, empty, 0, low.h / 2) == 0,
              "low revs leave the top of the digits empty, the redline fills them: %d vs %d",
              Count(low, empty, 0, low.h / 2), Count(high, empty, 0, low.h / 2));
        const Rgba white{255, 255, 255, 255};
        CHECK(Count(high, white) == 0, "no flash without a gear change");
        v.shiftAt = 4.98;
        Draw(high, s, v);
        int bright = 0;
        for (size_t i = 0; i < high.px.size(); i += 4) bright += high.px[i] > 200 && high.px[i + 1] > 200 && high.px[i + 2] > 200;
        CHECK(bright > 1000, "a gear change flashes the digits white: %d px", bright);
    }

    // Tenths are cut, like the game's HUD: 68.49 is 1:08.4, never 1:08.5.
    CHECK(Tenths(68.49) == "1:08.4", "%s", Tenths(68.49).c_str());
    CHECK(Tenths(197.755) == "3:17.7", "%s", Tenths(197.755).c_str());
    CHECK(Tenths(-1) == "-:--.-", "none");

    // The average of valid laps only, and it starts over with the event.
    {
        Average a;
        CHECK(a.value() < 0, "no lap yet");
        a.add(60), a.add(62), a.add(-1);
        CHECK(a.value() == 61, "%f", a.value());
        a.reset();
        CHECK(a.value() < 0, "reset");
    }

    // The watch: running lap in the text colour on top, PB in accent1 and AVG in accent2 below.
    {
        Spec s;
        Values v;
        v.live = 75.3, v.pb = 197.7, v.avg = 198.0;
        Image im;
        Draw(im, s, v);
        CHECK(im.w == 232 && im.h == 256, "watch canvas %dx%d", im.w, im.h);
        const int third = im.h / 3;
        CHECK(Count(im, s.text, 0, third) > 500, "lap row drawn");
        CHECK(Count(im, s.accent1, third, 2 * third) > 500 && Count(im, s.accent1, 2 * third + 10) == 0, "PB row in accent1");
        CHECK(Count(im, s.accent2, 2 * third + 10) > 500 && Count(im, s.accent2, 0, third) == 0, "AVG row in accent2");
    }

    // The rev bar fills to rpm / redline, and turns accent2 past the shift point.
    {
        Spec s;
        s.preset = P_SINGLE, s.widget = W_RPM, s.cw = 200, s.ch = 100;
        Values v;
        v.redline = 14000, v.shift = 12000, v.rpm = 7000;
        Image im;
        Draw(im, s, v);
        const int y = 64 * 74 / 100 + 5, pad = 200 / 32 + 1, w = 200 - 2 * pad;
        CHECK(Is(im, pad + w / 2 - 2, y, s.text) && !Is(im, pad + w / 2 + 2, y, s.text), "half full at half the redline");
        v.rpm = 13000;
        Draw(im, s, v);
        CHECK(Is(im, pad + 1, y, s.accent2), "past the shift point the bar is accent2");
    }

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("displaylite: all passed\n");
    return g_failures ? 1 : 0;
}
