// displaylite.h - the pure part of display_lite.dlo (src/displaylite.cpp): the creator's config
// file, the values a screen shows, and the screens themselves. docs/DISPLAY_LITE.md is the
// creator's side. Pure C++, runs anywhere; tests/displaylite_test.cpp.
//
// A frost_custom<n> face (src/laptimer.h finds it among the game's texture uploads) is drawn on a
// canvas the screen's own shape (`canvas = 232x256`), then stretched over the whole texture, so a
// model whose screen UVs cover the full texture shows it unstretched whatever the texture's size.
#pragma once

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "laptimer.h"

namespace displaylite {

using laptimer::Image;
using laptimer::Rgba;

enum Preset { P_WATCH, P_DASH, P_SINGLE, P_GLOW, P_FLAMES };
enum Widget { W_LAP, W_LAST, W_PB, W_AVG, W_RPM, W_SPEED, W_GEAR, W_CLOCK };

/// One channel's screen, from its [channel<n>] section.
struct Spec {
    Preset preset = P_WATCH;
    Widget widget = W_LAP;   // preset = single only
    int    cw = 0, ch = 0;   // canvas; 0 = the preset's own
    int    bands = 1;        // preset = glow: outline loops, one horizontal band each
    bool   mph = false;
    Rgba   bg{0, 0, 0, 255}, text{255, 255, 255, 255}, accent1{0, 255, 64, 255}, accent2{255, 176, 0, 255};
    bool animated() const { return preset == P_GLOW || preset == P_FLAMES; }
    int width() const { return cw > 0 ? cw : preset == P_WATCH ? 232 : animated() ? 512 : 256; }
    int height() const { return ch > 0 ? ch : preset == P_WATCH || animated() ? 256 : 128; }
};

struct Config {
    Spec spec[laptimer::kChannels + 1];   // index = channel; a channel without a section gets the watch
};

inline bool ParseColour(const std::string& v, Rgba* out) {
    std::string s = v[0] == '#' ? v.substr(1) : v;
    if (s.size() != 6) return false;
    char* end = nullptr;
    const unsigned long n = std::strtoul(s.c_str(), &end, 16);
    if (*end) return false;
    *out = Rgba{uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n), 255};
    return true;
}

inline std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

inline std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

/// The ini text: [channel1]..[channel8], each with preset/widget/canvas/units and colours. A line
/// it cannot read is skipped and named in `bad`, so a typo shows in the log instead of silently.
inline Config Parse(const std::string& text, std::string* bad = nullptr) {
    Config c;
    int chn = 0;
    size_t at = 0;
    while (at <= text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(at, nl - at);
        at = nl + 1;
        const size_t semi = line.find(';');
        if (semi != std::string::npos) line.resize(semi);
        line = Trim(line);
        if (line.empty()) continue;
        if (line[0] == '[') {
            int n = 0;
            chn = std::sscanf(Lower(line).c_str(), "[channel%d]", &n) == 1 && n >= 1 && n <= laptimer::kChannels ? n : -1;
            if (chn < 0 && bad) *bad += line + "\n";
            continue;
        }
        const size_t eq = line.find('=');
        if (chn <= 0 || eq == std::string::npos) { if (bad) *bad += line + "\n"; continue; }
        const std::string k = Lower(Trim(line.substr(0, eq))), v = Lower(Trim(line.substr(eq + 1)));
        Spec& s = c.spec[chn];
        bool ok = true;
        if (k == "preset") {
            if (v == "watch") s.preset = P_WATCH;
            else if (v == "dash") s.preset = P_DASH;
            else if (v == "single") s.preset = P_SINGLE;
            else if (v == "glow") s.preset = P_GLOW;
            else if (v == "flames") s.preset = P_FLAMES;
            else ok = false;
        } else if (k == "widget") {
            static const char* names[] = {"lap", "last", "pb", "avg", "rpm", "speed", "gear", "clock"};
            ok = false;
            for (int i = 0; i < 8; ++i)
                if (v == names[i]) s.widget = Widget(i), ok = true;
        } else if (k == "canvas") {
            ok = std::sscanf(v.c_str(), "%dx%d", &s.cw, &s.ch) == 2 && s.cw >= 16 && s.ch >= 16 && s.cw <= 2048 && s.ch <= 2048;
            if (!ok) s.cw = s.ch = 0;
        } else if (k == "bands") {
            ok = std::sscanf(v.c_str(), "%d", &s.bands) == 1 && s.bands >= 1 && s.bands <= 16;
            if (!ok) s.bands = 1;
        } else if (k == "units") {
            ok = v == "kmh" || v == "mph";
            s.mph = v == "mph";
        } else if (k == "background") ok = ParseColour(v, &s.bg);
        else if (k == "text") ok = ParseColour(v, &s.text);
        else if (k == "accent1") ok = ParseColour(v, &s.accent1);
        else if (k == "accent2") ok = ParseColour(v, &s.accent2);
        else ok = false;
        if (!ok && bad) *bad += line + "\n";
    }
    return c;
}

