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

// 3 to 6 riders on a straight piece of track, seen from our onboard camera (looking ahead, back or
// aside) or a chase camera: every light the matcher names must be the right rider's. Positions as the
// game gives them (bike centres, a sample late), the bands where they really are (on the fork, ahead
// of the centre), the camera on our head.
struct Crowd {
    int lights = 0, named = 0, wrong = 0, leaderDrawn = 0, leaderLit = 0, wrongLit = 0;
};
// One frame: the bikes (centre x, z, yaw in degrees from north), ours `me`, the camera onboard on our head
// turned by `head` (radians, 0 = ahead, positive = to the right) or a chase camera 4 m behind. The game's
// world is left-handed: facing +X (yaw 90) the bike at lower Z is on the right. Each band is 0.6 m ahead
// of its bike's centre on its own heading; RaceTrackPosition lags by up to `lag` m along the heading.
struct SimBike { int num; float x, z, yaw; };
template <class Rnd> static void SimFrame(const std::vector<SimBike>& b, int me, float head, bool chase, float lag, const std::vector<int>& order, Rnd& rnd, Crowd& c, bool ownHidden = false) {
    Race r;
    r.session = 6, r.me = me, r.order = order;
    const float d2r = 3.14159265f / 180;
    for (const SimBike& k : b) {
        const float late = lag * rnd(), fx = std::sin(k.yaw * d2r), fz = std::cos(k.yaw * d2r);
        r.where.push_back({k.num, {k.x - late * fx, 0.0f, k.z - late * fz}, (500.0f + k.x) / 1000.0f, k.yaw});
    }
    const int lead = r.leader();
    const SimBike& m = b[size_t(me - 1)];
    const float mfx = std::sin(m.yaw * d2r), mfz = std::cos(m.yaw * d2r);   // our forward; our right is (mfz, -mfx)
    const V3 cam = chase ? V3{m.x - 4.0f * mfx, 1.8f, m.z - 4.0f * mfz} : V3{m.x + 0.25f * mfx, 1.15f, m.z + 0.25f * mfz};
    const float look = m.yaw * d2r + (chase ? 0.0f : head);
    const float fx = std::sin(look), fz = std::cos(look);                   // the camera looks along (fx, 0, fz)
    std::vector<V3> eye;
    std::vector<int> truth;
    for (const SimBike& k : b) {
        const V3 band{k.x + 0.6f * std::sin(k.yaw * d2r), 0.45f, k.z + 0.6f * std::cos(k.yaw * d2r)};
        const float dx = band.x - cam.x, dy = band.y - cam.y, dz = band.z - cam.z;
        const float ahead = dx * fx + dz * fz, side = dx * fz - dz * fx;    // right of the view: (fz, -fx)
        const bool own = k.num == me && !chase;                              // our band is drawn whichever way we look
        if (own && ownHidden) continue;                                      // ... unless our bike isn't drawn (seen on a gate)
        if (!own && (ahead < 0.3f || std::fabs(side) > ahead * 1.2f + 0.6f || ahead > 60.0f)) continue;   // out of the view
        if (!own && rnd() < 0.1f) continue;                                  // culled this frame
        eye.push_back({side, dy, -ahead});
        truth.push_back(k.num);
    }
    if (eye.empty()) return;
    const std::vector<int> who = MatchLights(eye, r, 7.0f, !chase);
    for (size_t k = 0; k < eye.size(); ++k) {
        ++c.lights;
        c.named += who[k] >= 0;
        c.wrong += who[k] >= 0 && who[k] != truth[k];
        const bool lit = lead >= 0 && who[k] == lead;
        if (truth[k] == lead) c.leaderDrawn++, c.leaderLit += lit;
        c.wrongLit += lit && truth[k] != lead;
    }
}
// The view tilted down by `tilt` degrees and the head turned: the leader somewhere on screen 1.5 to 40 m away,
// `others` more riders around, our own band drawn or not. Counts the leader's light left dark and any light
// given to the wrong rider. The bands sit where a race logged them: 0.37 m ahead of the camera and 0.43 under it.
// On screen: 1.1 to the side and 0.61 up or down for each metre ahead (field of view 85 in the game, 16:9).
struct Tilted { int seen = 0, dark = 0, wrong = 0, wrongLit = 0; };
static Tilted TiltRun(float tilt, int others, bool own, bool upKnown, int scenes) {
    const float d2r = 3.14159265f / 180, c = std::cos(tilt * d2r), n = std::sin(tilt * d2r);
    unsigned s = 991u + others;   // the same scenes at every tilt
    auto rnd = [&] { s = s * 1664525u + 1013904223u; return float((s >> 8) & 0xFFFFFF) / float(0x1000000); };
    Tilted t;
    for (int head = -90; head <= 90; head += 10)
        for (int k = 0; k < scenes; ++k) {
            std::vector<SimBike> b{{1, 0, 0, 0}};
            const float far = 1.5f * std::pow(40.0f / 1.5f, rnd()), at = (head - 50 + 100 * rnd()) * d2r;
            b.push_back({2, far * std::sin(at), far * std::cos(at), -10 + 20 * rnd()});   // the leader
            for (int tries = 0; int(b.size()) < 2 + others && tries < 999; ++tries) {
                const SimBike o{int(b.size()) + 1, -8 + 16 * rnd(), -20 + 60 * rnd(), -10 + 20 * rnd()};
                bool clear = true;
                for (const SimBike& q : b) clear &= std::hypot(q.x - o.x, q.z - o.z) > 1.0f;
                if (clear) b.push_back(o);
            }
            Race r;
            r.session = 6, r.me = 1, r.order = {2, 1};
            std::vector<V3> eye;
            std::vector<int> truth;
            const float hs = std::sin(head * d2r), hc = std::cos(head * d2r);
            for (const SimBike& q : b) {
                const float bs = std::sin(q.yaw * d2r), bc = std::cos(q.yaw * d2r), late = 0.3f * rnd();
                r.where.push_back({q.num, {q.x - late * bs, 0, q.z - late * bc}, -1, q.yaw});
                if (q.num > 2) r.order.push_back(q.num);
                const float x = q.x + 0.62f * bs, z = q.z + 0.62f * bc - 0.25f;   // from the camera on our head
                const float a = x * hs + z * hc, side = x * hc - z * hs;
                const V3 e{side, -0.43f * c + a * n, -(a * c + 0.43f * n)};
                const bool on = -e.z > 0.2f && std::fabs(e.x) < 1.1f * -e.z && std::fabs(e.y) < 0.61f * -e.z;
                if (q.num == 1 ? own : on) eye.push_back(e), truth.push_back(q.num);
            }
            const auto l = std::find(truth.begin(), truth.end(), 2);
            if (l == truth.end()) continue;   // the leader isn't on screen
            // the way we face, read some frames ago while the head turned up to 15 degrees
            const float was = (head - 15 + 30 * rnd()) * d2r;
            const View view{{0, c, n}, {-std::sin(was), std::cos(was) * n, -std::cos(was) * c}};
            const std::vector<int> who = MatchLights(eye, r, 7.0f, true, upKnown ? view : View{});
            ++t.seen, t.dark += who[size_t(l - truth.begin())] != 2;
            for (size_t j = 0; j < eye.size(); ++j) t.wrong += who[j] >= 0 && who[j] != truth[j], t.wrongLit += who[j] == 2 && truth[j] != 2;
        }
    return t;
}
static const float kHeads[] = {0.0f, 3.14159f, -1.5708f, 1.5708f};   // ahead, back, left, right; then anywhere
// A pack: riders strewn 50 m along a straight and 8 m across, heading +X give or take 10 degrees.
static Crowd CrowdRun(int riders, bool chase, unsigned seed, int scenes) {
    Crowd c;
    unsigned s = seed;
    auto rnd = [&] { s = s * 1664525u + 1013904223u; return float((s >> 8) & 0xFFFFFF) / float(0x1000000); };
    for (int n = 0; n < scenes; ++n) {
        std::vector<SimBike> b;
        while (int(b.size()) < riders) {
            const SimBike k{int(b.size()) + 1, b.empty() ? 0.0f : -25.0f + 50.0f * rnd(), b.empty() ? 0.0f : -4.0f + 8.0f * rnd(), 80.0f + 20.0f * rnd()};
            bool clear = true;
            for (const SimBike& o : b) clear &= std::hypot(o.x - k.x, o.z - k.z) > 1.0f;
            if (clear) b.push_back(k);
        }
        std::vector<int> order;
        for (const SimBike& k : b) order.push_back(k.num);
        std::sort(order.begin(), order.end(), [&](int p, int q) { return b[p - 1].x > b[q - 1].x; });
        SimFrame(b, 1, n % 5 < 4 ? kHeads[n % 5] : 6.2832f * rnd(), chase, 0.5f, order, rnd, c);
    }
    return c;
}
// A gate row: `riders` side by side 1.15 m apart, all facing +X, standing (RaceTrackPosition 0.1 m off at
// most). Every seat is ours in turn, looking every way; the leader is `lead` (1-based seat).
static Crowd GateRun(int riders, int lead, unsigned seed, int scenesPerSeat, bool hidden = false) {
    Crowd c;
    unsigned s = seed;
    auto rnd = [&] { s = s * 1664525u + 1013904223u; return float((s >> 8) & 0xFFFFFF) / float(0x1000000); };
    std::vector<SimBike> b;
    for (int i = 0; i < riders; ++i) b.push_back({i + 1, 16.2f, 160.7f - 1.15f * i, 90.0f});
    std::vector<int> order;
    order.push_back(lead);
    for (int i = 1; i <= riders; ++i) if (i != lead) order.push_back(i);
    for (int me = 1; me <= riders; ++me)
        for (int n = 0; n < scenesPerSeat; ++n) SimFrame(b, me, n % 5 < 4 ? kHeads[n % 5] : 6.2832f * rnd(), false, 0.1f, order, rnd, c, hidden);
    return c;
}

