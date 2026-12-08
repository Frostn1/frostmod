// animate.dlo's pure part (src/animate.h): the creator's ini, the times, the screens.

#include "../src/animate.h"

#include <algorithm>
#include <cmath>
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

using namespace animate;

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
        CHECK(c.on[3] && c.on[5] && !c.on[6], "only channels with a section are drawn: another model's screens stay its own");
        CHECK(bad.empty(), "nothing flagged: %s", bad.c_str());
    }
    {
        std::string bad;
        const Config c = Parse("preset=dash\n[channel9]\n[channel2]\npreset=dahs\nwidget=rpm\ncanvas=5x5\n", &bad);
        CHECK(c.spec[2].preset == P_WATCH && c.spec[2].widget == W_RPM && c.spec[2].cw == 0,
              "a bad value keeps the default, the good line still counts");
        CHECK(bad == "preset=dash\n[channel9]\npreset=dahs\ncanvas=5x5\n", "every bad line named: %s", bad.c_str());
    }
    // The rider's [plugin] section: update = off stops the self-update, and is no screen.
    {
        std::string bad;
        CHECK(Parse("[channel6]\n", &bad).update, "updates are on by default");
        const Config c = Parse("[plugin]\nupdate = off\nupdat = on\n[channel6]\n", &bad);
        CHECK(!c.update && c.on[6] && bad == "updat = on\n", "update = off read, a typo named: %s", bad.c_str());
    }

    // Liveries: rims and number read from the ini, at their template sizes.
    {
        std::string bad;
        const Config c = Parse("[channel6]\npreset=rims\n[channel8]\npreset=number\n", &bad);
        CHECK(c.spec[6].preset == P_RIMS && c.spec[6].width() == 256 && c.spec[6].height() == 128, "rims read");
        CHECK(c.spec[8].preset == P_NUMBER && c.spec[8].width() == 512 && c.spec[8].height() == 256 && c.spec[8].animated(),
              "number read");
        const Pack pk = ParsePack("[pack]\nchannel = 6\npreset = rims\naccent2 = FF2BD6\nglow = on\n", &bad);
        CHECK(pk.spec.preset == P_RIMS && pk.spec.animated() && pk.spec.glow && pk.layers.empty() && bad.empty(),
              "a pack with no layers picks the rims preset: %s", bad.c_str());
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
        const Rgba empty{102, 102, 102, 255};   // the bg lifted 40% toward the text: readable at idle
        CHECK(Count(low, empty, 0, low.h / 2) > 200 && Count(high, empty, 0, low.h / 2) == 0,
              "low revs leave the top of the digits empty, the redline fills them: %d vs %d",
              Count(low, empty, 0, low.h / 2), Count(high, empty, 0, low.h / 2));
        const Rgba white{255, 255, 255, 255};
        CHECK(Count(high, white) == 0, "no flash without a gear change");
        int vivid = 0;   // low-key: no channel spread of a full neon (pure accent2 is 255 vs 0)
        for (size_t i = 0; i < high.px.size(); i += 4) {
            const int hi = std::max({high.px[i], high.px[i + 1], high.px[i + 2]}), lo = std::min({high.px[i], high.px[i + 1], high.px[i + 2]});
            vivid += hi - lo > 120;
        }
        CHECK(vivid == 0, "the plate's colours are muted: %d vivid px", vivid);
        long before = 0, after = 0;
        for (uint8_t c : high.px) before += c;
        v.shiftAt = 4.98;
        Draw(high, s, v);
        for (uint8_t c : high.px) after += c;
        CHECK(after > before * 21 / 20, "a gear change lifts the digits toward white: %ld vs %ld", after, before);
    }

    // Lights: the ini, then 16 x 16 cells under the 16-pixel band, one string straight after another.
    {
        std::string bad;
        const Config c = Parse("[channel7]\npreset=lights\npattern=rpm\nstrings=40, 5\nglow=on\ncanvas=256x128\n", &bad);
        const Spec& s = c.spec[7];
        CHECK(bad.empty() && s.preset == P_LIGHTS && s.pattern == L_RPM && s.strings.size() == 2 && s.strings[1] == 5 && s.glow &&
                  s.animated(),
              "lights ini: %s", bad.c_str());
        CHECK(Parse("[channel7]\nstrings=4,x\n", &bad).spec[7].strings.empty() && !bad.empty(), "a bad string count is refused");

        Spec all = s;
        all.pattern = L_ALLON;
        Image im;
        Values v;
        Draw(im, all, v);
        CHECK(im.w == 512 && im.h == 256, "lights draw on the template's own pixels, whatever the canvas");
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
        int out = 0;
        for (int g = 0; g < 45; ++g) {
            const uint8_t* p = &im.px[(size_t(16 + g / 32 * 16 + 8) * 512 + g % 32 * 16 + 8) * 4];
            out += std::max({p[0], p[1], p[2]}) < 153;
        }
        CHECK(out >= 6 && out <= 18, "twinkle: about a quarter of the bulbs out at once (%d of 45)", out);

        Spec rpm = s;
        v.chase = 0, v.redline = 10000, v.rpm = 0;
        Draw(im, rpm, v);
        const uint8_t idle = im.px[(size_t(24) * 512 + 8) * 4];
        v.rpm = 10000;
        Draw(im, rpm, v);
        CHECK(idle < 120 && Is(im, 8, 24, kBulb[0]), "rpm: dim at idle, full at the redline");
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

    // The delta: nothing until a valid lap is in, then the running lap against it at the same place.
    {
        LapDelta d;
        auto ride = [&](double secs) {   // one lap at an even pace, over the line at the end
            for (int i = 0; i < 1000; ++i) d.sample(secs * i / 1000, i / 1000.0);
            d.sample(0, 0.0005);
        };
        ride(60);
        CHECK(std::isnan(d.value()), "no delta before a lap is in");
        d.lap(60, true);
        for (int i = 0; i < 500; ++i) d.sample(29.0 * i / 500, i / 1000.0);
        CHECK(std::fabs(d.value() + 1.0) < 0.15, "a second up at half way: %f", d.value());
        d.sample(29, 0.9995), d.sample(0, 0.0005);
        d.lap(62, false);   // an invalid lap never becomes the reference
        d.sample(1, 0.02);
        CHECK(std::fabs(d.value() - (1 - 1.2)) < 0.15, "still against the 60 s lap: %f", d.value());
    }

    // The watch: green delta ahead, red behind; the laps page with the PB in accent1 after a lap.
    {
        const Rgba ahead{48, 209, 88, 255}, behind{255, 69, 58, 255};
        Spec s;
        Values v;
        v.live = 68.4, v.pb = 67.9, v.last = 69.2, v.avg = 69.6, v.gear = 3, v.speed = 16, v.rpm = 9000, v.redline = 14000;
        v.t = 100, v.delta = -0.42;
        Image im;
        Draw(im, s, v);
        CHECK(im.w == 232 && im.h == 256, "watch canvas %dx%d", im.w, im.h);
        CHECK(Count(im, ahead, 160) > 20 && Count(im, behind, 160) == 0, "ahead: the delta is green");
        CHECK(Count(im, s.accent1) == 0, "no PB on the ride page");
        v.delta = 0.31;
        Draw(im, s, v);
        CHECK(Count(im, behind, 160) > 20 && Count(im, ahead, 160) == 0, "behind: the delta is red");
        v.lapAt = 97;
        Draw(im, s, v);
        CHECK(Count(im, s.accent1, 0, 128) > 200, "3 s after a lap: the laps page, PB in accent1");
        v.lapAt = 90;
        Draw(im, s, v);
        CHECK(Count(im, s.accent1) == 0, "back on the ride page after the laps page's time");
        std::string bad;
        const Config c = Parse("[channel6]\nshape = round\n", &bad);
        CHECK(bad.empty() && c.spec[6].round && c.spec[6].width() == 256 && c.spec[6].height() == 256, "a round watch is square");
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

    // Another writer on a channel: live while its count moves, history before the first move,
    // free again kHoldMs after the last one.
    {
        Writers w;
        w.observe(6, 40, 1000);
        CHECK(!w.live(6, 1000), "a count already there when we look is an app that stopped");
        w.observe(6, 42, 1100);
        CHECK(w.live(6, 1100) && w.live(6, 1100 + Writers::kHoldMs - 1), "a moving count is a writer");
        CHECK(!w.live(5, 1100), "other channels stay free");
        CHECK(!w.live(6, 1100 + Writers::kHoldMs), "the writer stopped: the channel is free again");
        Writers z;
        z.observe(2, 0, 0);
        z.observe(2, 0, 10);
        CHECK(!z.live(2, 10), "a channel never written is free");
    }

    // A pack: [pack] keys, then layers in file order; channels as a list; bad lines named.
    {
        std::string bad;
        const Pack p = ParsePack("[pack]\nname = Big RPM\nbike = FROST_X\nchannel = 1, 6\ncanvas = 200x100\nunits = mph\n"
                                 "[frames]\nfile = gauge.png\ncols = 4\nrows = 2\ndrive = rpm\n"
                                 "[text 2]\nshow = gear\nalign = right\ncolor = FF0000\n[bar]\nshow = clock\n[wobble]\nx = 5\n",
                                 &bad);
        CHECK(p.name == "Big RPM" && p.bike == "FROST_X" && p.channel[1] && p.channel[6] && !p.channel[2] && p.spec.mph,
              "[pack] read");
        CHECK(p.fits("frost_x", 6) && !p.fits("OTHER", 6) && !p.fits("FROST_X", 2), "bike and channel match");
        CHECK(p.layers.size() == 3 && p.layers[0].kind == L_FRAMES && p.layers[0].file == "gauge.png" && p.layers[0].cols == 4 &&
                  p.layers[0].drive == D_RPM && p.layers[1].kind == L_TEXT && p.layers[1].shows && p.layers[1].show == W_GEAR &&
                  p.layers[1].align == 1,
              "layers read");
        CHECK(bad == "show = clock\n[wobble]\nx = 5\n", "a bar can't show a clock; an unknown section and its keys: %s", bad.c_str());
        std::string none;
        ParsePack("[pack]\nname = x\n[image]\n", &none);
        CHECK(none.find("[pack] has no channel") != std::string::npos && none.find("has no file") != std::string::npos,
              "a pack with nowhere to show, or an image without a file, is flagged: %s", none.c_str());
    }

    // A [frames] sheet: rpm from min to the limiter over the cells; gear as the cell; time loops.
    {
        Layer l;
        l.kind = L_FRAMES, l.cols = 5, l.rows = 2, l.drive = D_RPM;
        Values v;
        v.redline = 10000, v.rpm = 5000;
        CHECK(FrameIndex(l, v, false, 0) == 5, "half the limiter is cell 5 of 0..9: %d", FrameIndex(l, v, false, 0));
        v.rpm = 20000;
        CHECK(FrameIndex(l, v, false, 0) == 9, "past the limiter stays on the last cell");
        l.drive = D_GEAR, v.gear = 3;
        CHECK(FrameIndex(l, v, false, 0) == 3, "gear 3 is cell 3");
        l.drive = D_TIME, l.fps = 10, l.count = 4;
        CHECK(FrameIndex(l, v, false, 0.55) == 1 && FrameIndex(l, v, false, 0.45) == 0, "10 fps over count 4 cells");
    }

    // A pack's sheet cell and bar land where its boxes say; a tall bar fills bottom up.
    {
        Pack p;
        p.spec.cw = 100, p.spec.ch = 100;
        Layer f;
        f.kind = L_FRAMES, f.cols = 2, f.rows = 1, f.drive = D_GEAR, f.w = 50;
        f.pic.init(4, 2);
        f.pic.fill(0, 0, 2, 2, Rgba{255, 0, 0, 255});
        f.pic.fill(2, 0, 4, 2, Rgba{0, 0, 255, 255});
        Layer b;
        b.kind = L_BAR, b.show = W_RPM, b.x = 80, b.w = 10, b.max = 10000;
        p.layers = {f, b};
        Values v;
        v.gear = 1, v.rpm = 2500;
        Image im;
        DrawPack(im, p, v, 0);
        CHECK(Is(im, 10, 50, Rgba{0, 0, 255, 255}) && Is(im, 60, 50, p.spec.bg), "gear 1 shows the right cell, in the left half");
        CHECK(Is(im, 85, 90, b.color) && Is(im, 85, 70, b.back), "a quarter of a tall bar lit from the bottom");
    }
    // Two paints for one bike: the same stock texture, their designs apart at only 4 sample points.
    // Both are close enough to an upload of the second; it is the second.
    {
        Image a, b;
        a.w = b.w = a.h = b.h = 64;
        a.px.assign(64 * 64 * 4, 40);
        for (int k = 0; k < 4; ++k) {   // sample k sits at (k * 37 % 64, k) on a 64 x 64 texture
            uint8_t* p = &a.px[(size_t(k) * 64 + k * 37 % 64) * 4];
            p[0] = 200, p[1] = 240, p[2] = 0;
        }
        b.px = a.px;
        for (int k = 0; k < 4; ++k) std::fill_n(&b.px[(size_t(k) * 64 + k * 37 % 64) * 4], 3, uint8_t(10));
        int which = -1;
        const laptimer::Orient o = MatchPaint(b.px.data(), 64, 64, 4, 64 * 4, false, {&a, &b}, &which);
        CHECK(o == laptimer::TOP_FIRST && which == 1, "the closest paint wins, not the first close enough (got %d)", which);
    }

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("animate: all passed\n");
    return g_failures ? 1 : 0;
}