/// Everything a screen can show; -1 / 0 where the game has not said yet.
struct Values {
    double live = -1, last = -1, pb = -1, avg = -1;   // seconds
    int    rpm = 0, gear = 0, redline = 0, shift = 0;
    float  speed = -1;                                // m/s
    float  throttle = 0;                              // 0..1
    double t = 0;                                     // seconds, drives the livery animations
    int    hour = -1, minute = -1;
};

/// The average of the valid laps finished this event.
class Average {
public:
    void reset() { n_ = 0, sum_ = 0; }
    void add(double s) { if (s > 0) ++n_, sum_ += s; }
    double value() const { return n_ ? sum_ / n_ : -1; }

private:
    int    n_ = 0;
    double sum_ = 0;
};

/// "1:08.4": tenths, cut not rounded, like the game's own HUD; "-:--.-" for none.
inline std::string Tenths(double s) {
    if (!(s > 0)) return "-:--.-";
    const long t = long(s * 10.0);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%ld:%02ld.%ld", t / 600, (t % 600) / 10, t % 10);
    return buf;
}

inline std::string Gear(int g) { return g <= 0 ? "N" : std::to_string(g); }
inline std::string Speed(const Values& v, bool mph) {
    return v.speed < 0 ? "-" : std::to_string(int(v.speed * (mph ? 2.23694f : 3.6f) + 0.5f));
}
inline std::string Clock(const Values& v) {
    if (v.hour < 0) return "--:--";
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", v.hour, v.minute);
    return buf;
}

/// `s` as large as fits the box, centred in it.
inline void Fit(Image& im, const std::string& s, int x, int y, int w, int h, Rgba c) {
    const int k = laptimer::FitScale(s, w, h);
    laptimer::Text(im, s, x + (w - laptimer::TextCols(s) * k) / 2, y + (h - 7 * k) / 2, k, c);
}

/// A value row: an optional coloured tag top-left, the value as large as fits under it.
inline void Row(Image& im, int top, int h, const std::string& s, Rgba c, const char* tag, Rgba bg) {
    const int pad = im.w / 48 + 1;
    if (tag) {
        const int k = h / 28 + 1, th = 9 * k;
        im.fill(pad, top + k, pad + (laptimer::TextCols(tag) + 2) * k, top + k + th, c);
        laptimer::Text(im, tag, pad + k, top + 2 * k, k, bg);
        top += th + 2 * k, h -= th + 2 * k;
    }
    Fit(im, s, pad, top, im.w - 2 * pad, h, c);
}

/// The rev bar: grey track, filled to rpm / redline in the text colour, accent2 past the shift point.
inline void Bar(Image& im, int x, int y, int w, int h, const Values& v, const Spec& s) {
    im.fill(x, y, x + w, y + h, Rgba{48, 48, 48, 255});
    const int top = v.redline > 0 ? v.redline : 15000;
    int f = int(double(v.rpm) / top * w);
    f = f < 0 ? 0 : f > w ? w : f;
    im.fill(x, y, x + f, y + h, v.shift > 0 && v.rpm >= v.shift ? s.accent2 : s.text);
}

inline const char* Label(Widget w, bool mph) {
    switch (w) {
        case W_LAST: return "LAST LAP";
        case W_PB: return "PB";
        case W_AVG: return "AVG LAP";
        case W_RPM: return "RPM";
        case W_SPEED: return mph ? "MPH" : "KMH";
        case W_GEAR: return "GEAR";
        case W_CLOCK: return "TIME";
        default: return "LAP";
    }
}

inline std::string Value(Widget w, const Values& v, bool mph) {
    switch (w) {
        case W_LAST: return Tenths(v.last);
        case W_PB: return Tenths(v.pb);
        case W_AVG: return Tenths(v.avg);
        case W_RPM: return std::to_string(v.rpm);
        case W_SPEED: return Speed(v, mph);
        case W_GEAR: return Gear(v.gear);
        case W_CLOCK: return Clock(v);
        default: return Tenths(v.live);
    }
}

