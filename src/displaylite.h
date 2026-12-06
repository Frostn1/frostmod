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

enum Preset { P_WATCH, P_DASH, P_SINGLE, P_RIMS, P_NUMBER };
enum Widget { W_LAP, W_LAST, W_PB, W_AVG, W_RPM, W_SPEED, W_GEAR, W_CLOCK };

/// One channel's screen, from its [channel<n>] section.
struct Spec {
    Preset preset = P_WATCH;
    Widget widget = W_LAP;   // preset = single only
    int    cw = 0, ch = 0;   // canvas; 0 = the preset's own
    bool   mph = false;
    Rgba   bg{0, 0, 0, 255}, text{255, 255, 255, 255}, accent1{0, 255, 64, 255}, accent2{255, 176, 0, 255};
    bool animated() const { return preset == P_RIMS || preset == P_NUMBER; }
    int width() const { return cw > 0 ? cw : preset == P_WATCH ? 232 : preset == P_NUMBER ? 512 : 256; }
    int height() const { return ch > 0 ? ch : preset == P_WATCH || preset == P_NUMBER ? 256 : 128; }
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
            else if (v == "rims") s.preset = P_RIMS;
            else if (v == "number") s.preset = P_NUMBER;
            else ok = false;
        } else if (k == "widget") {
            static const char* names[] = {"lap", "last", "pb", "avg", "rpm", "speed", "gear", "clock"};
            ok = false;
            for (int i = 0; i < 8; ++i)
                if (v == names[i]) s.widget = Widget(i), ok = true;
        } else if (k == "canvas") {
            ok = std::sscanf(v.c_str(), "%dx%d", &s.cw, &s.ch) == 2 && s.cw >= 16 && s.ch >= 16 && s.cw <= 2048 && s.ch <= 2048;
            if (!ok) s.cw = s.ch = 0;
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
    double t = 0;                                     // seconds, drives the livery animations
    double shiftAt = -1e9;                            // t of the last gear change
    std::string number;                               // the rider's race number, from the profile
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

inline double Clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

inline Rgba Mix(Rgba a, Rgba b, double f) {
    return Rgba{Byte(a.r + (b.r - a.r) * f), Byte(a.g + (b.g - a.g) * f), Byte(a.b + (b.b - a.b) * f), 255};
}

/// Glowing rings on the rim faces: the front rim the top half, the rear the bottom; u once round the
/// wheel, the band top the rim's outer edge. Six light arcs chase round against the wheel. With the
/// speed (full at 90 km/h) they stretch into one unbroken ring and shift from accent1 to accent2.
inline void Rims(Image& im, const Spec& s, const Values& v) {
    const int W = im.w, H = im.h, kArcs = 6;
    const double kPi = 3.14159265358979, sp = Clamp01((v.speed < 0 ? 0 : v.speed) / 25.0);
    const double fill = std::fmin(1.0, 0.3 + 0.75 * sp * sp), pulse = 0.85 + 0.15 * std::sin(2 * kPi * 1.5 * v.t);
    const Rgba c = Mix(s.accent1, s.accent2, sp);
    std::vector<double> lit(W);
    for (int band = 0; band < 2; ++band) {
        const double head = Frac(-(0.35 + 0.4 * sp) * v.t + band * 0.5 / kArcs);
        for (int x = 0; x < W; ++x) {
            const double d = Frac(((x + 0.5) / W - head) * kArcs);   // 0..1 through one arc slot
            const double edge = fill >= 1 ? 1 : Clamp01(std::fmin(d, fill - d) * 24);   // soft ends, 1/24 of a slot
            lit[x] = d < fill ? edge * (0.55 + 0.45 * (1 - d / fill)) : 0;   // bright head, fading tail
        }
        const int y0 = band * H / 2, y1 = (band + 1) * H / 2;
        for (int y = y0; y < y1; ++y) {
            const double a = (y - y0 + 0.5) / (y1 - y0) - 0.5;
            const double tube = std::exp(-(a * a) / (0.16 * 0.16)) + 0.3 * std::exp(-(a * a) / (0.4 * 0.4));
            uint8_t* p = &im.px[size_t(y) * W * 4];
            for (int x = 0; x < W; ++x, p += 4) {
                const double e = tube * lit[x] * pulse, on = Clamp01(e), hot = e > 0.9 ? (e - 0.9) * 1.2 : 0;
                p[0] = Byte(s.bg.r * (1 - on) + c.r * on + 255 * hot), p[1] = Byte(s.bg.g * (1 - on) + c.g * on + 255 * hot);
                p[2] = Byte(s.bg.b * (1 - on) + c.b * on + 255 * hot), p[3] = 255;
            }
        }
    }
}

/// Stroke digits on a 0.6 x 1 box, y down: polylines, -1 ends one.
inline const float* DigitStrokes(char d) {
    static const float k[10][16] = {
        {0, 0, .6f, 0, .6f, 1, 0, 1, 0, 0, -1},
        {.12f, .18f, .38f, 0, .38f, 1, -1},
        {0, 0, .6f, 0, .6f, .42f, 0, 1, .6f, 1, -1},
        {0, 0, .6f, 0, .6f, .5f, .12f, .5f, .6f, .5f, .6f, 1, 0, 1, -1},
        {.45f, 1, .45f, 0, 0, .66f, .6f, .66f, -1},
        {.6f, 0, 0, 0, 0, .45f, .6f, .45f, .6f, 1, 0, 1, -1},
        {.6f, 0, 0, 0, 0, 1, .6f, 1, .6f, .5f, 0, .5f, -1},
        {0, 0, .6f, 0, .18f, 1, -1},
        {0, .5f, 0, 0, .6f, 0, .6f, 1, 0, 1, 0, .5f, .6f, .5f, -1},
        {.6f, .5f, 0, .5f, 0, 0, .6f, 0, .6f, 1, 0, 1, -1}};
    return d >= '0' && d <= '9' ? k[d - '0'] : nullptr;
}

/// Distance (in digit heights) from each pixel of a w x h cell to the strokes of `num`, centred with
/// digits `h * size` tall: what Number shades, kept while the number and the canvas stay the same.
inline const std::vector<float>& DigitField(const std::string& num, int w, int h, double size) {
    static std::string key;
    static std::vector<float> f;
    const std::string want = num + "|" + std::to_string(w) + "x" + std::to_string(h);
    if (key == want) return f;
    key = want;
    struct Seg { double x0, y0, x1, y1; };
    std::vector<Seg> segs;
    const double gap = 0.28, adv = 0.6 + gap, total = num.size() * adv - gap;
    const double dh = std::fmin(h * size, w * 0.9 / (total + 0.15)), x0 = (w - total * dh) / 2, y0 = (h - dh) / 2;
    for (size_t i = 0; i < num.size(); ++i) {
        const float* p = DigitStrokes(num[i]);
        for (int j = 0; p && p[j + 2] >= 0; j += 2) {
            segs.push_back({x0 + (i * adv + p[j]) * dh, y0 + p[j + 1] * dh, x0 + (i * adv + p[j + 2]) * dh, y0 + p[j + 3] * dh});
        }
    }
    f.assign(size_t(w) * h, 1e9f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double best = 1e18;
            for (const Seg& s : segs) {
                const double dx = s.x1 - s.x0, dy = s.y1 - s.y0, px = x + 0.5 - s.x0, py = y + 0.5 - s.y0;
                const double t = Clamp01((px * dx + py * dy) / (dx * dx + dy * dy)), ex = px - t * dx, ey = py - t * dy;
                best = std::fmin(best, ex * ex + ey * ey);
            }
            f[size_t(y) * w + x] = float(std::sqrt(best) / dh);
        }
    return f;
}

/// The rider's number on each plate: three cells side by side, front plate, left, right. The digits
/// fill with the rpm like a tank, a wave on the surface, accent1 turning accent2 at the redline; a
/// neon outline breathes round them, and a gear change flashes them white.
inline void Number(Image& im, const Spec& s, const Values& v) {
    const int W = im.w, H = im.h, cw = W / 3;
    const double kPi = 3.14159265358979, kStroke = 0.09;
    const double rev = Clamp01(v.redline > 0 ? double(v.rpm) / v.redline : 0), level = 0.12 + 0.88 * rev;
    const double flash = std::exp(-(v.t - v.shiftAt) * 5.0) * (v.t >= v.shiftAt), breathe = 0.7 + 0.3 * std::sin(2 * kPi * 0.9 * v.t);
    const Rgba liquid = Mix(s.accent1, s.accent2, rev * rev), empty = Mix(s.bg, s.text, 0.22);
    const std::vector<float>& f = DigitField(v.number, cw, H, 0.62);
    for (int cell = 0; cell < 3; ++cell)
        for (int y = 0; y < H; ++y) {
            uint8_t* p = &im.px[(size_t(y) * W + cell * cw) * 4];
            for (int x = 0; x < cw; ++x, p += 4) {
                const double d = f[size_t(y) * cw + x];
                if (d > kStroke + 0.25) continue;
                // the digits span 0.19..0.81 of the height: the surface rises through them with the rpm
                const double surface = 0.81 - 0.62 * level + 0.02 * std::sin(2 * kPi * (x * 1.6 / cw - 1.2 * v.t));
                const double in = Clamp01((kStroke - d) * 60.0);   // ~1 px soft edge
                const double depth = (y + 0.5) / H - surface;
                Rgba body = depth < 0 ? empty : depth < 0.015 ? Mix(liquid, s.text, 0.5) : liquid;   // a lit meniscus
                body = Mix(body, Rgba{255, 255, 255, 255}, flash);
                const double glow = (d > kStroke ? std::exp(-(d - kStroke) / 0.05) : 1) * breathe;
                const Rgba gc = Mix(s.bg, s.accent1, Clamp01(glow + flash * glow));
                const Rgba o = Mix(gc, body, in);
                p[0] = o.r, p[1] = o.g, p[2] = o.b, p[3] = 255;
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
        case P_RIMS: Rims(im, s, v); break;
        case P_NUMBER: Number(im, s, v); break;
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
