// animate.dlo's pure part (src/animate.h): the creator's ini, the times, the screens.

#include "../src/animate.h"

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
        bad.clear();
        const Config p = Parse("[plugin]\npaints = off\n", &bad);
        CHECK(!p.paints && p.update && bad.empty(), "paints = off read (the menu's switch): %s", bad.c_str());
    }
    // Animate's releases are tagged animate-vX.Y.Z, apart from FrostMod's vX.Y.Z.
    {
        CHECK(NewerRelease("animate-v1.0.1", "1.0.0") && NewerRelease("animate-v1.10.0", "1.9.3"), "a newer animate tag is taken");
        CHECK(!NewerRelease("animate-v1.0.0", "1.0.0") && !NewerRelease("animate-v0.9.9", "1.0.0"), "the same or older is not");
        CHECK(!NewerRelease("v0.67.0", "1.0.0") && !NewerRelease("v2.0.0", "1.0.0"), "a FrostMod tag is never an Animate release");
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

    // Leader light: the preset, its keys, and the band lit and unlit.
    {
        std::string bad;
        Config c = Parse("[channel5]\npreset = leader\nglow = on\n[channel4]\npreset = leader\npattern = pulse\nwhen = always\naccent1 = FF0000\n", &bad);
        CHECK(bad.empty(), "leader keys read: %s", bad.c_str());
        CHECK(c.spec[5].preset == P_LEADER && c.spec[5].width() == 256 && c.spec[5].height() == 64 && c.spec[5].animated(),
              "leader: a 256 x 64 band, redrawn as it animates");
        CHECK(!c.spec[5].always && !c.spec[5].patternSet && c.spec[4].always && c.spec[4].pattern == L_PULSE, "when and pattern read");
        Parse("[channel1]\npreset = leader\nwhen = sometimes\npattern = strobe\n", &bad);
        CHECK(bad == "when = sometimes\npattern = strobe\n", "a bad when / pattern named: %s", bad.c_str());

        Values v;
        Image on, off;
        v.lit = true;
        Draw(on, c.spec[5], v);
        v.lit = false;
        Draw(off, c.spec[5], v);
        const uint8_t* mid = &on.px[(size_t(32) * 256 + 4) * 4];
        CHECK(mid[1] > 200 && mid[0] < 140 && mid[2] < 160, "lit: green, as SMX's (%d %d %d)", mid[0], mid[1], mid[2]);
        CHECK(Mean(on, 0, 64) > 3 * Mean(off, 0, 64), "unlit is dark lens (%.0f vs %.0f)", Mean(on, 0, 64), Mean(off, 0, 64));
        const uint8_t* dark = &off.px[(size_t(32) * 256 + 4) * 4];
        CHECK(dark[1] > dark[0] && dark[1] < 60, "unlit keeps a trace of its colour (%d %d %d)", dark[0], dark[1], dark[2]);

        Spec pulse = c.spec[4];
        v.lit = true, v.t = 0.0;   // pulse: sin at t = 0 is mid-way; at a quarter beat it peaks
        Image a, b;
        v.t = 0.25 / 1.2;
        Draw(a, pulse, v);
        v.t = 0.75 / 1.2;
        Draw(b, pulse, v);
        CHECK(Mean(a, 0, 64) > Mean(b, 0, 64) * 1.4, "pulse: bright at the peak, dim in the trough (%.0f vs %.0f)", Mean(a, 0, 64), Mean(b, 0, 64));

        Spec chase = c.spec[5];
        chase.pattern = L_CHASE, chase.patternSet = true;
        v.t = 0.1;
        Draw(a, chase, v);
        auto col = [](const Image& im, int x) { return int(im.px[(size_t(32) * im.w + x) * 4 + 1]); };
        CHECK(col(a, 64) > col(a, 154), "chase: the run is lit, the rest low (%d vs %d)", col(a, 64), col(a, 154));
    }
    // The race: our place and gap, and who leads.
    {
        Race r;
        r.session = 6, r.order = {12, 41, 7}, r.gapMs = {0, 1400, 3000}, r.gapLaps = {0, 0, 1}, r.me = 41;
        Values v;
        Standing(r, v);
        CHECK(v.pos == 2 && v.of == 3 && !v.leader && std::fabs(v.gap - 1.4) < 1e-9 && Gap(v) == "+1.4", "P2, 1.4 s down: %s", Gap(v).c_str());
        CHECK(Value(W_POS, v, false) == "P2/3", "pos widget: %s", Value(W_POS, v, false).c_str());
        r.order = {41, 12, 7}, r.gapMs = {0, 900, 3000};
        Standing(r, v);
        CHECK(v.leader && v.pos == 1 && Gap(v) == "-0.9" && r.leader() == 41, "leading, P2 0.9 s back: %s", Gap(v).c_str());
        r.me = 7;
        Standing(r, v);
        CHECK(Gap(v) == "+1L", "a lap down: %s", Gap(v).c_str());
        r.session = 1, r.me = 41;
        Standing(r, v);
        CHECK(!v.leader && r.leader() < 0, "practice: no leader light, whatever the order");
    }
    // Which drawn light is whose. We are #41 at the origin, #12 25 m ahead, #7 60 m back.
    {
        Race r;
        r.session = 6, r.me = 41, r.order = {12, 41, 7};
        r.where = {{41, {0, 0, 0}}, {12, {0, 1, 25}}, {7, {3, 0, -60}}};
        // chase cam 4 m behind our bike; the camera looks down -z, so #12 is 29 m out, a bit off-centre
        std::vector<V3> eye = {{0.2f, -1.0f, -4.0f}, {1.5f, 0.0f, -28.9f}};
        std::vector<int> who = MatchLights(eye, r);
        CHECK(who[0] == 41 && who[1] == 12, "own light nearest the camera, the other by its distance (%d %d)", who[0], who[1]);
        eye = {{1.5f, 0.0f, -28.9f}, {0.2f, -1.0f, -4.0f}, {0.25f, -1.0f, -4.05f}};   // any order; our light twice (two passes)
        who = MatchLights(eye, r);
        CHECK(who[0] == 12 && who[1] == 41 && who[2] == 41, "order doesn't matter (%d %d %d)", who[0], who[1], who[2]);
        eye = {{0, 0, -40}};
        who = MatchLights(eye, r);
        CHECK(who[0] == -1, "our own light not in view (a TV camera): nobody is guessed");
        r.where.push_back({9, {-24, 0, 7}});   // #9 25 m from us too: #12 and #9 can't be told apart by distance
        eye = {{0.2f, -1.0f, -4.0f}, {1.5f, 0.0f, -28.9f}};
        who = MatchLights(eye, r);
        CHECK(who[1] == -1, "two riders the same distance away: neither is guessed (%d)", who[1]);
    }
    // Spectating a bot race (we are in the pits, not drawn): the camera follows #3 from behind.
    {
        Race r;
        r.session = 6, r.me = 41, r.order = {5, 3, 8};
        r.where = {{41, {500, 0, 500}, 0.0f}, {3, {0, 0, 0}, 0.40f}, {5, {0, 0, 18}, 0.42f}, {8, {0, 0, -30}, 0.37f}};
        // follow cam 4 m behind #3, looking down -z along the track: #5 is 18 m on, #8 30 m back
        std::vector<V3> eye = {{0, -1, -4}, {0.5f, -1, -22}, {-0.5f, -1, 26}};
        std::vector<int> who = MatchLights(eye, r);
        CHECK(who[0] == 3 && who[1] == 5 && who[2] == 8, "followed rider is the anchor, the others by distance (%d %d %d)", who[0], who[1], who[2]);
        eye = {{0, -1, -4}, {0.5f, -1, -22}};   // only #3 and #5 in view: 18 m apart either way round
        who = MatchLights(eye, r);
        CHECK(who[0] == 3 && who[1] == 5, "a pair is told apart by who is ahead on the track (%d %d)", who[0], who[1]);
        r.where[2].tp = 0.38f;                    // were #5 behind #3, the light ahead of the camera can't be #5
        who = MatchLights(eye, r);
        CHECK(who[1] != 5, "ahead in view but behind on track: not that rider (%d)", who[1]);
    }

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("animate: all passed\n");
    return g_failures ? 1 : 0;
}