inline double Frac(double x) { return x - std::floor(x); }

inline uint8_t Byte(double x) { return uint8_t(x <= 0 ? 0 : x >= 255 ? 255 : x + 0.5); }

/// Smooth value noise in [0, 1].
inline double Noise(double x, double y) {
    auto h = [](int i, int j) {
        uint32_t n = uint32_t(i) * 374761393u + uint32_t(j) * 668265263u;
        n = (n ^ (n >> 13)) * 1274126177u;
        return double((n ^ (n >> 16)) & 0xffff) / 65535.0;
    };
    const int i = int(std::floor(x)), j = int(std::floor(y));
    double fx = x - i, fy = y - j;
    fx = fx * fx * (3 - 2 * fx), fy = fy * fy * (3 - 2 * fy);
    const double a = h(i, j) + (h(i + 1, j) - h(i, j)) * fx, b = h(i, j + 1) + (h(i + 1, j + 1) - h(i, j + 1)) * fx;
    return a + (b - a) * fy;
}

/// A neon tube along each outline loop: one horizontal band per loop, the plastic's edge at the band
/// top, u round the loop. It breathes, a bright pulse runs round it, and the colour flows from accent1
/// to accent2 and back along its length.
inline void Glow(Image& im, const Spec& s, const Values& v) {
    const int W = im.w, H = im.h, n = s.bands;
    const double kPi = 3.14159265358979, breathe = 0.62 + 0.38 * std::sin(2 * kPi * 0.8 * v.t);
    std::vector<double> lit(W), mix(W);
    for (int k = 0; k < n; ++k) {
        const double head = Frac(0.28 * v.t + k * 0.37);
        for (int x = 0; x < W; ++x) {
            const double u = (x + 0.5) / W, d = Frac(u - head + 1.0), back = d > 0.5 ? 1 - d : d;
            lit[x] = breathe + 1.4 * std::exp(-(back * back) / (0.07 * 0.07));
            mix[x] = 0.5 + 0.5 * std::sin(2 * kPi * (2 * u - 0.18 * v.t));
        }
        const int y0 = k * H / n, y1 = (k + 1) * H / n;
        for (int y = y0; y < y1; ++y) {
            const double a = (y - y0 + 0.5) / (y1 - y0) - 0.5;
            const double tube = std::exp(-(a * a) / (0.2 * 0.2)) + 0.35 * std::exp(-(a * a) / (0.5 * 0.5));
            uint8_t* p = &im.px[size_t(y) * W * 4];
            for (int x = 0; x < W; ++x, p += 4) {
                const double e = tube * lit[x], m = mix[x], on = e > 1 ? 1 : e, hot = e > 0.95 ? (e - 0.95) * 0.9 : 0;
                const double c[3] = {s.accent1.r + (s.accent2.r - s.accent1.r) * m, s.accent1.g + (s.accent2.g - s.accent1.g) * m,
                                     s.accent1.b + (s.accent2.b - s.accent1.b) * m};
                const double bg[3] = {double(s.bg.r), double(s.bg.g), double(s.bg.b)};
                for (int i = 0; i < 3; ++i) p[i] = Byte(bg[i] * (1 - on) + c[i] * on + 255 * hot);
                p[3] = 255;
            }
        }
    }
}

