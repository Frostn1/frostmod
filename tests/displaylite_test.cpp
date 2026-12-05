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

    // Liveries: glow and flames read from the ini, at the 512 x 256 display size.
    {
        std::string bad;
        const Config c = Parse("[channel7]\npreset=glow\nbands=5\n[channel8]\npreset=flames\n[channel1]\nbands=0\n", &bad);
        CHECK(c.spec[7].preset == P_GLOW && c.spec[7].bands == 5 && c.spec[7].width() == 512 && c.spec[7].height() == 256,
              "glow read");
        CHECK(c.spec[8].preset == P_FLAMES && c.spec[8].animated(), "flames read");
        CHECK(bad == "bands=0\n", "bands out of range flagged: %s", bad.c_str());
    }
    {
        Spec s;
        s.preset = P_FLAMES;
        Values v;
        v.redline = 12000, v.t = 3.0;
        Image idle, high;
        v.rpm = 1800, v.throttle = 0.1f;
        Draw(idle, s, v);
        v.rpm = 11500, v.throttle = 0.6f;
        Draw(high, s, v);
        const int lowLit = idle.w * idle.h - Count(idle, s.bg), highLit = high.w * high.h - Count(high, s.bg);
        CHECK(highLit > lowLit * 2, "flames reach further with the rpm: %d vs %d", highLit, lowLit);
        const Rgba boost{170, 220, 255, 255};
        CHECK(Count(high, boost) == 0, "no blue core part throttle");
        v.throttle = 1.0f;
        Draw(high, s, v);
        CHECK(Count(high, boost) > 0, "flat out the core turns blue");
    }
    {
        Spec s;
        s.preset = P_GLOW;
        s.bands = 2;
        Values v;
        Image a, b;
        Draw(a, s, v);
        v.t = 0.4;
        Draw(b, s, v);
        CHECK(a.px != b.px, "the glow moves with time");
        CHECK(Mean(a, 0, 2) * 3 < Mean(a, 60, 68), "each band: dim at its edges, lit along the tube: %.1f vs %.1f",
              Mean(a, 0, 2), Mean(a, 60, 68));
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
