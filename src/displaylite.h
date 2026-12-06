// displaylite.h - the pure part of display_lite.dlo (src/displaylite.cpp): the creator's config
// file, the values a screen shows, and the screens themselves. docs/DISPLAY_LITE.md is the
// creator's side. Pure C++, runs anywhere; tests/displaylite_test.cpp.
//
// A frost_custom<n> face (src/laptimer.h finds it among the game's texture uploads) is drawn on a
// canvas the screen's own shape (`canvas = 232x256`), then stretched over the whole texture, so a
// model whose screen UVs cover the full texture shows it unstretched whatever the texture's size.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>

#include "laptimer.h"

namespace displaylite {

using laptimer::Image;
using laptimer::Rgba;

enum Preset { P_WATCH, P_DASH, P_SINGLE, P_LIGHTS };
enum Pattern { L_CHASE, L_TWINKLE, L_CYCLE, L_ALLON, L_RPM };
enum Widget { W_LAP, W_LAST, W_PB, W_AVG, W_RPM, W_SPEED, W_GEAR, W_CLOCK };

/// One channel's screen, from its [channel<n>] section.
struct Spec {
    Preset preset = P_WATCH;
    Widget widget = W_LAP;   // preset = single only
    int    cw = 0, ch = 0;   // canvas; 0 = the preset's own
    bool   mph = false;
    Rgba   bg{0, 0, 0, 255}, text{255, 255, 255, 255}, accent1{0, 255, 64, 255}, accent2{255, 176, 0, 255};
    Pattern pattern = L_CHASE;   // preset = lights only
    std::vector<int> strings;    // bulbs per string, in chase order; empty = one string of every cell
    // lights: the template's own 512 x 256 pixels, so each bulb's cell lands where its UVs are
    int width() const { return preset == P_LIGHTS ? 512 : cw > 0 ? cw : preset == P_WATCH ? 232 : 256; }
    int height() const { return preset == P_LIGHTS ? 256 : ch > 0 ? ch : preset == P_WATCH ? 256 : 128; }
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
            else if (v == "lights") s.preset = P_LIGHTS;
            else ok = false;
        } else if (k == "pattern") {
            static const char* names[] = {"chase", "twinkle", "cycle", "allon", "rpm"};
            ok = false;
            for (int i = 0; i < 5; ++i)
                if (v == names[i]) s.pattern = Pattern(i), ok = true;
        } else if (k == "strings") {
            s.strings.clear();
            for (size_t a = 0; ok && a < v.size();) {
                char* end = nullptr;
                const long n = std::strtol(v.c_str() + a, &end, 10);
                ok = end != v.c_str() + a && n > 0;
                if (ok) s.strings.push_back(int(n));
                a = size_t(end - v.c_str());
                while (a < v.size() && (v[a] == ',' || v[a] == ' ')) ++a;
            }
            if (!ok) s.strings.clear();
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
    int    hour = -1, minute = -1;
    double t = 0;       // seconds the plugin has run: the lights' clock
    double chase = 0;   // lights, rpm pattern: how far the chase has run, in bulbs (faster with revs)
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

// ---- lights: bulb strings UV'd one bulb per cell of the frost_custom template ----
// The cells are 16 x 16 template pixels, 32 across and 14 down between the template's 16-pixel
// bands. The bulbs take cells left to right, row after row, one string straight after another.
constexpr int kCell = 16, kCols = 32, kRows = 14, kTop = 16;

/// Red, green, blue, amber along each string, as on a C9 string: full channels, the brightest the
/// lit texture can show.
constexpr Rgba kBulb[4] = {{255, 20, 10, 255}, {30, 255, 20, 255}, {30, 60, 255, 255}, {255, 160, 0, 255}};
/// An unlit bulb still shows its coloured glass.
constexpr float kUnlit = 0.2f;

inline uint32_t Hash(uint32_t x) {
    x ^= x >> 16, x *= 0x7feb352dU, x ^= x >> 15, x *= 0x846ca68bU, x ^= x >> 16;
    return x;
}

/// Bulb `k` of its string (`g` counts every bulb): its colour and how lit it is, 0..1.
inline float Bulb(const Spec& s, const Values& v, int k, int g, Rgba* c) {
    *c = kBulb[k % 4];
    switch (s.pattern) {
        case L_CHASE: return (k - long(v.t * 8)) % 3 == 0 ? 1.0f : kUnlit;   // every third bulb, 8 steps a second
        case L_TWINKLE: {  // lit, each bulb dipping out briefly in its own slow rhythm
            const uint32_t h = Hash(uint32_t(g) + 1);
            const double period = 1.2 + (h >> 8) % 200 / 100.0, phase = (h >> 16) % 1000 / 1000.0;
            const double dip = std::sin(6.283185307 * (v.t / period + phase));
            return 1.0f - (1.0f - kUnlit) * float(std::pow(dip > 0 ? dip : 0, 8));
        }
        case L_CYCLE: {  // the whole bike one colour, 2 s each, cross-fading in the last 0.4 s
            const long n = long(v.t / 2);
            const double f = v.t / 2 - n, m = f < 0.8 ? 0 : (f - 0.8) / 0.2;
            const Rgba a = kBulb[n % 4], b = kBulb[(n + 1) % 4];
            *c = Rgba{uint8_t(a.r + (b.r - a.r) * m), uint8_t(a.g + (b.g - a.g) * m), uint8_t(a.b + (b.b - a.b) * m), 255};
            return 1.0f;
        }
        case L_RPM: {  // the chase, its speed set by the caller from the revs, brighter with them
            const float f = v.redline > 0 ? float(v.rpm) / float(v.redline) : 0;
            const float lit = 0.35f + 0.65f * (f < 0 ? 0 : f > 1 ? 1 : f);
            return (k - long(v.chase)) % 3 == 0 ? lit : kUnlit * lit;
        }
        default: return 1.0f;   // all on
    }
}

inline void Lights(Image& im, const Spec& s, const Values& v) {
    Spec one = s;
    if (one.strings.empty()) one.strings.push_back(kCols * kRows);
    int g = 0;
    for (size_t str = 0; str < one.strings.size(); ++str)
        for (int k = 0; k < one.strings[str]; ++k, ++g) {
            if (g >= kCols * kRows) return;
            Rgba c;
            const float l = Bulb(one, v, k, g, &c);
            const int x = g % kCols * kCell, y = kTop + g / kCols * kCell;
            im.fill(x + 1, y + 1, x + kCell - 1, y + kCell - 1, Rgba{uint8_t(c.r * l), uint8_t(c.g * l), uint8_t(c.b * l), 255});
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
        case P_LIGHTS: Lights(im, s, v); break;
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
