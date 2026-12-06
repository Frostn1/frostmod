// display_lite.dlo's pure part (src/displaylite.h): the creator's ini, the times, the screens.

#include "../src/displaylite.h"

#include <algorithm>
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

    // Lights: the ini, then 16 x 16 cells under the 16-pixel band, one string straight after another.
    {
        std::string bad;
        const Config c = Parse("[channel7]\npreset=lights\npattern=rpm\nstrings=40, 5\n", &bad);
        const Spec& s = c.spec[7];
        CHECK(bad.empty() && s.preset == P_LIGHTS && s.pattern == L_RPM && s.strings.size() == 2 && s.strings[1] == 5,
              "lights ini: %s", bad.c_str());
        CHECK(Parse("[channel7]\nstrings=4,x\n", &bad).spec[7].strings.empty() && !bad.empty(), "a bad string count is refused");

        Spec all = s;
        all.pattern = L_ALLON;
        Image im;
        Values v;
        Draw(im, all, v);
        CHECK(im.w == 512 && im.h == 256, "lights draw on the template's own pixels");
        CHECK(Is(im, 8, 16 + 8, kBulb[0]) && Is(im, 16 + 8, 16 + 8, kBulb[1]), "bulbs 0 and 1 in their cells");
        CHECK(Is(im, 16 + 8, 16 + 16 + 8, kBulb[33 % 4]), "the 34th bulb wraps to the second row");
        CHECK(Is(im, 8 * 16 + 8, 16 + 16 + 8, kBulb[0]), "string 2's first bulb straight after string 1's last");
        CHECK(Is(im, 8, 8, Rgba{0, 0, 0, 255}) && Is(im, 13 * 16 + 8, 16 + 16 + 8, Rgba{0, 0, 0, 255}),
              "the band and the cells past the last string stay dark");

        Spec chase = s;
        chase.pattern = L_CHASE;
        v.t = 0;
        Draw(im, chase, v);
        CHECK(Is(im, 8, 24, kBulb[0]) && !Is(im, 24, 24, kBulb[1]) && Is(im, 3 * 16 + 8, 24, kBulb[3]), "chase: every third bulb");
        v.t = 1.0 / 8;
        Draw(im, chase, v);
        CHECK(!Is(im, 8, 24, kBulb[0]) && Is(im, 24, 24, kBulb[1]), "chase: one step on after an eighth of a second");
        CHECK(im.px[(size_t(24) * 512 + 8) * 4] == uint8_t(255 * kUnlit), "chase: an unlit bulb keeps a glow of its colour");

        Spec tw = s;
        tw.pattern = L_TWINKLE;
        v.t = 3;
        Draw(im, tw, v);
        int lit = 0;
        for (int g = 0; g < 45; ++g) {
            const uint8_t* p = &im.px[(size_t(16 + g / 32 * 16 + 8) * 512 + g % 32 * 16 + 8) * 4];
            lit += std::max({p[0], p[1], p[2]}) > 230;
        }
        CHECK(lit > 30 && lit < 45, "twinkle: most bulbs lit, a few dipping out (%d of 45)", lit);

        Spec rpm = s;
        v.chase = 0, v.redline = 10000, v.rpm = 0;
        Draw(im, rpm, v);
        const uint8_t idle = im.px[(size_t(24) * 512 + 8) * 4];
        v.rpm = 10000;
        Draw(im, rpm, v);
        CHECK(idle < 120 && Is(im, 8, 24, kBulb[0]), "rpm: dim at idle, full at the redline");
    }

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("displaylite: all passed\n");
    return g_failures ? 1 : 0;
}