int main() {
    // How often a screen is drawn, in a game at 240 frames a second: never on every frame.
    for (const Preset preset : {P_WATCH, P_DASH, P_SINGLE, P_LIGHTS, P_RIMS, P_NUMBER}) {
        Spec s;
        s.preset = preset;
        const bool slow = preset == P_RIMS || preset == P_NUMBER;
        uint64_t nextAt = 0;
        int drawn = 0;
        for (int frame = 0; frame < 2400; ++frame) drawn += Due(s, 1000000 + frame * 1000 / 240, &nextAt);
        CHECK(slow ? drawn >= 290 && drawn <= 310 : drawn >= 580 && drawn <= 630, "preset %d: %d draws in 10 seconds", int(preset), drawn);
    }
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

    // preset = number for a rider whose profile has no race number: the plates stay plain.
    {
        Spec s;
        s.preset = P_NUMBER;
        Values v;
        v.rpm = 9000, v.redline = 13000;
        Image im;
        Draw(im, s, v);
        CHECK(Count(im, s.bg) == im.w * im.h, "no number, nothing drawn: %d of %d pixels are background", Count(im, s.bg), im.w * im.h);
        v.number = "7";
        Draw(im, s, v);
        CHECK(Count(im, s.bg) < im.w * im.h, "a number is");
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
        CHECK(mid[1] > 200 && mid[0] < 215 && mid[2] < 215 && mid[1] > mid[0] + 40, "lit: green, as SMX's (%d %d %d)", mid[0], mid[1], mid[2]);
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
    // Who we are. The round-1 race: our own rider (#41) missing from RaceTrackPosition, #7 on the next
    // gate 1.1 m away: #7 must never be taken for us.
    {
        WhoAmI w;
        std::vector<Race::Pos> gate = {{7, {1.1f, 0, 0}}};
        for (int i = 0; i < 200; ++i) w.sample(gate, V3{0, 0, 0});
        CHECK(w.me == -1, "parked, only another rider 1.1 m away: not us (got #%d)", w.me);
        // riding side by side with #7 0.9 m off (100 samples a second at 25 m/s: 0.25 m a pass)
        w = WhoAmI{};
        for (int i = 0; i < 400; ++i) w.sample({{7, {0.9f, 0, 0.25f * i}}}, V3{0, 0, 0.25f * i});
        CHECK(w.me == -1, "riding beside #7 0.9 m off: not us (got #%d)", w.me);
        // our entry under us while we ride 20 m, #7 1.1 m off: that is us
        w = WhoAmI{};
        for (int i = 0; i <= 80; ++i) w.sample({{41, {0.05f, 0, 0.25f * i}}, {7, {1.1f, 0, 0.25f * i}}}, V3{0, 0, 0.25f * i});
        CHECK(w.me == 41 && w.how == WhoAmI::PLACE, "our entry held under us over 20 m: #41 (got #%d)", w.me);
        // then our entry drops out of the list with #7 beside us: the last sure one stays
        for (int i = 81; i <= 400; ++i) w.sample({{7, {0.9f, 0, 0.25f * i}}}, V3{0, 0, 0.25f * i});
        CHECK(w.me == 41, "our entry gone, #7 beside us: still #41 (got #%d)", w.me);
        // parked with our entry under us: not riding, nothing is settled yet
        w = WhoAmI{};
        for (int i = 0; i < 200; ++i) w.sample({{41, {0.02f, 0, 0}}, {7, {1.1f, 0, 0}}}, V3{0, 0, 0});
        CHECK(w.me == -1, "parked: no number by place until we ride (got #%d)", w.me);
    }
    {   // by name: the game's entry list names our rider; positions can't override it
        WhoAmI w;
        w.add(7, "Rider 2"), w.add(41, "Frost");
        w.event("Frost");
        CHECK(w.me == 41 && w.how == WhoAmI::NAME, "our name in the entries: #41 (got #%d)", w.me);
        for (int i = 0; i <= 40; ++i) w.sample({{7, {0.1f, 0, float(i)}}}, V3{0, 0, float(i)});
        CHECK(w.me == 41, "#7 right on top of us for 40 m: still #41 by name (got #%d)", w.me);
        WhoAmI d;   // two entries of our name: not sure, position decides
        d.event("frost "), d.add(7, "Frost"), d.add(41, "FROST");
        CHECK(d.me == -1, "our name twice: no number by name (got #%d)", d.me);
        WhoAmI late;   // entries arrive after EventInit
        late.event("Rider 2"), late.add(41, "Frost");
        CHECK(late.me == -1, "not in the entries yet");
        late.add(7, "Rider 2");
        CHECK(late.me == 7, "our entry arrives: #7 (got #%d)", late.me);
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
    // On the gate, onboard: #7 is on the next gate 1.1 m away. Our own band is drawn 0.7 m from the camera
    // in some frames and left out (out of the view) in others; the light 1.3 m out is #7's either way.
    {
        Race r;
        r.session = 6, r.me = 41, r.order = {7, 41};
        r.where = {{7, {1.1f, 0, 0}}, {41, {0, 0, 0}}};
        std::vector<V3> eye = {{1.2f, -0.4f, -0.3f}};
        std::vector<int> who = MatchLights(eye, r);
        CHECK(who[0] == 7, "only #7's band drawn, 1.3 m out: #7's, not ours (%d)", who[0]);
        eye = {{0.0f, -0.6f, -0.35f}, {1.2f, -0.4f, -0.3f}};
        who = MatchLights(eye, r);
        CHECK(who[0] == 41 && who[1] == 7, "ours 0.7 m out and #7's 1.3 m out (%d %d)", who[0], who[1]);
        r.where.push_back({9, {-1.2f, 0, 0}});   // #9 on the other side, as far: can't tell which
        eye = {{1.2f, -0.4f, -0.3f}};
        who = MatchLights(eye, r);
        CHECK(who[0] == -1, "two riders 1.1 and 1.2 m away, one band 1.3 m out: nobody is guessed (%d)", who[0]);
    }
    // Onboard, looking back (seen in game, 2026-12-23): we (#41) stopped 4.8 m, then 9.7 m, ahead of #7.
    // Our own band is out of the view, so the only light drawn is #7's, 4.5 m / 9.3 m from our head.
    // Taken for ours, #7's light stayed dark while #7 led.
    {
        Race r;
        r.session = 6, r.me = 41, r.order = {7, 41};
        r.where = {{41, {0, 0, 0}}, {7, {-0.1f, 0, -4.8f}}};
        std::vector<V3> eye = {{0.1f, -0.9f, -4.4f}};
        std::vector<int> who = MatchLights(eye, r, 7.0f, true);
        CHECK(who[0] == 7, "onboard look-back, one light 4.5 m out: #7's, not ours (%d)", who[0]);
        who = MatchLights(eye, r);
        CHECK(who[0] == 41, "the same light from a chase camera: ours (%d)", who[0]);
        r.where[1].at = {-0.1f, 0, -9.7f};
        eye = {{0.1f, -1.0f, -9.2f}};
        who = MatchLights(eye, r, 7.0f, true);
        CHECK(who[0] == 7, "onboard look-back, one light 9.3 m out: #7's (%d)", who[0]);
        r.where.push_back({9, {9.6f, 0, 0}});   // #9 as far away on the other side: can't tell which
        who = MatchLights(eye, r, 7.0f, true);
        CHECK(who[0] == -1, "two riders 9.7 and 9.6 m away, one light 9.3 m out: nobody is guessed (%d)", who[0]);
        eye = {{0.0f, -0.6f, -0.35f}, {0.1f, -1.0f, -9.2f}};
        r.where.pop_back();
        who = MatchLights(eye, r, 7.0f, true);
        CHECK(who[0] == 41 && who[1] == 7, "onboard looking ahead: ours 0.7 m out, #7's 9.3 m out (%d %d)", who[0], who[1]);
    }
    // A bike with no leader light of its own (PR #301, 2026-12-27): our band is never drawn, so it never said
    // the camera is the onboard one, and #7's light was taken for ours 3-5 m out and for nobody's past 7 m:
    // dark from 2 m on while #7 led. The camera itself says so now (Onboard::EyeOnBike on a draw of the world).
    {
        const float d2r = 3.14159265f / 180;
        // the world's modelview for a camera at `cam` looking along `yaw` (degrees from north), column-major;
        // `flipZ`: the game's GL world with z the other way round from the telemetry's
        auto view = [&](V3 cam, float yaw, bool flipZ, float* m) {
            const float s = std::sin(yaw * d2r), c = std::cos(yaw * d2r), z = flipZ ? -1.0f : 1.0f;
            const float R[3][3] = {{c, 0, -s * z}, {0, 1, 0}, {s, 0, c * z}};   // rows: right, up, back
            const float C[3] = {cam.x, cam.y, cam.z * z};
            for (int r = 0; r < 3; ++r) {
                for (int k = 0; k < 3; ++k) m[k * 4 + r] = R[r][k];
                m[12 + r] = -(R[r][0] * C[0] + R[r][1] * C[1] + R[r][2] * C[2]);
                m[3 + r * 4] = 0;
            }
            m[15] = 1;
        };
        // the light of a bike at (x, z) facing `byaw`, 0.6 m ahead of its centre, seen from `cam` looking along `look`
        auto light = [&](V3 cam, float look, float x, float z, float byaw) {
            const V3 band{x + 0.6f * std::sin(byaw * d2r), 0.45f, z + 0.6f * std::cos(byaw * d2r)};
            const float fx = std::sin(look * d2r), fz = std::cos(look * d2r), dx = band.x - cam.x, dz = band.z - cam.z;
            return V3{dx * fz - dz * fx, band.y - cam.y, -(dx * fx + dz * fz)};
        };
        const V3 head{0.0f, 1.15f, 0.25f}, chase{0.0f, 1.8f, -4.0f};   // we (#41) stand at the origin facing +Z
        float m[16];
        for (const bool flip : {false, true}) {
            view(head, 0, flip, m);
            CHECK(Onboard::EyeOnBike(m, {0, 0, 0}), "the camera on our head is onboard (z flipped %d)", flip);
            view(head, 120, flip, m);
            CHECK(Onboard::EyeOnBike(m, {0, 0, 0}), "the head turned is still onboard (z flipped %d)", flip);
            view(chase, 0, flip, m);
            CHECK(!Onboard::EyeOnBike(m, {0, 0, 0}), "a chase camera 4 m back is not onboard (z flipped %d)", flip);
        }
        // the matcher's view out of that matrix: facing 30 degrees left of where we look, the bike is 30 to the left
        for (const bool flip : {false, true}) {
            view({100.0f, 1.15f, 50.25f}, 120, flip, m);
            const View v = ViewOf(m, {100, 0, 50}, 90, false, true);
            CHECK(std::fabs(v.up.y - 1) < 0.01f && std::fabs(v.ahead.x + 0.5f) < 0.01f && std::fabs(v.ahead.z + 0.866f) < 0.01f,
                  "the way we face, seen looking 30 degrees right of it (z flipped %d): %.2f %.2f %.2f", flip, v.ahead.x, v.ahead.y, v.ahead.z);
        }
        view(head, 0, false, m);
        m[0] = 2;   // not rigid: a scaled part, not the world
        CHECK(!Onboard::EyeOnBike(m, {0, 0, 0}), "a matrix that is not rigid says nothing");
        Onboard ob;
        CHECK(!ob.on(1000), "nothing seen: not onboard");
        view(head, 0, false, m);
        if (Onboard::EyeOnBike(m, {0, 0, 0})) ob.seen(1000);
        CHECK(ob.on(1000) && ob.on(1000 + Onboard::kHoldMs - 1) && !ob.on(1000 + Onboard::kHoldMs), "held for kHoldMs");
        // #7 leads with a light, ahead of us at d (straight ahead, and stopped ahead to the left turned across
        // the track, looked at with the head turned); our own bike carries none
        for (const float d : {3.0f, 5.0f, 7.0f, 12.0f, 20.0f, 35.0f, 50.0f}) {
            for (int pose = 0; pose < 2; ++pose) {
                const float x = pose ? -0.5f * d : 0.0f, z = pose ? 0.866f * d : d, byaw = pose ? 90.0f : 0.0f, look = pose ? -30.0f : 0.0f;
                Race r;
                r.session = 6, r.me = 41, r.order = {7, 41};
                r.where = {{41, {0, 0, 0}, -1, 0.0f}, {7, {x, 0, z}, -1, byaw}};
                const std::vector<V3> eye = {light(head, look, x, z, byaw)};
                std::vector<int> who = MatchLights(eye, r, 7.0f, ob.on(1500));
                CHECK(who[0] == 7 && who[0] == r.leader(), "no light of ours, #7 leads %.0f m away (pose %d): #7's light lit (%d)", d, pose, who[0]);
                r.order = {41, 7};   // #7 no longer leads: named, not lit
                who = MatchLights(eye, r, 7.0f, ob.on(1500));
                CHECK(who[0] == 7 && who[0] != r.leader(), "no light of ours, #7 P2 %.0f m away (pose %d): named #7, not lit (%d)", d, pose, who[0]);
                r.order = {7, 41};   // the lead back
                who = MatchLights(eye, r, 7.0f, ob.on(1500));
                CHECK(who[0] == r.leader(), "no light of ours, #7 leads again %.0f m away (pose %d): lit again (%d)", d, pose, who[0]);
                // a light of ours as well (drawn 0.7 m out): both named as before
                const std::vector<V3> both = {light(head, look, 0, 0, 0), eye[0]};
                if (pose == 0) {
                    who = MatchLights(both, r, 7.0f, ob.on(1500));
                    CHECK(who[0] == 41 && who[1] == 7, "both bikes with a light, #7 %.0f m away: ours and #7's (%d %d)", d, who[0], who[1]);
                }
            }
        }
        // two riders close together ahead, both with a light, side by side 1.2 m apart: never swapped, the
        // leader's alone lit, whichever leads
        for (const float d : {4.0f, 8.0f, 15.0f, 25.0f}) {
            Race r;
            r.session = 6, r.me = 41, r.order = {9, 7, 41};
            r.where = {{41, {0, 0, 0}, -1, 0.0f}, {7, {-0.6f, 0, d}, -1, 0.0f}, {9, {0.6f, 0, d}, -1, 0.0f}};
            const std::vector<V3> eye = {light(head, 0, -0.6f, d, 0), light(head, 0, 0.6f, d, 0)};
            std::vector<int> who = MatchLights(eye, r, 7.0f, ob.on(1500));
            CHECK((who[0] == 7 || who[0] == -1) && (who[1] == 9 || who[1] == -1), "side by side %.0f m out: not swapped (%d %d)", d, who[0], who[1]);
            CHECK(who[0] != r.leader(), "side by side %.0f m out: #7's light not lit while #9 leads (%d)", d, who[0]);
            r.order = {7, 9, 41};
            who = MatchLights(eye, r, 7.0f, ob.on(1500));
            CHECK(who[1] != r.leader(), "side by side %.0f m out: #9's light not lit while #7 leads (%d)", d, who[1]);
            std::printf("no light of ours, #7 and #9 side by side %.0f m out: named %d %d\n", d, who[0], who[1]);
        }
    }
    // The onboard view tilted down: the camera's depth is then shorter than the way along the ground (36 m for
    // 40), so the leader far ahead matched no rider and stayed dark until about 15 m. First the lights as a
    // race logged them (view pitch 0.8, #7 riding up behind #41, who leads), then every tilt and distance.
    {
        struct Seen { float x; V3 own, his; } seen[] = {
            {16.2f, {0, -0.21f, -0.53f}, {-1.04f, 19.01f, -36.06f}},   // 40.4 m
            {37.9f, {0, -0.21f, -0.53f}, {-0.99f, 9.19f, -16.69f}},    // 18.7 m
            {46.9f, {0, -0.21f, -0.53f}, {-1.00f, 4.41f, -9.04f}}};    // 9.7 m
        for (const Seen& e : seen) {
            Race r;
            r.session = 6, r.me = 7, r.order = {41, 7};
            r.where = {{7, {e.x, 4.4f, 158.4f}, -1, 90.0f}, {41, {56.6f, 4.4f, 159.4f}, -1, 90.0f}};
            const std::vector<int> who = MatchLights({e.own, e.his}, r, 7.0f, true);
            CHECK(who[0] == 7 && who[1] == 41, "the leader %.1f m ahead, the view tilted down as raced: named (%d %d)", 56.6f - e.x, who[0], who[1]);
        }
        // let go of the look back beside the leader, as raced: the lights are this frame's, the view still the one
        // looking back. Our own light was named #41, who leads, and lit.
        {
            Race r;
            r.session = 6, r.me = 7, r.order = {41, 7};
            r.where = {{7, {54.3f, 4.4f, 158.3f}, -1, 90.0f}, {41, {54.0f, 4.4f, 159.4f}, -1, 90.0f}};
            const std::vector<V3> eye = {{0, -0.21f, -0.53f}, {-1.07f, -0.38f, -0.18f}};
            const View back{{0, 0.999f, 0.035f}, {0, 0.035f, 0.999f}}, ahead{{0, 0.883f, 0.469f}, {0, 0.469f, -0.883f}};
            for (const uint64_t age : {uint64_t(6), uint64_t(16), uint64_t(40), uint64_t(130)}) {
                const std::vector<int> who = MatchLights(eye, r, 7.0f, true, ViewFor(back, false, age));
                CHECK(who[0] != 41, "the look back let go %d ms ago beside the leader: ours is not the leader's (%d %d)", int(age), who[0], who[1]);
            }
            CHECK(CloseNamedOther(eye, MatchLights(eye, r, 7.0f, true, back), 7), "with the old view the log says our light has another's name");
            const std::vector<int> who = MatchLights(eye, r, 7.0f, true, ViewFor(ahead, true, 0));
            CHECK(!CloseNamedOther(eye, who, 7), "named right: nothing to say");
            CHECK(who[0] == 7 && who[1] == 41, "beside the leader, the view read this frame: named (%d %d)", who[0], who[1]);
        }
        // the same with us in the lead, 0.54 m beside #7, by a camera that leaves our own bike out, as raced: #7's
        // light was named ours and lit for a frame
        {
            struct Sight { V3 eye; int num; };
            Race r;
            r.session = 6, r.me = 41, r.order = {41, 7};
            r.where = {{41, {90.0f, 4.4f, 159.1f}, -1, 90.0f}, {7, {90.1f, 4.4f, 158.6f}, -1, 90.0f}};
            const V3 own{0, -0.21f, -0.53f}, his{0.54f, -0.15f, -0.59f};
            const View ahead{{0, 0.883f, 0.469f}, {0, 0.469f, -0.883f}};
            for (const uint64_t age : {uint64_t(6), uint64_t(130), uint64_t(900), uint64_t(2500)}) {
                std::vector<int> who = MatchLights({his}, r, 7.0f, true, ViewFor(ahead, false, age));
                CHECK(who[0] == -1, "leading, the look back let go %d ms ago, only #7's light drawn: nobody's (%d)", int(age), who[0]);
                KeepNames({his}, std::vector<Sight>{{{0.2f, -0.3f, 0.6f}, 41}}, who);
                CHECK(who[0] == -1, "no light was there a frame ago: still nobody's (%d)", who[0]);
                who = MatchLights({own, his}, r, 7.0f, true, ViewFor(ahead, false, age));
                KeepNames({own, his}, std::vector<Sight>{{own, 41}, {his, 7}}, who);
                CHECK(who[0] == 41 && who[1] == 7, "the view lost for a frame, the lights where they were: named as before (%d %d)", who[0], who[1]);
            }
            std::vector<int> who = MatchLights({his}, r, 7.0f, true, ViewFor(ahead, true, 0));
            CHECK(who[0] == 7, "the view read this frame: #7's (%d)", who[0]);
            who = MatchLights({own}, r, 7.0f, true, ViewFor(View{}, false, 6));
            CHECK(who[0] == 41, "the way we face never known: our own light by its distance (%d)", who[0]);
        }
        // our bike loops within a second, 0.3 to 1.5 m past the leader's: our own light swings up past our eyes and
        // was taken for the leader's, as raced
        for (const float side : {-1.5f, -1.0f, -0.6f, -0.3f, 0.3f, 0.6f, 1.0f, 1.5f}) {
            const View ahead{{0, 1, 0}, {0, 0, -1}};
            OwnLight own;
            Race r;
            r.session = 6, r.me = 41, r.order = {7, 41};
            int wrong = 0;
            for (int i = 0; i < 180; ++i) {
                const float a = i * 0.5f / 57.29578f, z = -1.5f + i * 0.017f;
                r.where = {{41, {0, 0, z}, -1, 0.0f}, {7, {side, 0, 0}, -1, 0.0f}};
                const V3 ours{0, -0.45f * std::cos(a) + 0.35f * std::sin(a), -0.35f * std::cos(a) - 0.45f * std::sin(a)}, his{side, -0.45f, z - 0.35f};
                const View view = ViewFor(ahead, i % 50 < 44, 30);
                std::vector<int> who = MatchLights({ours, his}, r, 7.0f, true, view);
                own.keep({ours, his}, who, 41, view);
                wrong += who[0] != 41 || who[1] == 41;
            }
            CHECK(wrong == 0, "a fall %.1f m beside the leader: our light is ours, his isn't, all the way (%d frames wrong)", side, wrong);
        }
        // our own bike not drawn: a light named ours while the way we face isn't known loses the name once it is
        {
            OwnLight own;
            std::vector<int> who = {41};
            const V3 his{0.54f, -0.15f, -0.59f};
            own.keep({his}, who, 41, View{});
            who = {7};
            own.keep({his}, who, 41, View{{0, 1, 0}, {0, 0, -1}});
            CHECK(who[0] == 7, "the leader's light doesn't keep our name (%d)", who[0]);
        }
        // the head on its way round to the left, tilted down 28 degrees, as raced: #41 5.2 m and #7 3.1 m ahead
        {
            const View up{{0, 0.883f, 0.469f}, {0, 0, 0}};
            Race r;
            r.session = 6, r.me = 7, r.order = {41, 7};
            r.where = {{7, {50.4f, 4.4f, 158.4f}, -1, 90.0f}, {41, {55.1f, 4.4f, 159.3f}, -1, 90.0f}};
            std::vector<int> who = MatchLights({{0.30f, -0.30f, -0.38f}, {3.95f, 1.14f, -3.17f}}, r, 7.0f, true, up);
            CHECK(who[0] == 7 && who[1] == 41, "the leader 5.2 m ahead, the head turned and tilted as raced: named (%d %d)", who[0], who[1]);
            r.where = {{7, {16.2f, 4.4f, 158.4f}, -1, 90.0f}, {41, {18.7f, 4.4f, 159.5f}, -1, 90.0f}};
            who = MatchLights({{0.30f, -0.30f, -0.38f}, {1.92f, 0.76f, -2.36f}}, r, 7.0f, true, up);
            CHECK(who[0] == 7 && who[1] == 41, "a rider 3.1 m ahead, the head turned and tilted as raced: named (%d %d)", who[0], who[1]);
        }
        for (const bool own : {true, false})
            for (const float deg : {0.0f, 10.0f, 28.0f, 45.0f}) {
                Tilted was, is;
                for (int others = 0; others <= 5; ++others)
                    for (const bool up : {false, true}) {
                        const Tilted t = TiltRun(deg, others, own, up, 400);
                        Tilted& sum = up ? is : was;
                        sum.seen += t.seen, sum.dark += t.dark, sum.wrong += t.wrong, sum.wrongLit += t.wrongLit;
                        if (up) std::printf("  tilt %.0f, own band %s, %d others: %d on screen, %d dark, %d wrong, %d wrong bike lit\n", deg, own ? "seen" : "not seen", others, t.seen, t.dark, t.wrong, t.wrongLit);
                    }
                std::printf("tilt %.0f, own band %s, leader on screen %d times: dark %d -> %d, named wrong %d -> %d, wrong bike lit %d -> %d\n", deg, own ? "seen" : "not seen",
                            is.seen, was.dark, is.dark, was.wrong, is.wrong, was.wrongLit, is.wrongLit);
                CHECK(is.wrongLit == 0 && is.wrong == 0, "tilt %.0f, own band %s: %d named wrong, %d wrong bikes lit", deg, own ? "seen" : "not seen", is.wrong, is.wrongLit);
                CHECK(is.dark * 200 < is.seen, "tilt %.0f, own band %s: the leader dark %d of %d times", deg, own ? "seen" : "not seen", is.dark, is.seen);
            }
        for (const float deg : {0.0f, 10.0f, 20.0f, 28.0f, 35.0f, 45.0f})
            for (const float d : {2.0f, 5.0f, 10.0f, 20.0f, 30.0f, 50.0f})
                for (const bool back : {false, true})
                    for (const bool ownSeen : {true, false}) {   // our own band isn't always drawn
                        const float t = deg * 3.14159265f / 180, c = std::cos(t), n = std::sin(t);
                        auto tilt = [&](float side, float up, float ahead) { return V3{side, up * c + ahead * n, -(ahead * c - up * n)}; };
                        Race r;
                        r.session = 6, r.me = 7, r.order = {41, 7};
                        r.where = {{7, {0, 0, 0}, -1, 0.0f}, {41, {-1.0f, 0, back ? -d : d}, -1, 0.0f}};
                        std::vector<V3> eye;
                        if (ownSeen) eye.push_back(tilt(0, -0.45f, back ? -0.35f : 0.35f));
                        eye.push_back(back ? tilt(1.0f, -0.45f, d - 0.35f) : tilt(-1.0f, -0.45f, d + 0.35f));
                        const std::vector<int> who = MatchLights(eye, r, 7.0f, true);
                        CHECK(who.back() == 41, "the leader %.0f m %s, the view %.0f degrees down, our band %s: named (%d)", d, back ? "behind" : "ahead", deg, ownSeen ? "seen" : "not seen", who.back());
                    }
    }
    // Spectating a bot race (we are in the pits, not drawn): the camera follows #3 from behind. Off the
    // track the plugin matches with no rider of ours (RunDeinit), whatever our entry says.
    {
        Race r;
        r.session = 6, r.me = -1, r.order = {5, 3, 8};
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
    // Onboard, looking ahead with three more riders around: our band 0.78 m out is ours, even when another
    // rider fits the other lights' distances as well (seen in the crowd runs below: our band got #2's number).
    {
        Race r;
        r.session = 6, r.me = 1, r.order = {3, 4, 1, 2};
        r.where = {{1, {0, 0, 0}, 0.5f}, {2, {-11.5f, 0, -2.66f}, 0.4885f}, {3, {20.9f, 0, -1.64f}, 0.521f}, {4, {9.8f, 0, 3.18f}, 0.51f}};
        const std::vector<V3> eye = {{0, -0.7f, -0.35f}, {-1.64f, -0.7f, -21.4f}, {3.18f, -0.7f, -10.24f}};
        const std::vector<int> who = MatchLights(eye, r, 7.0f, true);
        CHECK(who[0] == 1 && who[1] != 4 && who[2] != 1 && who[2] != 2, "ours under 1 m stays ours; the leader's never another's (%d %d %d)", who[0], who[1], who[2]);
    }
    // Chase camera 4.6 m behind our band, #3 riding beside us 1 m back: #3's band is nearer the camera than ours.
    {
        Race r;
        r.session = 6, r.me = 1, r.order = {1, 3, 2};
        r.where = {{1, {0, 0, 0}, 0.5f}, {2, {-30, 0, 0.5f}, 0.47f}, {3, {-1.1f, 0, 0.97f}, 0.4989f}};
        const std::vector<V3> eye = {{0, -1.35f, -4.6f}, {0.97f, -1.35f, -3.5f}, {0.5f, -1.35f, 25.4f}};
        const std::vector<int> who = MatchLights(eye, r);
        CHECK(who[0] != 3 && who[1] != 1, "the nearest light is not taken for ours (%d %d)", who[0], who[1]);
    }
    // The glow stays a ring: round a ring 63 mm across and 16 mm tall it is about twice as wide as tall at any
    // distance (the first one was as wide as it was tall: a ball), it fades outwards and grows without a jump.
    {
        float last = GlowOfLeader(0.1f).shell[3];
        for (float d = 0.2f; d < 40.0f; d += 0.1f) {
            const LeaderGlow g = GlowOfLeader(d);
            CHECK((0.063f + 2 * g.shell[3]) > 1.9f * (0.016f + 2 * g.shell[3]), "at %.1f m the glow is a ring, not a ball (%.3f m out)", d, g.shell[3]);
            for (int r = 1; r < 4; ++r) CHECK(g.shell[r] > g.shell[r - 1] && g.gain[r] < g.gain[r - 1], "at %.1f m shell %d is wider and fainter than the one inside", d, r);
            CHECK(g.shell[3] - last < 0.001f, "at %.1f m the glow grows smoothly", d);
            last = g.shell[3];
        }
    }
    // A full gate (run 1224-091931: a, c, b 1.15 m apart, P1 #7): distance alone gave the middle seat a rider
    // 1.15 m on each side, and the edge seat's 1.3 m light fit both neighbours inside 1.5 m, so the leader
    // stayed dark. Onboard, where each light is from ours tells them apart: every seat, looking ahead, back,
    // left, right and anywhere, names no light wrong and lights the leader wherever it is drawn.
    for (const int riders : {3, 8, 20, 40}) {
        for (const int lead : {1, (riders + 1) / 2, riders}) {
            const Crowd g = GateRun(riders, lead, 77u + riders * 3 + lead, riders <= 8 ? 200 : 40);
            std::printf("gate %d riders, leader seat %d: %d lights, %d named, %d wrong, leader lit %d of %d, wrong bike lit %d\n", riders, lead, g.lights, g.named, g.wrong, g.leaderLit, g.leaderDrawn, g.wrongLit);
            CHECK(g.wrong == 0 && g.wrongLit == 0, "gate of %d, leader seat %d: no light named wrong (%d), no wrong bike lit (%d)", riders, lead, g.wrong, g.wrongLit);
            CHECK(g.leaderLit * 100 >= g.leaderDrawn * 98, "gate of %d, leader seat %d: the leader lit on every seat's screen (%d of %d)", riders, lead, g.leaderLit, g.leaderDrawn);
        }
    }
    // The same gates with our own bike not drawn (seat a in run 1224-093627: camera low, no bike of its own):
    // the turn is solved from the lights. Never a light named wrong. A view with one neighbour in it, 1.15 m
    // off, fits the rider on either side with the view turned round, and stays dark: in a row of 3 that is
    // about half the frames the leader is drawn in, so the check is 40 %.
    for (const int riders : {3, 8, 20}) {
        for (const int lead : {1, (riders + 1) / 2, riders}) {
            const Crowd g = GateRun(riders, lead, 99u + riders * 3 + lead, riders <= 8 ? 200 : 40, true);
            std::printf("gate %d riders, own bike hidden, leader seat %d: %d lights, %d named, %d wrong, leader lit %d of %d, wrong bike lit %d\n", riders, lead, g.lights, g.named, g.wrong, g.leaderLit, g.leaderDrawn, g.wrongLit);
            CHECK(g.wrong == 0 && g.wrongLit == 0, "gate of %d, own bike hidden, leader seat %d: no light named wrong (%d), no wrong bike lit (%d)", riders, lead, g.wrong, g.wrongLit);
            CHECK(g.leaderLit * 5 >= g.leaderDrawn * 2, "gate of %d, own bike hidden, leader seat %d: the leader lit in %d of %d", riders, lead, g.leaderLit, g.leaderDrawn);
        }
    }
    // 3 to 6 riders, 4000 scenes each, onboard and chase (CrowdRun): onboard no light is ever named wrong;
    // a chase camera in a tight pack names under 6 % wrong and lights the wrong bike in under 2 % of the leader's frames.
    for (int riders = 3; riders <= 6; ++riders) {
        const Crowd on = CrowdRun(riders, false, 1234u + riders, 4000), ch = CrowdRun(riders, true, 1234u + riders, 4000);
        std::printf("crowd %d riders: onboard %d lights, %d named, %d wrong, leader lit %d of %d | chase %d lights, %d named, %d wrong, wrong bike lit %d, leader lit %d of %d\n",
                    riders, on.lights, on.named, on.wrong, on.leaderLit, on.leaderDrawn, ch.lights, ch.named, ch.wrong, ch.wrongLit, ch.leaderLit, ch.leaderDrawn);
        CHECK(on.wrong == 0 && on.wrongLit == 0, "%d riders onboard: %d lights named wrong", riders, on.wrong);
        CHECK(on.leaderLit * 2 > on.leaderDrawn, "%d riders onboard: the leader lit in %d of %d frames it is drawn", riders, on.leaderLit, on.leaderDrawn);
        CHECK(ch.wrong * 100 < ch.named * 6 && ch.wrongLit * 50 < ch.leaderDrawn, "%d riders chase: %d of %d named wrong, wrong bike lit %d", riders, ch.wrong, ch.named, ch.wrongLit);
    }
    // A big pack onboard, 12 and 20 riders in 50 x 8 m: still no light named wrong, the leader lit nearly always.
    for (const int riders : {12, 20}) {
        const Crowd on = CrowdRun(riders, false, 4321u + riders, 2000);
        std::printf("pack %d riders onboard: %d lights, %d named, %d wrong, leader lit %d of %d\n", riders, on.lights, on.named, on.wrong, on.leaderLit, on.leaderDrawn);
        CHECK(on.wrong == 0 && on.wrongLit == 0, "pack of %d onboard: %d lights named wrong, %d wrong bikes lit", riders, on.wrong, on.wrongLit);
        CHECK(on.leaderLit * 10 >= on.leaderDrawn * 9, "pack of %d onboard: the leader lit in %d of %d frames it is drawn", riders, on.leaderLit, on.leaderDrawn);
    }

    // Leader light on a screen made in the game: `show = leader` on the model's own texture, with its keys.
    {
        std::string bad;
        Config c = Parse("[leader light]\ntexture = leader_band\nshow = leader\nglow = on\nwhen = always\n", &bad);
        CHECK(bad.empty() && c.screens.size() == 1, "a leader screen section parses (%s)", bad.c_str());
        CHECK(c.screens[0].spec.preset == P_LEADER && c.screens[0].spec.always && c.screens[0].glow == 1,
              "show = leader is the leader preset, with when and glow kept");
        const std::string again = WithScreen("[leader light]\ntexture = leader_band\nshow = leader\nwhen = always\n", c.screens[0]);
        CHECK(again.find("when = always") != std::string::npos && again.find("show = leader") != std::string::npos,
              "saving it from the menu keeps when = always");
    }

    // A texture's print: the same at any size and either way up, and not another picture's.
    {
        auto pic = [](int w, int h, bool bottomFirst, int seed) {
            std::vector<uint8_t> px(size_t(w) * h * 4, 255);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const int cx = x * 8 / w, cy = (bottomFirst ? h - 1 - y : y) * 8 / h;
                    for (int k = 0; k < 3; ++k) px[(size_t(y) * w + x) * 4 + k] = uint8_t((cx * 31 + cy * 57 + k * 83 + seed) * 7);
                }
            return px;
        };
        const auto big = pic(512, 256, true, 1), small = pic(128, 64, false, 1), other = pic(512, 256, true, 9);
        const Print a = MakePrint(big.data(), 512, 256, 4, 2048, false, true), b = MakePrint(small.data(), 128, 64, 4, 512, false, false);
        CHECK(Diff(a, b) < 0.01, "half the size twice over is the same picture (%.2f)", Diff(a, b));
        CHECK(Diff(a, b, true) > kSamePicture, "upside down is told apart");
        CHECK(Diff(a, MakePrint(other.data(), 512, 256, 4, 2048, false, true)) > kSamePicture, "another picture");
        CHECK(Diff(a, MakePrint(small.data(), 64, 128, 4, 256, false, false)) == 255, "another shape");
        Print back;
        CHECK(ParsePrint(PrintText(a), &back) && Diff(a, back) == 0 && back.w == 512 && !ParsePrint("512x256 12", &back), "a print through the ini");
        const std::vector<uint8_t> plain(64 * 64 * 4, 90);
        CHECK(Flat(MakePrint(plain.data(), 64, 64, 4, 256, false, false)) && !Flat(a), "a plain colour");
    }
    // A model's textures: a stored DEFLATE block and a fixed one, with a normal map and noise between.
    {
        auto record = [](const char* name, uint32_t type, uint32_t w, uint32_t h, const std::string& z) {
            std::string r(144, '\0');
            std::memcpy(&r[0], name, std::strlen(name));
            const uint32_t size = uint32_t(z.size()) + 8;
            std::memcpy(&r[100], &type, 4), std::memcpy(&r[104], &w, 4), std::memcpy(&r[108], &h, 4), std::memcpy(&r[132], &size, 4);
            return r + z;
        };
        std::string px;
        for (int i = 0; i < 8 * 8; ++i) px += i < 32 ? std::string("\x10\x20\x30\xff", 4) : std::string("\xC0\xA0\x80\xff", 4);   // bottom row first
        const uint16_t n = uint16_t(px.size()), inv = uint16_t(~n);
        const std::string stored = std::string(1, '\1') + std::string((const char*)&n, 2) + std::string((const char*)&inv, 2) + px;
        const std::string edf = std::string(333, 'x') + record("my watch", 0, 8, 8, stored) + record("my watch_n", 1, 8, 8, stored) + std::string(77, '\0') + record("second", 0, 8, 8, stored);
        std::vector<Named> all;
        EdfTextures((const uint8_t*)edf.data(), edf.size(), [&](const Named& t) { all.push_back(t); });
        CHECK(all.size() == 2 && all[0].name == "my watch" && all[1].name == "second", "both colour textures, by name (%zu)", all.size());
        CHECK(all.size() && all[0].print.c[0] == 0xC0 && all[0].print.c[Print::kBytes - 3] == 0x10, "its picture's top first");
        const uint8_t fixed[] = {0x4B, 0x4C, 0x84, 0x01, 0x00};   // zlib: raw DEFLATE, fixed codes, "a" * 10
        std::vector<uint8_t> out;
        CHECK(Inflate(fixed, sizeof(fixed), out, 10) && out == std::vector<uint8_t>(10, 'a'), "a fixed block with a back reference");
        CHECK(!Inflate(fixed, sizeof(fixed), out, 11) && !Inflate(fixed, 2, out, 10), "cut short or the wrong size");
    }
    // Screens on any texture: the section's name and the texture's are the creator's.
    {
        std::string bad;
        const Config c = Parse("[my watch]\ntexture = My_Watch\nshow = tach\nunits = mph\nglow = on\nturn = 90\nmirror = on\n"
                               "[channel6]\npreset = dash\n[logo]\ntexture = x\nshow = Logo.GIF\n[nothing]\nshow = lap\n[channel9]\npreset = dash\n[plugin]\nupdate = off\n", &bad);
        CHECK(c.screens.size() == 2 && c.on[6] && c.spec[6].preset == P_DASH && !c.update, "screens, a channel and [plugin] in one file");
        CHECK(c.screens.size() == 2 && c.screens[0].name == "my watch" && c.screens[0].texture == "My_Watch" && c.screens[0].show == "tach" && c.screens[0].units &&
              c.screens[0].spec.mph && c.screens[0].glow == 1 && c.screens[0].turn == 1 && c.screens[0].mirror, "every key of a screen");
        CHECK(c.screens.size() == 2 && c.screens[1].show == "Logo.GIF" && IsPicture("Logo.GIF") && !IsPicture("..\\a.png"), "a picture keeps its case");
        CHECK(bad.find("[nothing] has no texture") != std::string::npos && bad.find("[channel9]") != std::string::npos, "what can't be used is named: %s", bad.c_str());

        Screen s = c.screens[0];
        s.show = "lap", s.turn = 0, s.mirror = false, s.units = false;
        const std::string was = "; mine\r\n[channel6]\r\npreset = dash\r\n\r\n[My Watch]\r\ntexture = old\r\nshow = tach\r\naccent1 = FF0000\r\n\r\n[logo]\r\ntexture = x\r\n";
        const std::string now = WithScreen(was, s);
        const Config d = Parse(now);
        CHECK(d.screens.size() == 2 && d.on[6] && d.screens[0].texture == "My_Watch" && d.screens[0].show == "lap" && d.screens[0].spec.accent1.r == 255 && d.screens[0].spec.accent1.g == 0,
              "saving over a section keeps its colours and every other section:\n%s", now.c_str());
        CHECK(now.find("; mine") == 0 && WithScreen(now, s) == now, "comments stay, and saving twice changes nothing");
        CHECK(Parse(WithScreen("", s)).screens.size() == 1, "a new file");
    }
    // Saved by Notepad as "UTF-8 with BOM": three bytes before the first line, which is still the first section.
    {
        const std::string bom = "\xEF\xBB\xBF";
        std::string bad;
        const Config c = Parse(bom + "[channel6]\npreset = dash\n", &bad);
        CHECK(c.on[6] && c.spec[6].preset == P_DASH && bad.empty(), "the first section of an animate.ini with a BOM is read: %s", bad.c_str());
        const Pack p = ParsePack(bom + "[pack]\nname = Mine\nchannel = 6\n", &bad);
        CHECK(p.name == "Mine" && p.channel[6] && bad.empty(), "and of a pack.ini: %s", bad.c_str());
        Screen s;
        s.name = "watch", s.texture = "watch";
        const std::string saved = WithScreen(bom + "[watch]\ntexture = watch\naccent1 = 00ff00\n", s);
        CHECK(Parse(saved).screens.size() == 1 && saved.compare(0, 7, "[watch]") == 0, "the menu saves over that section, not beside it:\n%s", saved.c_str());
    }
    // Turn and Mirror: three more quarter turns undo one.
    {
        Image a, b, back;
        a.init(3, 2);
        for (size_t i = 0; i < a.px.size(); ++i) a.px[i] = uint8_t(i);
        Turned(a, 1, false, b);
        CHECK(b.w == 2 && b.h == 3 && b.px[4] == a.px[0], "the top left corner goes to the top right");
        Turned(b, 3, false, back);
        CHECK(back.px == a.px, "round again");
        Turned(a, 0, true, b);
        CHECK(b.px[0] == a.px[8], "mirrored");
    }

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("animate: all passed\n");
    return g_failures ? 1 : 0;
}