/// Flames streaming back from the front edge (u = 0) of a side panel. They reach further with the
/// rpm and flicker faster and burn hotter with the throttle; flat out the core turns blue-white.
inline void Flames(Image& im, const Spec& s, const Values& v) {
    const int W = im.w, H = im.h;
    const double kPi = 3.14159265358979;
    const double rev = v.redline > 0 ? double(v.rpm) / v.redline : 0, r = rev < 0 ? 0 : rev > 1 ? 1 : rev;
    const double thr = v.throttle < 0 ? 0 : v.throttle > 1 ? 1 : v.throttle;
    const double reach = 0.22 + 0.78 * r, speed = 1.2 + 5.0 * thr, t = v.t * speed;
    // heat 0 (the tip) .. 1 (the root) -> colour: bg, accent2 darkened, accent2, accent1, the core
    const Rgba core = thr > 0.85 ? Rgba{170, 220, 255, 255} : s.text;
    const Rgba stops[5] = {s.bg, Rgba{uint8_t(s.accent2.r * 0.55), uint8_t(s.accent2.g * 0.35), uint8_t(s.accent2.b * 0.35), 255},
                           s.accent2, s.accent1, core};
    uint8_t lut[256][3];
    for (int i = 0; i < 256; ++i) {
        const double h = i / 255.0 * 4;
        const int a = int(h) > 3 ? 3 : int(h);
        const double f = h - a;
        const Rgba& c0 = stops[a];
        const Rgba& c1 = stops[a + 1];
        lut[i][0] = Byte(c0.r + (c1.r - c0.r) * f), lut[i][1] = Byte(c0.g + (c1.g - c0.g) * f), lut[i][2] = Byte(c0.b + (c1.b - c0.b) * f);
    }
    const double glow = 0.75 + 0.25 * thr;
    for (int y = 0; y < H; ++y) {
        const double vv = (y + 0.5) / H;
        const double tongue = 0.5 + 0.5 * std::cos(2 * kPi * (vv * 3.2 + 0.11 * t + 0.15 * std::sin(0.7 * t)));
        const double len = reach * (0.3 + 0.7 * std::pow(tongue, 1.6)) * (0.8 + 0.35 * Noise(vv * 8, t * 1.3));
        uint8_t* p = &im.px[size_t(y) * W * 4];
        for (int x = 0; x < W; ++x, p += 4) {
            const double u = (x + 0.5) / W;
            const double wob = 0.05 * (Noise(u * 6 - t * 1.8, vv * 10) - 0.5) * (0.4 + u);
            const double q = (u + wob) / len;
            double heat = q >= 1 ? 0 : (1 - q) * glow + 0.18 * (Noise(u * 14 - t * 2.4, vv * 16) - 0.5);
            heat = heat < 0 ? 0 : heat > 1 ? 1 : heat;
            const uint8_t* c = lut[int(heat * 255)];
            p[0] = c[0], p[1] = c[1], p[2] = c[2], p[3] = 255;
        }
    }
}

/// The screen, row 0 = image top, at the spec's canvas size.
inline void Draw(Image& im, const Spec& s, const Values& v) {
    const int W = s.width(), H = s.height();
    im.init(W, H);
    im.fill(0, 0, W, H, s.bg);
    const int pad = W / 32 + 1;
    switch (s.preset) {
        case P_WATCH:   // the bar watch: running lap, PB (accent1 tag), average lap (accent2 tag)
            Row(im, 0, H * 36 / 100, Tenths(v.live), s.text, nullptr, s.bg);
            Row(im, H * 36 / 100, H * 32 / 100, Tenths(v.pb), s.accent1, "PB", s.bg);
            Row(im, H * 68 / 100, H - H * 68 / 100, Tenths(v.avg), s.accent2, "AVG", s.bg);
            break;
        case P_DASH: {  // rev bar and rpm; gear big on the left; speed and the running lap beside it
            const int r1 = H * 28 / 100, r2 = H * 72 / 100, bw = W * 64 / 100;
            Bar(im, pad, pad, bw - 2 * pad, r1 - 2 * pad, v, s);
            Fit(im, std::to_string(v.rpm), bw, pad, W - bw - pad, r1 - 2 * pad, s.text);
            const int sx = W * 32 / 100, unitH = (r2 - r1) / 4;
            Fit(im, Gear(v.gear), pad, r1, sx - pad, H - r1 - pad, s.accent1);
            Fit(im, Speed(v, s.mph), sx, r1 + pad, W - sx - pad, r2 - r1 - unitH - 2 * pad, s.text);
            Fit(im, s.mph ? "MPH" : "KMH", sx, r2 - unitH - pad, W - sx - pad, unitH, s.accent2);
            Fit(im, Tenths(v.live), sx, r2, W - sx - pad, H - r2 - pad, s.text);
            break;
        }
        case P_GLOW: Glow(im, s, v); break;
        case P_FLAMES: Flames(im, s, v); break;
        case P_SINGLE: {  // one widget filling the screen, its name under it
            const int bigH = H * 64 / 100;
            if (s.widget == W_RPM) {
                Fit(im, std::to_string(v.rpm), pad, pad, W - 2 * pad, bigH * 70 / 100 - pad, s.text);
                Bar(im, pad, bigH * 74 / 100, W - 2 * pad, bigH * 22 / 100, v, s);
            } else {
                Fit(im, Value(s.widget, v, s.mph), pad, pad, W - 2 * pad, bigH - pad, s.text);
            }
            Fit(im, Label(s.widget, s.mph), pad, bigH + pad, W - 2 * pad, (H - bigH) * 60 / 100, s.accent1);
            break;
        }
    }
}

}  // namespace displaylite
