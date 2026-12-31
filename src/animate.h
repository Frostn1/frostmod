// animate.h - the pure part of animate.dlo (src/animate.cpp): the creator's config
// file, the values a screen shows, and the screens themselves. docs/ANIMATE.md is the
// creator's side. Pure C++, runs anywhere; tests/animate_test.cpp.
//
// A screen is any texture a section of animate.ini names by its picture (animate_print.h), or a
// frost_custom<n> template (src/laptimer.h). It is drawn on a canvas the screen's own shape
// (`canvas = 232x256`), then stretched over the whole texture, so a model whose screen UVs cover the
// full texture shows it unstretched whatever the texture's size.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "animate_print.h"
#include "dyncam.h"
#include "laptimer.h"

namespace animate {

using laptimer::Image;
using laptimer::Rgba;

enum Preset { P_WATCH, P_DASH, P_SINGLE, P_RIMS, P_NUMBER, P_LIGHTS, P_LEADER };
enum Pattern { L_CHASE, L_TWINKLE, L_CYCLE, L_ALLON, L_RPM, L_PULSE };
enum Widget { W_LAP, W_LAST, W_PB, W_AVG, W_RPM, W_SPEED, W_GEAR, W_CLOCK, W_POS, W_GAP };

/// One channel's screen, from its [channel<n>] section.
struct Spec {
    Preset preset = P_WATCH;
    Widget widget = W_LAP;   // preset = single only
    int    cw = 0, ch = 0;   // canvas; 0 = the preset's own
    bool   mph = false;
    bool   glow = false;         // lit by itself, with a halo round it, in the game's light or not
    Rgba   bg{0, 0, 0, 255}, text{255, 255, 255, 255}, accent1{0, 255, 64, 255}, accent2{255, 176, 0, 255};
    Pattern pattern = L_CHASE;   // preset = lights and leader
    bool    patternSet = false;  // leader: steady unless the creator names a pattern
    bool    always = false;      // leader, `when = always`: lit on every bike (to check the part); else on the race leader's only
    std::vector<int> strings;    // bulbs per string, in chase order; empty = one string of every cell
    bool animated() const { return preset == P_RIMS || preset == P_NUMBER || preset == P_LIGHTS || preset == P_LEADER; }
    // lights: the template's own 512 x 256 pixels, so each bulb's cell lands where its UVs are
    int width() const { return preset == P_LIGHTS ? 512 : cw > 0 ? cw : preset == P_WATCH ? 232 : preset == P_NUMBER ? 512 : 256; }
    int height() const { return preset == P_LIGHTS ? 256 : ch > 0 ? ch : preset == P_WATCH || preset == P_NUMBER ? 256 : preset == P_LEADER ? 64 : 128; }
};

/// Is a screen to be drawn again at `now` (ms)? `nextAt` is kept per screen. Telemetry comes 50 times a second and a
/// face of pictures costs milliseconds to draw, so none is drawn on every frame of the game: 60 times a second, the
/// slow glow of rims and plates 30. Due times step from the last one: lateness doesn't add up.
inline bool Due(const Spec& s, uint64_t now, uint64_t* nextAt) {
    if (now < *nextAt) return false;
    const uint64_t next = *nextAt + (s.preset == P_RIMS || s.preset == P_NUMBER ? 33 : 16);
    *nextAt = next > now ? next : now;
    return true;
}

/// A screen on any texture: a section with a name of the creator's choosing.
struct Screen {
    std::string name;      // the section's
    std::string texture;   // the texture's own name in the model, if known
    Print print;           // its picture; worked out from `texture` when a hand-written section has none
    int triangles = 0;     // the part's, which tells flat textures apart
    std::string show = "lap";
    int  turn = 0;         // quarter turns clockwise
    bool mirror = false;
    bool units = false;    // has its own units, over a face's
    int  glow = -1;        // -1 unset: the face's own
    Spec spec;             // for what `show` draws itself, with the section's colours
};

struct Config {
    std::vector<Screen> screens;
    Spec spec[laptimer::kChannels + 1];   // index = channel
    bool on[laptimer::kChannels + 1] = {};  // has a [channel<n>] section: a screen without one is left alone
    bool update = true;   // [plugin] update = off: the rider keeps this animate.dlo as it is
    bool paints = true;   // [plugin] paints = off: animated paints stand still on their first frame
};

/// Frostn1/animate's latest release tag, "animate-v1.2.3": newer than the running version? Any other
/// tag (FrostMod's own vX.Y.Z among them) is never an Animate release.
inline bool NewerRelease(const std::string& tag, const char* running) {
    int a[3] = {}, b[3] = {};
    if (std::sscanf(tag.c_str(), "animate-v%d.%d.%d", &a[0], &a[1], &a[2]) != 3) return false;
    std::sscanf(running, "%d.%d.%d", &b[0], &b[1], &b[2]);
    return std::lexicographical_compare(b, b + 3, a, a + 3);
}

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

inline bool ParseWidget(const std::string& v, Widget* w) {
    static const char* names[] = {"lap", "last", "pb", "avg", "rpm", "speed", "gear", "clock", "pos", "gap"};
    for (int i = 0; i < 10; ++i)
        if (v == names[i]) return *w = Widget(i), true;
    return false;
}

/// One key of a screen: animate.ini's [channel<n>] and a pack's [pack] take the same ones.
inline bool SpecKey(Spec& s, const std::string& k, const std::string& v) {
    if (k == "preset") {
        if (v == "watch") s.preset = P_WATCH;
        else if (v == "dash") s.preset = P_DASH;
        else if (v == "single") s.preset = P_SINGLE;
        else if (v == "rims") s.preset = P_RIMS;
        else if (v == "number") s.preset = P_NUMBER;
        else if (v == "lights") s.preset = P_LIGHTS;
        else if (v == "leader") s.preset = P_LEADER;
        else return false;
        return true;
    }
    if (k == "pattern") {
        static const char* names[] = {"chase", "twinkle", "cycle", "allon", "rpm", "pulse"};
        if (v == "steady") return s.pattern = L_ALLON, s.patternSet = true;
        for (int i = 0; i < 6; ++i)
            if (v == names[i]) return s.pattern = Pattern(i), s.patternSet = true;
        return false;
    }
    if (k == "when") {
        s.always = v == "always";
        return v == "always" || v == "lead";
    }
    if (k == "strings") {
        bool ok = true;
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
        return ok;
    }
    if (k == "widget") return ParseWidget(v, &s.widget);
    if (k == "canvas") {
        const bool ok = std::sscanf(v.c_str(), "%dx%d", &s.cw, &s.ch) == 2 && s.cw >= 16 && s.ch >= 16 && s.cw <= 2048 && s.ch <= 2048;
        if (!ok) s.cw = s.ch = 0;
        return ok;
    }
    if (k == "units") {
        s.mph = v == "mph";
        return v == "kmh" || v == "mph";
    }
    if (k == "background") return ParseColour(v, &s.bg);
    if (k == "text") return ParseColour(v, &s.text);
    if (k == "accent1") return ParseColour(v, &s.accent1);
    if (k == "accent2") return ParseColour(v, &s.accent2);
    if (k == "glow") {
        s.glow = v == "on";
        return v == "on" || v == "off";
    }
    return false;
}

/// What `show` draws itself, into `s`; false when it names a face or a picture instead. tach, gear and
/// speed are faces in the download: this is what shows when the rider has deleted them.
inline bool Builtin(const std::string& show, Spec& s) {
    if (show == "lap") s.preset = P_WATCH;
    else if (show == "dash") s.preset = P_DASH;
    else if (show == "number") s.preset = P_NUMBER;
    else if (show == "tach") s.preset = P_SINGLE, s.widget = W_RPM;
    else if (show == "gear") s.preset = P_SINGLE, s.widget = W_GEAR;
    else if (show == "speed") s.preset = P_SINGLE, s.widget = W_SPEED;
    else if (show == "leader") s.preset = P_LEADER;
    else return false;
    return true;
}
/// The folder under packs\ of a face `show` names: the three with a word of their own, or the folder itself.
inline std::string FaceFolder(const std::string& show) {
    return show == "tach" ? "redline-tach" : show == "gear" ? "ignition-gear" : show == "speed" ? "hex-speed" : show;
}
inline std::string ShowWord(const std::string& folder) {
    return folder == "redline-tach" ? "tach" : folder == "ignition-gear" ? "gear" : folder == "hex-speed" ? "speed" : folder;
}
inline bool IsPicture(const std::string& show) {
    const std::string s = Lower(show), end = s.size() > 4 ? s.substr(s.size() - 4) : "";
    return (end == ".png" || end == ".gif") && show.find_first_of("\\/:") == std::string::npos;
}

/// Without the three bytes Notepad's "UTF-8 with BOM" puts before the first line: with them that line is no [section].
inline std::string NoBom(const std::string& text) { return text.compare(0, 3, "\xEF\xBB\xBF") ? text : text.substr(3); }

/// Calls `section(name, raw)` for each [name] (lower case, inside the brackets) and `key(k, v, raw)` for each
/// k = v under it; `;` starts a comment. Either returns false for a line it can't use, and that
/// line goes into `bad`, so a typo shows in the log instead of silently.
template <class S, class K>
inline void Lines(const std::string& file, std::string* bad, S section, K key) {
    const std::string text = NoBom(file);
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
        bool ok;
        const size_t eq = line.find('=');
        if (line[0] == '[' && line.back() == ']') ok = section(Lower(Trim(line.substr(1, line.size() - 2))), Trim(line.substr(1, line.size() - 2)));
        else ok = eq != std::string::npos &&
                  key(Lower(Trim(line.substr(0, eq))), Lower(Trim(line.substr(eq + 1))), Trim(line.substr(eq + 1)));
        if (!ok && bad) *bad += line + "\n";
    }
}

/// A screen's own keys; the rest are a Spec's.
inline bool ScreenKey(Screen& s, const std::string& k, const std::string& v, const std::string& raw) {
    if (k == "texture") return s.texture = raw, !raw.empty();
    if (k == "print") return ParsePrint(v, &s.print);
    if (k == "triangles") return (s.triangles = std::atoi(v.c_str())) > 0;
    if (k == "show") {
        s.show = IsPicture(raw) ? raw : v;
        Builtin(s.show, s.spec);
        return !v.empty() && v.find("..") == std::string::npos && v.find_first_of("\\/:") == std::string::npos;
    }
    if (k == "turn") {
        const int d = std::atoi(v.c_str());
        s.turn = (d / 90 % 4 + 4) % 4;
        return d % 90 == 0;
    }
    if (k == "mirror") return s.mirror = v == "on", v == "on" || v == "off";
    const bool ok = SpecKey(s.spec, k, v);
    if (ok && k == "units") s.units = true;
    if (ok && k == "glow") s.glow = v == "on";
    return ok;
}

/// The ini text: a section per screen, [channel1]..[channel8] for frost_custom templates, each with
/// preset/widget/canvas/units and colours, and [plugin], the rider's own settings.
inline Config Parse(const std::string& text, std::string* bad = nullptr) {
    Config c;
    int chn = 0;   // -1: an unknown section, kPlugin: [plugin], kScreen: the last of c.screens
    constexpr int kPlugin = laptimer::kChannels + 1, kScreen = kPlugin + 1;
    Lines(text, bad,
          [&](const std::string& s, const std::string& raw) {
              int n = 0;
              const bool channel = std::sscanf(s.c_str(), "channel%d", &n) == 1;
              chn = s == "plugin" ? kPlugin : !channel && !s.empty() ? kScreen : n >= 1 && n <= laptimer::kChannels ? n : -1;
              if (chn == kScreen) c.screens.emplace_back(), c.screens.back().name = raw;
              else if (chn > 0 && chn != kPlugin) c.on[chn] = true;
              return chn > 0;
          },
          [&](const std::string& k, const std::string& v, const std::string& raw) {
              if (chn == kScreen) return ScreenKey(c.screens.back(), k, v, raw);
              if (chn == kPlugin) {
                  if ((k != "update" && k != "paints") || (v != "on" && v != "off")) return false;
                  (k == "update" ? c.update : c.paints) = v == "on";
                  return true;
              }
              return chn > 0 && SpecKey(c.spec[chn], k, v);
          });
    for (size_t i = 0; i < c.screens.size();) {
        if (!c.screens[i].texture.empty() || c.screens[i].print.valid()) { ++i; continue; }
        if (bad) *bad += "[" + c.screens[i].name + "] has no texture\n";
        c.screens.erase(c.screens.begin() + i);
    }
    return c;
}

/// `s` as a section of animate.ini.
inline std::string SectionText(const Screen& s) {
    std::string t = "[" + s.name + "]\n";
    if (!s.texture.empty()) t += "texture = " + s.texture + "\n";
    t += "show = " + s.show + "\n";
    if (s.units) t += std::string("units = ") + (s.spec.mph ? "mph" : "kmh") + "\n";
    if (s.turn) t += "turn = " + std::to_string(s.turn * 90) + "\n";
    if (s.mirror) t += "mirror = on\n";
    if (s.glow >= 0) t += std::string("glow = ") + (s.glow ? "on" : "off") + "\n";
    if (s.print.valid()) t += "print = " + PrintText(s.print) + "\n";
    if (s.triangles) t += "triangles = " + std::to_string(s.triangles) + "\n";
    return t;
}

/// The ini with `s` in it: in place of the section of that name (keeping the keys the menu doesn't
/// set, such as colours), or after everything else. Other sections stay as they were written.
inline std::string WithScreen(const std::string& file, const Screen& s) {
    const std::string text = NoBom(file);
    std::string before, after, kept;
    int at = 0;   // 0 before the section, 1 in it, 2 past it
    for (size_t i = 0; i < text.size();) {
        size_t nl = text.find('\n', i);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(i, nl - i);
        i = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = Trim(line.substr(0, line.find(';')));
        if (!t.empty() && t[0] == '[' && t.back() == ']') {
            const bool own = Lower(Trim(t.substr(1, t.size() - 2))) == Lower(s.name);
            at = own && at == 0 ? 1 : at == 0 ? 0 : 2;
            if (own) continue;
        }
        if (at == 1) {
            const std::string k = Lower(Trim(t.substr(0, t.find('='))));
            static const char* ours[] = {"texture", "show", "units", "turn", "mirror", "glow", "print", "triangles", ""};
            bool set = false;
            for (const char* o : ours) set |= k == o;
            if (!set) kept += line + "\n";
            continue;
        }
        (at == 0 ? before : after) += line + "\n";
    }
    while (before.size() > 1 && before[before.size() - 1] == '\n' && before[before.size() - 2] == '\n') before.pop_back();
    return before + (before.empty() ? "" : "\n") + SectionText(s) + kept + (after.empty() ? "" : "\n") + after;
}

/// `src` as the screen's UVs need it: mirrored left to right first, then turned clockwise.
inline void Turned(const Image& src, int quarters, bool mirror, Image& dst) {
    const int W = src.w, H = src.h;
    dst.init(quarters & 1 ? H : W, quarters & 1 ? W : H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const int mx = mirror ? W - 1 - x : x;
            const int dx = quarters == 0 ? mx : quarters == 1 ? H - 1 - y : quarters == 2 ? W - 1 - mx : y;
            const int dy = quarters == 0 ? y : quarters == 1 ? mx : quarters == 2 ? H - 1 - y : W - 1 - mx;
            std::memcpy(&dst.px[(size_t(dy) * dst.w + dx) * 4], &src.px[(size_t(y) * W + x) * 4], 4);
        }
}

/// Everything a screen can show; -1 / 0 where the game has not said yet.
struct Values {
    double live = -1, last = -1, pb = -1, avg = -1;   // seconds
    int    rpm = 0, gear = 0, redline = 0, shift = 0;
    float  speed = -1;                                // m/s
    double t = 0;                                     // seconds, drives the livery animations
    double shiftAt = -1e9;                            // t of the last gear change
    double chase = 0;                                 // lights, rpm pattern: how far the chase has run, in bulbs (faster with revs)
    std::string number;                               // the rider's race number, from the profile
    int    hour = -1, minute = -1;
    int    pos = 0, of = 0;                           // place in the race classification; 0 = none yet
    double gap = -1;                                  // seconds behind the leader, or, leading, ahead of P2; -1 = none
    int    gapLaps = 0;                               // whole laps behind the leader (leading: P2's laps behind us)
    bool   leader = false;                            // leading a race (race 1 or race 2) right now
    bool   lit = false;                               // preset = leader: draw the light on (the plugin decides per bike)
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
/// "+1.4" behind the leader, "-1.4" ahead of P2 when leading, "+1L" a lap or more down; "-" for none.
inline std::string Gap(const Values& v) {
    const char sign = v.leader ? '-' : '+';
    if (v.gapLaps > 0) return std::string(1, sign) + std::to_string(v.gapLaps) + "L";
    if (v.gap < 0) return "-";
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%c%.1f", sign, v.gap);
    return buf;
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
    const int pad = im.w / 12;   // watch screens have rounded corners: keep the digits off them
    if (tag) {
        const int k = h / 28 + 1, th = 9 * k;
        im.fill(pad, top + k, pad + (laptimer::TextCols(tag) + 2) * k, top + k + th, c);
        laptimer::Text(im, tag, pad + k, top + 2 * k, k, bg);
        top += th + 4 * k, h -= th + 4 * k;   // a clear gap: touching the digits, the tag reads as one of them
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
        case W_POS: return "POS";
        case W_GAP: return "GAP";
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
        case W_POS: return laptimer::Position(v.pos, v.of);
        case W_GAP: return Gap(v);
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
        {.24f, 0, .42f, 0, .42f, 1, -1},
        {0, 0, .6f, 0, .6f, .5f, 0, .5f, 0, 1, .6f, 1, -1},
        {0, 0, .6f, 0, .6f, .5f, .12f, .5f, .6f, .5f, .6f, 1, 0, 1, -1},
        {0, 0, 0, .62f, .6f, .62f, .45f, .62f, .45f, 0, .45f, 1, -1},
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
    const double sx = 1.2, gap = 0.32, adv = 0.6 * sx + gap, total = num.size() * adv - gap;   // wide, tightly set digits
    const double dh = std::fmin(h * size, w * 0.9 / (total + 0.15)), x0 = (w - total * dh) / 2, y0 = (h - dh) / 2;
    for (size_t i = 0; i < num.size(); ++i) {
        const float* p = DigitStrokes(num[i]);
        for (int j = 0; p && p[j + 2] >= 0; j += 2) {
            segs.push_back({x0 + (i * adv + p[j] * sx) * dh, y0 + p[j + 1] * dh, x0 + (i * adv + p[j + 2] * sx) * dh, y0 + p[j + 3] * dh});
        }
    }
    f.assign(size_t(w) * h, 1e9f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double best = 1e18;
            for (const Seg& s : segs) {
                // In the segment's own frame, with an L4 norm: square caps and corners, slightly rounded,
                // the blocky style of the game's own plate numbers
                const double dx = s.x1 - s.x0, dy = s.y1 - s.y0, len = std::sqrt(dx * dx + dy * dy);
                const double px = x + 0.5 - s.x0, py = y + 0.5 - s.y0, u = (px * dx + py * dy) / len, v = (px * dy - py * dx) / len;
                const double au = std::fmax(0.0, std::fmax(-u, u - len)), av = std::fabs(v);
                best = std::fmin(best, au * au * au * au + av * av * av * av);
            }
            f[size_t(y) * w + x] = float(std::sqrt(std::sqrt(best)) / dh);
        }
    return f;
}

/// The rider's number on each plate: three cells side by side, front plate, left, right. The digits
/// fill with the rpm like a tank, a slow wave on the surface, accent1 turning accent2 at the redline; a
/// soft outline breathes round them, and a gear change lifts them toward white. Low-key on purpose:
/// the accents are muted and dimmed, the motion slow.
inline void Number(Image& im, const Spec& s, const Values& v) {
    if (v.number.empty()) return;   // none in the profile: DigitField's sizes come out negative and fill the plate
    const int W = im.w, H = im.h, cw = W / 3;
    const double kPi = 3.14159265358979, kStroke = 0.12;
    const double rev = Clamp01(v.redline > 0 ? double(v.rpm) / v.redline : 0), level = 0.12 + 0.88 * rev;
    const double flash = 0.5 * std::exp(-(v.t - v.shiftAt) * 2.5) * (v.t >= v.shiftAt), breathe = 0.85 + 0.15 * std::sin(2 * kPi * 0.3 * v.t);
    auto calm = [](Rgba c) {   // half way to its own grey, then 80% as bright
        const int g = (c.r * 30 + c.g * 59 + c.b * 11) / 100;
        return Mix(Rgba{0, 0, 0, 255}, Mix(Rgba{uint8_t(g), uint8_t(g), uint8_t(g), 255}, c, 0.5), 0.8);
    };
    const Rgba liquid = calm(Mix(s.accent1, s.accent2, rev * rev)), edge = calm(s.accent1);
    const Rgba empty = Mix(s.bg, s.text, 0.4);   // the digits above the surface stay readable at idle (the lobby)
    const std::vector<float>& f = DigitField(v.number, cw, H, 0.62);
    for (int cell = 0; cell < 3; ++cell)
        for (int y = 0; y < H; ++y) {
            uint8_t* p = &im.px[(size_t(y) * W + cell * cw) * 4];
            for (int x = 0; x < cw; ++x, p += 4) {
                const double d = f[size_t(y) * cw + x];
                if (d > kStroke + 0.25) continue;
                // the digits span 0.19..0.81 of the height: the surface rises through them with the rpm
                const double surface = 0.81 - 0.62 * level + 0.015 * std::sin(2 * kPi * (x * 1.6 / cw - 0.4 * v.t));
                const double in = Clamp01((kStroke - d) * 60.0);   // ~1 px soft edge
                const double depth = (y + 0.5) / H - surface;
                Rgba body = depth < 0 ? empty : depth < 0.015 ? Mix(liquid, s.text, 0.5) : liquid;   // a lit meniscus
                body = Mix(body, Rgba{255, 255, 255, 255}, flash);
                const double glow = (d > kStroke ? std::exp(-(d - kStroke) / 0.05) : 1) * breathe;
                const Rgba gc = Mix(s.bg, edge, Clamp01(0.6 * glow + flash * glow));
                const Rgba o = Mix(gc, body, in);
                p[0] = o.r, p[1] = o.g, p[2] = o.b, p[3] = 255;
            }
        }
}

// ---- lights: bulb strings UV'd one bulb per cell of the frost_custom template ----
// The cells are 16 x 16 template pixels, 32 across and 14 down between the template's 16-pixel
// bands. The bulbs take cells left to right, row after row, one string straight after another.
constexpr int kCell = 16, kCols = 32, kRows = 14, kTop = 16;

/// Red, green, blue, amber along each string, as on a C9 string: full channels, the brightest the
/// lit texture can show.
constexpr Rgba kBulb[4] = {{255, 20, 10, 255}, {30, 255, 20, 255}, {30, 60, 255, 255}, {255, 110, 0, 255}};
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
        case L_TWINKLE: {  // lit, each bulb going out for about a quarter of its own slow rhythm
            const uint32_t h = Hash(uint32_t(g) + 1);
            const double period = 1.2 + (h >> 8) % 200 / 100.0, phase = (h >> 16) % 1000 / 1000.0;
            const double dip = std::sin(6.283185307 * (v.t / period + phase));
            return 1.0f - (1.0f - kUnlit) * float(std::pow(dip > 0 ? dip : 0, 2));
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

// ---- leader: the race leader's light, an LED band like SMX's on the fork tubes under the plate ----
// The real ones (SuperMotocross, since 2023) are an LED strip in a clear rubber sleeve tied round each
// fork tube, lit only on the leader's bike, switched by the timing loops. The canvas is the band, u along
// it: one even line of light, palest along the middle. Unlit it is dark lens with a trace of its colour.

/// How lit the band is at `x` (0..1 along it) at time `t`: steady, pulse, or chase.
inline double LeaderLevel(const Spec& s, double t, double x) {
    switch (s.patternSet ? s.pattern : L_ALLON) {
        case L_PULSE: return 0.45 + 0.55 * (0.5 + 0.5 * std::sin(6.283185307 * 1.2 * t));   // 1.2 beats a second
        case L_CHASE: {   // a bright run sweeping along the band once a second, the rest glowing low
            const double d = Frac(x - t), w = 0.3;
            return d < w ? 0.35 + 0.65 * std::sin(3.14159265 * d / w) : 0.35;
        }
        default: return 1.0;
    }
}

inline void Leader(Image& im, const Spec& s, const Values& v) {
    const int W = im.w, H = im.h;
    const Rgba c = s.accent1, off = Mix(Rgba{16, 16, 18, 255}, c, 0.1);
    for (int x = 0; x < W; ++x) {
        const double lv = v.lit ? LeaderLevel(s, v.t, (x + 0.5) / W) : 0;
        for (int y = 0; y < H; ++y) {
            const double a = (y + 0.5) / H - 0.5, core = std::exp(-(a * a) / (0.26 * 0.26));
            const uint8_t hot = uint8_t(200 * core);   // the middle burns out to a pale shade of the colour, not to cyan
            const Rgba p = Mix(off, Rgba{(std::max)(c.r, hot), (std::max)(c.g, hot), (std::max)(c.b, hot), 255}, lv);
            uint8_t* q = &im.px[(size_t(y) * W + x) * 4];
            q[0] = p.r, q[1] = p.g, q[2] = p.b, q[3] = 255;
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
            Row(im, H * 4 / 100, H * 32 / 100, Tenths(v.live), s.text, nullptr, s.bg);
            Row(im, H * 36 / 100, H * 30 / 100, Tenths(v.pb), s.accent1, "PB", s.bg);
            Row(im, H * 66 / 100, H * 30 / 100, Tenths(v.avg), s.accent2, "AVG", s.bg);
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
        case P_LIGHTS: Lights(im, s, v); break;
        case P_LEADER: Leader(im, s, v); break;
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

// ---- animation packs: a seller's screen, from plugins\animate\packs\<folder>\pack.ini ----

enum LayerKind { L_IMAGE, L_FRAMES, L_TEXT, L_BAR };
enum Drive { D_TIME, D_RPM, D_SPEED, D_GEAR };

/// One [image] / [frames] / [text] / [bar] section; drawn in file order. Box in percent of the canvas.
struct Layer {
    LayerKind kind = L_IMAGE;
    int       x = 0, y = 0, w = 100, h = 100;
    std::string file;                        // image, frames: a png in the pack's folder
    Image     pic;                           // the png, loaded by the plugin
    int       cols = 1, rows = 1, count = 0;  // frames: the sheet, left to right then down
    Drive     drive = D_TIME;
    double    fps = 10, min = 0, max = 0;    // max 0: the bike's limiter (rpm), 150 (speed)
    bool      shows = false;                 // text: a live value (show =) rather than a label
    Widget    show = W_LAP;                  // text: lap..clock; bar: rpm or speed
    std::string label;
    int       align = 0;                     // text: -1 left, 0 centre, 1 right
    Rgba      color{255, 255, 255, 255}, back{48, 48, 48, 255}, shift{0, 0, 0, 0};
};

struct Pack {
    std::string name, author, bike = "*", folder;
    bool        channel[laptimer::kChannels + 1] = {};
    Spec        spec;                        // canvas, background, units; the whole screen if no layers
    std::vector<Layer> layers;
    bool fits(const std::string& b, int ch) const {
        return ch >= 1 && ch <= laptimer::kChannels && channel[ch] && (bike == "*" || Lower(bike) == Lower(b));
    }
};

/// pack.ini. A pack with no [pack] channel can't be shown anywhere: `bad` says so and the caller
/// skips it.
inline Pack ParsePack(const std::string& text, std::string* bad = nullptr) {
    Pack p;
    Layer* l = nullptr;
    bool inPack = false;
    auto num = [](const std::string& v, double* out) {
        char* end = nullptr;
        *out = std::strtod(v.c_str(), &end);
        return end != v.c_str() && !*end;
    };
    auto pct = [&](const std::string& v, int* out) {
        double d;
        if (!num(v, &d) || d < 0 || d > 100) return false;
        return *out = int(d + 0.5), true;
    };
    Lines(text, bad,
          [&](const std::string& s, const std::string&) {
              inPack = s == "pack", l = nullptr;
              if (inPack) return true;
              const std::string kind = s.substr(0, s.find(' '));
              Layer n;
              if (kind == "image") n.kind = L_IMAGE;
              else if (kind == "frames") n.kind = L_FRAMES;
              else if (kind == "text") n.kind = L_TEXT;
              else if (kind == "bar") n.kind = L_BAR, n.show = W_RPM;
              else return false;
              p.layers.push_back(n);
              l = &p.layers.back();
              return true;
          },
          [&](const std::string& k, const std::string& v, const std::string& raw) {
              double d;
              if (inPack) {
                  if (k == "name") return p.name = raw, true;
                  if (k == "author") return p.author = raw, true;
                  if (k == "bike") return p.bike = raw.empty() ? "*" : raw, true;
                  if (k == "channel") {
                      bool any = false;
                      for (size_t at = 0; at < v.size();) {
                          char* end = nullptr;
                          const long n = std::strtol(v.c_str() + at, &end, 10);
                          if (end == v.c_str() + at || n < 1 || n > laptimer::kChannels) return false;
                          p.channel[n] = any = true;
                          at = size_t(end - v.c_str());
                          while (at < v.size() && (v[at] == ',' || v[at] == ' ')) ++at;
                      }
                      return any;
                  }
                  return SpecKey(p.spec, k, v);
              }
              if (!l) return false;
              if (k == "x") return pct(v, &l->x);
              if (k == "y") return pct(v, &l->y);
              if (k == "w") return pct(v, &l->w);
              if (k == "h") return pct(v, &l->h);
              if (k == "file" && (l->kind == L_IMAGE || l->kind == L_FRAMES))
                  return l->file = raw, !raw.empty() && raw.find("..") == std::string::npos;
              if (k == "color") return ParseColour(v, &l->color);
              if (l->kind == L_FRAMES) {
                  if (k == "cols") return num(v, &d) && d >= 1 && d <= 256 && (l->cols = int(d), true);
                  if (k == "rows") return num(v, &d) && d >= 1 && d <= 256 && (l->rows = int(d), true);
                  if (k == "count") return num(v, &d) && d >= 1 && (l->count = int(d), true);
                  if (k == "fps") return num(v, &d) && d > 0 && d <= 120 && (l->fps = d, true);
                  if (k == "min") return num(v, &l->min);
                  if (k == "max") return num(v, &l->max);
                  if (k == "drive") {
                      if (v == "time") l->drive = D_TIME;
                      else if (v == "rpm") l->drive = D_RPM;
                      else if (v == "speed") l->drive = D_SPEED;
                      else if (v == "gear") l->drive = D_GEAR;
                      else return false;
                      return true;
                  }
              }
              if (l->kind == L_TEXT) {
                  if (k == "show") return l->shows = ParseWidget(v, &l->show);
                  if (k == "label") return l->label = raw, true;
                  if (k == "align") return l->align = v == "left" ? -1 : v == "right" ? 1 : 0, v == "left" || v == "right" || v == "center";
              }
              if (l->kind == L_BAR) {
                  if (k == "show") return ParseWidget(v, &l->show) && (l->show == W_RPM || l->show == W_SPEED);
                  if (k == "back") return ParseColour(v, &l->back);
                  if (k == "shift") return ParseColour(v, &l->shift);
                  if (k == "max") return num(v, &l->max);
              }
              return false;
          });
    bool any = false;
    for (int ch = 1; ch <= laptimer::kChannels; ++ch) any |= p.channel[ch];
    if (!any && bad) *bad += "[pack] has no channel\n";
    for (const Layer& x : p.layers)
        if ((x.kind == L_IMAGE || x.kind == L_FRAMES) && x.file.empty() && bad) *bad += "an [image] or [frames] has no file\n";
    return p;
}

/// `src`'s cell (sx, sy, sw, sh) over (dx, dy, dw, dh) of `dst`, nearest pixel, blended by its alpha.
inline void Blit(Image& dst, const Image& src, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    for (int y = dy < 0 ? 0 : dy; y < dy + dh && y < dst.h; ++y) {
        const int syy = sy + (y - dy) * sh / dh;
        if (syy < 0 || syy >= src.h) continue;
        for (int x = dx < 0 ? 0 : dx; x < dx + dw && x < dst.w; ++x) {
            const int sxx = sx + (x - dx) * sw / dw;
            if (sxx < 0 || sxx >= src.w) continue;
            const uint8_t* s = &src.px[(size_t(syy) * src.w + sxx) * 4];
            uint8_t* d = &dst.px[(size_t(y) * dst.w + x) * 4];
            const int a = s[3];
            for (int c = 0; c < 3; ++c) d[c] = uint8_t((s[c] * a + d[c] * (255 - a)) / 255);
            d[3] = 255;
        }
    }
}

/// Which cell of a [frames] sheet shows now: `t` is seconds since the screen came up.
inline int FrameIndex(const Layer& l, const Values& v, bool mph, double t) {
    const int n = l.count > 0 && l.count <= l.cols * l.rows ? l.count : l.cols * l.rows;
    if (n <= 1) return 0;
    if (l.drive == D_TIME) return int(t * l.fps) % n;
    if (l.drive == D_GEAR) return v.gear < 0 ? 0 : v.gear >= n ? n - 1 : v.gear;
    const double val = l.drive == D_RPM ? v.rpm : v.speed < 0 ? 0 : v.speed * (mph ? 2.23694 : 3.6);
    const double hi = l.max > l.min ? l.max : l.drive == D_RPM ? (v.redline > 0 ? v.redline : 15000) : 150;
    double f = (val - l.min) / (hi - l.min);
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    return int(f * (n - 1) + 0.5);
}

/// A pack's screen at its canvas size, row 0 = top. Without layers it is the built-in `preset`.
/// `units`: 0 km/h, 1 mph, -1 the pack's own.
inline void DrawPack(Image& im, const Pack& p, const Values& v, double t, int units = -1) {
    const bool mph = units < 0 ? p.spec.mph : units == 1;
    if (p.layers.empty()) {
        Spec s = p.spec;
        s.mph = mph;
        return Draw(im, s, v);
    }
    const int W = p.spec.width(), H = p.spec.height();
    im.init(W, H);
    im.fill(0, 0, W, H, p.spec.bg);
    for (const Layer& l : p.layers) {
        const int x = W * l.x / 100, y = H * l.y / 100, w = W * l.w / 100, h = H * l.h / 100;
        switch (l.kind) {
            case L_IMAGE:
                Blit(im, l.pic, 0, 0, l.pic.w, l.pic.h, x, y, w, h);
                break;
            case L_FRAMES: {
                const int i = FrameIndex(l, v, mph, t), cw = l.pic.w / l.cols, chh = l.pic.h / l.rows;
                Blit(im, l.pic, (i % l.cols) * cw, (i / l.cols) * chh, cw, chh, x, y, w, h);
                break;
            }
            case L_TEXT: {
                const std::string s = l.shows ? Value(l.show, v, mph) : l.label;
                const int k = laptimer::FitScale(s, w, h), tw = laptimer::TextCols(s) * k;
                laptimer::Text(im, s, l.align < 0 ? x : l.align > 0 ? x + w - tw : x + (w - tw) / 2, y + (h - 7 * k) / 2, k, l.color);
                break;
            }
            case L_BAR: {   // fills along its long side: left to right, or bottom up when taller than wide
                const double val = l.show == W_RPM ? v.rpm : v.speed < 0 ? 0 : v.speed * (mph ? 2.23694 : 3.6);
                const double hi = l.max > 0 ? l.max : l.show == W_RPM ? (v.redline > 0 ? v.redline : 15000) : 150;
                double f = val / hi;
                f = f < 0 ? 0 : f > 1 ? 1 : f;
                const bool past = l.shift.a && l.show == W_RPM && v.shift > 0 && v.rpm >= v.shift;
                im.fill(x, y, x + w, y + h, l.back);
                if (h > w) im.fill(x, y + h - int(f * h), x + w, y + h, past ? l.shift : l.color);
                else im.fill(x, y, x + int(f * w), y + h, past ? l.shift : l.color);
                break;
            }
        }
    }
}

// ---- the race: who leads, and which drawn light is whose ----

/// A leader light's glow `dist` metres from the camera: the part itself, swollen along its normals by `shell`
/// metres and drawn at `gain`, each shell fading out to its edge. Kept under 1.5 cm, so a thin ring round the
/// fork leg stays a ring: a wider glow made it a ball. Past 2.5 m it grows a little, or it is under a pixel tall.
struct LeaderGlow { float shell[4], gain[4]; };
inline LeaderGlow GlowOfLeader(float dist) {
    const float grow = (std::min)((std::max)(1.0f, dist / 2.5f), 1.6f);
    return {{0.002f * grow, 0.004f * grow, 0.0065f * grow, 0.009f * grow}, {0.8f, 0.5f, 0.3f, 0.18f}};
}

constexpr float kGlowFront = 0.004f;   // metres: enough for the glow to lie on the fork leg round the strip

// ---- the glow's shader ----
// halo = (direction, radius in m). The shifted copies keep the part's own depth, so whatever is in front of it covers them.
// shell (m) instead swells the part along its normals and pulls it towards the eye by twice that,
// so a bulb's light spills over the plastic it lies on; rim (to the power soft) fades the shell out at its edges.
// front (m), for a leader light: the shell is as deep as the part itself, only this much nearer. At its own depth a
// shell stood up to 2.7 cm in front of the strip, and showed on a fender that covers the strip.
inline const char* const kGlowVs =
        "uniform vec3 halo;\n"
        "uniform float shell, front;\n"
        "varying vec3 normal, view;\n"
        "void main() {\n"
        "    vec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
        "    vec3 n = normalize(gl_NormalMatrix * gl_Normal);\n"
        "    eye.xyz += n * shell - normalize(eye.xyz) * shell * 2.0;\n"
        "    gl_Position = shell > 0.0 ? gl_ProjectionMatrix * eye : ftransform();\n"
        "    if (front > 0.0) {\n"
        "        vec4 own = gl_ModelViewMatrix * gl_Vertex;\n"
        "        own.xyz -= normalize(own.xyz) * front;\n"
        "        own = gl_ProjectionMatrix * own;\n"
        "        gl_Position.z = own.z / own.w * gl_Position.w;\n"
        "    }\n"
        "    gl_Position.xy += halo.xy * halo.z * vec2(gl_ProjectionMatrix[0][0], gl_ProjectionMatrix[1][1]);\n"
        "    normal = n, view = eye.xyz;\n"
        "    gl_TexCoord[0] = gl_MultiTexCoord0;\n"
        "}\n";
// squared and times the saturation: the dark background and grey or white paint stay unlit,
// only the coloured light glows
inline const char* const kGlowFs =
        "uniform sampler2D tex;\n"
        "uniform float gain, lod, tint, shell, soft;\n"
        "varying vec3 normal, view;\n"
        "void main() {\n"
        "    if (tint > 0.0) { gl_FragColor = vec4(0.13, 0.78, 1.0, tint); return; }\n"
        "    vec3 c = texture2D(tex, gl_TexCoord[0].st, lod).rgb;\n"
        "    float rim = shell > 0.0 ? pow(abs(dot(normalize(normal), normalize(view))), soft) : 1.0;\n"
        "    float s = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));\n"
        "    gl_FragColor = vec4(c * c * s * gain * rim, 1.0);\n"
        "}\n";

inline bool IsRace(int session) { return session == 6 || session == 7; }   // race 1, race 2 (sessionlog.h)

struct V3 { float x = 0, y = 0, z = 0; };
inline float Dist(V3 a, V3 b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

/// What the game says about the race: the classification in order and where everyone is.
struct Race {
    int session = -1, state = 0;
    std::vector<int> order;        // race numbers, P1 first
    std::vector<int> gapMs, gapLaps;   // per entry of `order`: behind the leader
    struct Pos { int num; V3 at; float tp = -1; float yaw = kNoYaw; };   // tp: 0..1 along the centreline, -1 unknown; yaw: degrees from north
    static constexpr float kNoYaw = -1000.0f;
    std::vector<Pos> where;        // RaceTrackPosition, metres
    int me = -1;                   // our race number: the entry at our telemetry position
    int leader() const { return IsRace(session) && !order.empty() ? order[0] : -1; }
    const V3* at(int num) const {
        for (const Pos& p : where)
            if (p.num == num) return &p.at;
        return nullptr;
    }
    const Pos* pos(int num) const {
        for (const Pos& p : where)
            if (p.num == num) return &p;
        return nullptr;
    }
    float trackPos(int num) const {
        for (const Pos& p : where)
            if (p.num == num) return p.tp;
        return -1;
    }
};

/// Which race number is ours. Another rider must never be taken for us: a client whose own rider
/// is missing from RaceTrackPosition, with another rider 1.1 m away on the gate, took that rider's
/// number when "us" was the nearest listed rider within 3 m.
///  1. The game names our rider (EventInit) and every entry (RaceAddEntry): exactly one entry of
///     our name is sure, and nothing overrides it.
///  2. Else a position match: one RaceTrackPosition entry within kNear of our telemetry position
///     (plus what we rode since the last pass: the two can be a sample apart), every other entry at
///     least kApart further (two bikes' centres are never that close side by side), the same entry all the way through kHold metres
///     of our own riding. A break starts the count again.
///  3. Unsure: the last sure number stays (-1 if there never was one).
/// The profile's race_number is not used: the server renumbers a rider whose number is taken.
struct WhoAmI {
    static constexpr float kNear = 0.4f, kApart = 0.6f, kHold = 15.0f;
    enum How { NONE, NAME, PLACE };
    std::string name;                                 // our rider's name, as EventInit gives it
    std::vector<std::pair<int, std::string>> entries; // RaceAddEntry: number, name
    int me = -1;
    How how = NONE;
    int cand = -1;                                    // the position match being held
    float held = 0;                                   // metres we rode with it holding
    V3 last;
    bool lastOk = false;

    static std::string Key(const std::string& s) {    // names compared trimmed, case-blind
        size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
        std::string k = a == std::string::npos ? "" : s.substr(a, b - a + 1);
        for (char& c : k) c = char(std::tolower((unsigned char)c));
        return k;
    }
    void byName() {
        if (Key(name).empty()) return;
        int found = -1, n = 0;
        for (const auto& e : entries)
            if (Key(e.second) == Key(name)) found = e.first, ++n;
        if (n == 1) me = found, how = NAME;
        else if (how == NAME) me = -1, how = NONE;   // our name gone or doubled: that number may be someone else's
    }
    void event(const std::string& riderName) { name = riderName, cand = -1, held = 0, lastOk = false; byName(); }
    void clear() { entries.clear(), me = -1, how = NONE, cand = -1, held = 0, lastOk = false; }
    void add(int num, const std::string& who) {
        for (auto& e : entries)
            if (e.first == num) { e.second = who; byName(); return; }
        entries.push_back({num, who});
        byName();
    }
    void remove(int num) {
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const std::pair<int, std::string>& e) { return e.first == num; }), entries.end());
        byName();
    }
    /// One RaceTrackPosition pass with our telemetry position. Returns true when `me` changed.
    bool sample(const std::vector<Race::Pos>& where, V3 ours) {
        const int was = me;
        if (how == NAME) return false;
        float d1 = 1e9f, d2 = 1e9f;
        int n1 = -1;
        for (const Race::Pos& p : where) {
            const float d = Dist(p.at, ours);
            if (d < d1) d2 = d1, d1 = d, n1 = p.num;
            else if (d < d2) d2 = d;
        }
        const float step = lastOk ? Dist(ours, last) : 0;
        last = ours, lastOk = true;
        const int c = d1 <= kNear + (std::min)(step, 1.0f) && d2 - d1 >= kApart ? n1 : -1;
        if (c < 0 || c != cand) { cand = c, held = 0; return false; }
        if (step < 5.0f) held += step;   // a jump (a reset to the pit) is not riding
        if (held >= kHold && me != cand) me = cand, how = PLACE;
        return me != was;
    }
};

/// Our place, the gap, and whether we lead, into `v`.
inline void Standing(const Race& r, Values& v) {
    v.pos = v.of = 0, v.gap = -1, v.gapLaps = 0, v.leader = false;
    if (r.me < 0) return;
    for (size_t i = 0; i < r.order.size(); ++i) {
        if (r.order[i] != r.me) continue;
        v.pos = int(i) + 1, v.of = int(r.order.size());
        v.leader = i == 0 && IsRace(r.session);
        const size_t g = i == 0 ? 1 : i;   // leading: how far P2 is behind us
        if (g < r.order.size() && g < r.gapMs.size()) {
            v.gapLaps = g < r.gapLaps.size() ? r.gapLaps[g] : 0;
            v.gap = r.gapMs[g] >= 0 ? r.gapMs[g] / 1000.0 : -1;
        }
        return;
    }
}

/// The lights of `eye` round the anchor light `a`, taken to be rider `anchor`: each other light
/// goes to the one rider whose distance from the anchor rider matches its distance from the anchor
/// light (-1 when none or several do). Returns how many found a rider; `err` sums their misses.
inline int MatchAround(const std::vector<V3>& eye, size_t a, const Race& r, int anchor, std::vector<int>& who, float* err) {
    const V3* at = r.at(anchor);
    who.assign(eye.size(), -1);
    *err = 0;
    if (!at) return 0;
    int found = 0;
    for (size_t k = 0; k < eye.size(); ++k) {
        const float d = Dist(eye[k], eye[a]);
        if (d < 0.3f) { who[k] = anchor; continue; }   // the anchor's light again (another pass)
        const float tol = (std::max)(1.5f, 0.08f * d);
        int best = -1, hits = 0;
        float bestErr = tol;
        for (const Race::Pos& p : r.where) {
            if (p.num == anchor) continue;
            const float e = std::fabs(Dist(p.at, *at) - d);
            if (e < tol) ++hits;
            if (e < bestErr) bestErr = e, best = p.num;
        }
        if (hits != 1) continue;
        // The follow and chase cameras look along the anchor rider's way: a light further down the
        // view (more -z) is a rider ahead on the track. A rider who is ahead but drawn behind, or the
        // other way round, costs as much as a miss (a pair of riders is the same distance apart
        // either way round; this tells them apart).
        const float tpA = r.trackPos(anchor), tpB = r.trackPos(best);
        if (tpA >= 0 && tpB >= 0 && std::fabs(eye[k].z - eye[a].z) > 3.0f) {
            float dt = tpB - tpA;
            dt -= std::floor(dt + 0.5f);   // round the lap: -0.5..0.5
            if (std::fabs(dt) > 0.003f && (dt > 0) != (eye[k].z < eye[a].z)) { *err += tol; continue; }
        }
        who[k] = best, *err += bestErr, ++found;
    }
    return found;
}

/// Onboard, our own band in view under 1 m (`a`): each light by WHERE it is from ours, not only how far.
/// Distance alone can't tell a gate apart: the middle of three riders 1.15 m apart has one at 1.15 m on
/// each side, and with a 1.5 m tolerance the rider next to the edge one fits both neighbours.
///  - Our band sits on our fork, straight ahead of our head: its place in the camera's space is the way the
///    bike faces on screen, the head turned to look left, right or back too (the band is drawn then as well).
///  - Our yaw (RaceTrackPosition, degrees from north) turns each rider's offset from us into that frame. The
///    game's world is left-handed: facing +X (yaw 90) the rider at lower Z is on the right (seen in game).
///  - Each light costs, against each rider, the miss in distance plus the miss in direction (as an arc at
///    most kArc metres out: the direction is only known to some degrees). Lights go to riders one to one,
///    the closest fit first. A light stays dark when no rider fits within reach, or when its second-best
///    rider fits less than kSure worse: a wrong bike lit is worse than a dark one.
/// Returns false, leaving `who` as it was, when it can't be used: no yaw for us, or our band so close
/// below the head that it gives no direction.
/// The core: lights against riders, given the bike's forward on screen (fx, fy: x right, y ahead of the
/// camera) and the screen origin `o` the offsets are taken from: our own band, or (`fromHead`) the camera
/// on our head, 0.35 m behind where the bands sit on their bikes. Fills `who`; returns how many lights
/// were named and their summed cost.
struct PlaceFit { int named = 0; float cost = 0; };
inline PlaceFit FitByPlace(const std::vector<V3>& eye, V3 o, bool fromHead, float fx, float fy, const Race& r, const Race::Pos& me, std::vector<int>& who, float arc = 4.0f) {
    constexpr float kSure = 0.45f, kPi = 3.14159265f, kHeadToBand = 0.35f, kHeadUp = 0.45f;
    const float rx = fy, ry = -fx;   // the bike's right on screen
    const float h = me.yaw * kPi / 180.0f, sh = std::sin(h), ch = std::cos(h);
    static std::vector<float> px, py, pd;   // each rider's offset on screen; kept: no allocation per frame (static: the render thread only; a DLL locked to a rider has no TLS)
    static std::vector<int> num;
    static std::vector<char> taken, done;
    const size_t n = r.where.size(), m = eye.size();
    px.resize(n), py.resize(n), pd.resize(n), num.resize(n), taken.assign(n, 0);
    for (size_t j = 0; j < n; ++j) {
        const V3 d{r.where[j].at.x - me.at.x, r.where[j].at.y - me.at.y, r.where[j].at.z - me.at.z};
        const float fwd = d.x * sh + d.z * ch + (fromHead ? kHeadToBand : 0.0f), right = d.x * ch - d.z * sh;
        px[j] = fwd * fx + right * rx, py[j] = fwd * fy + right * ry;
        // the distance is taken in space, height and all: a view tilted down shortens the depth on screen (36 m for
        // 40 at 28 degrees), and only the whole distance is the same in the camera's space as in the world
        const float up = d.y - (fromHead ? kHeadUp : 0.0f);
        pd[j] = std::sqrt(fwd * fwd + right * right + up * up), num[j] = r.where[j].num;
        taken[j] = r.where[j].num == me.num;
    }
    who.assign(m, -1);
    done.assign(m, 0);
    if (!fromHead)
        for (size_t k = 0; k < m; ++k)
            if (Dist(eye[k], o) < 0.3f) who[k] = me.num, done[k] = 1;   // our own band (another pass)
    auto cost = [&](size_t k, size_t j) {
        const float dx = eye[k].x - o.x, dy = -(eye[k].z - o.z);
        const float d = Dist(eye[k], o);
        const float turn = std::fabs(std::atan2(dx * py[j] - dy * px[j], dx * px[j] + dy * py[j]));   // angle between the two
        return std::fabs(d - pd[j]) + turn * (std::min)((std::min)(d, pd[j]), arc);   // a turn counts as the way along the arc, up to `arc` m out
    };
    PlaceFit fit;
    for (;;) {   // the closest fit left first
        float best = 1e9f;
        size_t bk = m, bj = n;
        for (size_t k = 0; k < m; ++k) {
            if (done[k]) continue;
            for (size_t j = 0; j < n; ++j)
                if (!taken[j]) { const float c = cost(k, j); if (c < best) best = c, bk = k, bj = j; }
        }
        if (bk == m) break;
        float second = 1e9f;   // the light's next rider, and the rider's next light
        for (size_t j = 0; j < n; ++j)
            if (!taken[j] && j != bj) second = (std::min)(second, cost(bk, j));
        for (size_t k = 0; k < m; ++k)
            if (!done[k] && k != bk && Dist(eye[k], eye[bk]) >= 0.3f) second = (std::min)(second, cost(k, bj));
        if (best <= 0.8f + 0.08f * pd[bj] && second - best >= kSure) {
            for (size_t k = 0; k < m; ++k)   // the same light drawn again (another pass) goes with it
                if (!done[k] && Dist(eye[k], eye[bk]) < 0.3f) who[k] = num[bj], done[k] = 1, ++fit.named, fit.cost += best;
            taken[bj] = 1;
        } else {
            done[bk] = 1;   // stays dark
        }
    }
    if (arc <= 4.0f) return fit;
    // Two riders far off and side by side: the closest fit first can take one light exactly and leave the other
    // the wrong rider. The other way round is tried for every pair, by squares; too close to call stays dark.
    auto lightOf = [&](size_t j) { size_t k = 0; while (k < m && who[k] != num[j]) ++k; return k; };
    auto give = [&](int a, int b, int na, int nb) { for (int& w : who) w = w == a ? na : w == b ? nb : w; };
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j) {
            const size_t a = lightOf(i), b = lightOf(j);
            if (a == m || b == m || num[i] == me.num || num[j] == me.num) continue;
            const float ai = cost(a, i), bj = cost(b, j), aj = cost(a, j), bi = cost(b, i);
            const float now = ai * ai + bj * bj, turned = aj * aj + bi * bi;
            if (turned > now * 1.5f + 0.2f) continue;
            if (now > turned * 1.5f + 0.2f) give(num[i], num[j], num[j], num[i]);
            else give(num[i], num[j], -1, -1);
        }
    return fit;
}
inline bool MatchByPlace(const std::vector<V3>& eye, size_t a, const Race& r, std::vector<int>& who) {
    const Race::Pos* me = r.pos(r.me);
    if (!me || me->yaw == Race::kNoYaw) return false;
    const V3 o = eye[a];
    const float fl = std::sqrt(o.x * o.x + o.z * o.z);
    if (fl < 0.15f) return false;
    FitByPlace(eye, o, false, o.x / fl, -o.z / fl, r, *me, who);
    return true;
}
/// Onboard with our own band not drawn (or our bike not drawn at all): the way the bike faces on screen is
/// solved from the lights. Each rider in turn is taken for the nearest light, which fixes the turn; the turn
/// under which the most lights find a rider, at the least cost, wins. When another turn fits as well and
/// names any light differently (the middle of a gate row looks the same turned round), every light stays dark.
/// `ahead`: the way our bike faces in the camera's space a few frames ago, when known: a turn far from it is out.
inline bool MatchFromHead(const std::vector<V3>& eye, const Race& r, std::vector<int>& who, V3 ahead = {0, 0, 0}) {
    const Race::Pos* me = r.pos(r.me);
    if (!me || me->yaw == Race::kNoYaw || eye.empty()) return false;
    constexpr float kPi = 3.14159265f, kNear = 0.6f;   // about 35 degrees: the head may have turned since
    const bool faced = std::hypot(ahead.x, ahead.z) > 0.2f;
    const float arc = faced ? 8.0f : 4.0f;   // the way we face known: far riders side by side are told apart by it
    const float facing = std::atan2(-ahead.z, ahead.x) - kPi / 2;   // the turn that puts the bike's ahead there
    auto off = [&](float a, float b) { const float d = a - b; return std::fabs(d - 2 * kPi * std::floor(d / (2 * kPi) + 0.5f)); };
    size_t k0 = 0;
    for (size_t k = 1; k < eye.size(); ++k)
        if (Dist(eye[k], V3{}) < Dist(eye[k0], V3{})) k0 = k;
    const float la = std::atan2(-eye[k0].z, eye[k0].x);   // the nearest light's angle on screen (x right, y ahead)
    const float h = me->yaw * kPi / 180.0f, sh = std::sin(h), ch = std::cos(h);
    static std::vector<int> w, best;
    auto turnFor = [&](const Race::Pos& p) {
        const float dx = p.at.x - me->at.x, dz = p.at.z - me->at.z;
        const float fwd = dx * sh + dz * ch + 0.35f, right = dx * ch - dz * sh;
        return la - std::atan2(fwd, right);   // turns the bike's (right, ahead) onto the screen
    };
    PlaceFit top;
    float topTurn = 0;
    for (const Race::Pos& p : r.where) {   // the best turn
        if (p.num == me->num) continue;
        const float turn = turnFor(p);
        if (faced && off(turn, facing) > kNear) continue;
        const PlaceFit f = FitByPlace(eye, V3{}, true, -std::sin(turn), std::cos(turn), r, *me, w, arc);
        if (f.named > top.named || (f.named == top.named && f.named > 0 && f.cost < top.cost)) top = f, topTurn = turn, best = w;
    }
    bool tie = false;
    for (const Race::Pos& p : r.where) {   // another turn as good that names a light differently
        if (p.num == me->num || top.named == 0 || tie) continue;
        const float turn = turnFor(p);
        if (faced ? off(turn, facing) > kNear : off(turn, topTurn) < 0.35f) continue;
        const PlaceFit f = FitByPlace(eye, V3{}, true, -std::sin(turn), std::cos(turn), r, *me, w, arc);
        tie = f.named == top.named && f.cost <= top.cost + 0.45f && w != best;
    }
    if (top.named == 0) return false;
    if (tie) who.assign(eye.size(), -1);
    else who = best;
    return true;
}

/// Turns the lights so that `up`, the world's upright as the camera sees it, stands upright: the view's tilt
/// and lean undone, the way it faces kept. Distances stay as they are.
inline void Level(std::vector<V3>& eye, V3 up) {
    const float n = std::sqrt(up.x * up.x + up.y * up.y + up.z * up.z);
    if (n < 0.5f || up.y < 0.1f * n) return;   // no upright known, or a view straight down
    const float x = up.x / n, y = up.y / n, z = up.z / n;
    for (V3& e : eye) {   // about the axis (-z, 0, x), level on screen, which takes up to (0, 1, 0)
        const V3 q{-x * e.y, x * e.x + z * e.z, -z * e.y};
        const float k = 1.0f / (1.0f + y);
        e = V3{e.x + q.x - k * x * q.y, e.y + q.y + k * (x * q.x + z * q.z), e.z + q.z - k * z * q.y};
    }
}

/// Which rider each light drawn this frame is on. `eye[k]` is where draw k put the light part, in
/// the camera's space (the translation of its modelview). The light sits on the fork, so its
/// matrix carries the rake and the steering: only distances are trusted, and they are the same in
/// the camera's space as in the world. The light nearest the camera, within `nearMax` (the onboard,
/// chase and follow cameras ride with one bike), is the anchor:
///  - riding, it is our own bike, and every other light goes to the rider whose distance from us
///    matches its distance from ours;
///  - spectating (our bike not there), every rider is tried as the anchor, and the anchor is the one
///    rider under whom more of the other lights find a rider than under any other; a tie names no one.
/// A light no rider matches, or several do, gets -1.
/// `onboard`: our own band was seen under 1 m from the camera a moment ago, so the camera is the
/// onboard one (a chase camera never comes that close to our fork).
/// The view, from the camera's own matrix: the world's upright and the way our bike faces, both in the camera's
/// space. As it stands, a level view and no word on the way we face.
/// `lost`: the way we face was known a moment ago and isn't in this frame.
struct View { V3 up{0, 1, 0}, ahead{0, 0, 0}; bool lost = false; };
/// The view to match this frame's lights with, `ageMs` after it was read; `now`: read in this very frame. Only then
/// does the way we face count: a look back turns the camera round from one frame to the next, and with the facing
/// from before it our own light, close by a leader, was taken for the leader's.
inline View ViewFor(const View& read, bool now, uint64_t ageMs) {
    View v;
    if (ageMs < 1000) v.up = read.up;   // the tilt hardly changes in between
    if (now) v.ahead = read.ahead;
    else v.lost = ageMs < 10000 && (read.ahead.x != 0 || read.ahead.z != 0);
    return v;
}
/// `view.up`: which way a light lies is compared in the level: with the
/// view tilted down and the head turned, a rider ahead is otherwise seen up to 30 degrees off.
inline void MatchLights(const std::vector<V3>& seen, const Race& r, std::vector<int>& who, float nearMax = 7.0f, bool onboard = false, View view = {}) {
    static std::vector<V3> eye;   // scratch kept, and into the caller's vector: no allocation per frame
    eye = seen;
    Level(eye, view.up);
    static std::vector<V3> face;
    face.assign(1, view.ahead);
    Level(face, view.up);
    who.assign(eye.size(), -1);
    if (eye.empty()) return;
    size_t a = 0;
    for (size_t k = 1; k < eye.size(); ++k)
        if (Dist(eye[k], V3{}) < Dist(eye[a], V3{})) a = k;
    float err;
    const V3* me = r.me >= 0 ? r.at(r.me) : nullptr;
    // From the onboard camera our own band is under 1 m away, and not drawn at all when we look back
    // or aside; from a chase or follow camera it is over 2 m. A nearest light 1 to 2 m out, or any light
    // past 1 m while we ride onboard, is another rider's: the one rider that far from us.
    const float first = Dist(eye[a], V3{});
    if (me && onboard && first < 1.0f && view.lost) return;   // ours, or one on a bike touching ours: only the way we face tells
    // Our band hangs 0.37 m ahead of the camera and 0.43 under it: a light under 1 m away but not there is on
    // a bike touching ours.
    const V3 h = face[0];
    const float hl = std::hypot(h.x, h.z);
    const bool touching = me && onboard && first < 1.0f && hl > 0.2f && Dist(eye[a], V3{0.37f * h.x / hl, -0.43f, 0.37f * h.z / hl}) > 0.45f;
    if (me && (touching || first >= 1.0f) && (first < 2.0f || onboard)) {
        if (MatchFromHead(eye, r, who, face[0])) {   // where each light is, our band out of the picture
            for (size_t k = 0; k < eye.size(); ++k)
                if (who[k] == r.me) who[k] = -1;
            return;
        }
        const float tol = 0.7f + 0.05f * first;   // the camera sits on our head, not on our position
        int pick = -1, n = 0;
        for (const Race::Pos& p : r.where)
            if (p.num != r.me && std::fabs(Dist(p.at, *me) - first) < tol) pick = p.num, ++n;
        if (n != 1) return;
        MatchAround(eye, a, r, pick, who, &err);
        for (size_t k = 0; k < eye.size(); ++k)
            if (who[k] == r.me) who[k] = -1;   // our own band is never this far from the onboard camera
        return;
    }
    if (first > nearMax) return;
    if (me) {   // riding
        MatchAround(eye, a, r, r.me, who, &err);
        bool others = false;
        for (size_t k = 0; k < eye.size(); ++k) others |= Dist(eye[k], eye[a]) >= 0.3f;
        if (first < 1.0f && others) MatchByPlace(eye, a, r, who);   // ours under 1 m: the onboard camera, where it is says more
        if (!others || first < 1.0f) return;   // only our light in view, or ours under 1 m: the onboard camera
        // A chase or follow camera: a rider beside us can be nearer the camera than our own light. Ours is
        // the light within reach under which the other lights find the most riders; a tie names no one.
        int bestN = 0, ties = 0;
        float bestErr = 1e9f;
        static std::vector<int> w, bestWho;
        for (size_t k = 0; k < eye.size(); ++k) {
            bool again = Dist(eye[k], V3{}) > nearMax;
            for (size_t j = 0; j < k && !again; ++j) again = Dist(eye[j], eye[k]) < 0.3f;   // the same light, another pass
            if (again) continue;
            const int n = MatchAround(eye, k, r, r.me, w, &err);
            if (n == 0) continue;
            if (n > bestN || (n == bestN && err < bestErr - 0.5f)) bestN = n, bestErr = err, bestWho = w, ties = 0;
            else if (n == bestN && std::fabs(err - bestErr) <= 0.5f) ++ties;
        }
        if (bestN > 0) { if (ties) who.assign(eye.size(), -1); else who = bestWho; return; }
        int inReach = 0;   // no other light fits round any: ours is the one light within reach, if there is one
        for (size_t k = 0; k < eye.size(); ++k) inReach += Dist(eye[k], V3{}) <= nearMax && Dist(eye[k], eye[a]) >= 0.3f;
        if (inReach) who.assign(eye.size(), -1);
        return;
    }
    int bestN = 0, bestRider = -1, ties = 0;
    float bestErr = 1e9f;
    static std::vector<int> w, bestWho;
    bestWho.assign(eye.size(), -1);
    for (const Race::Pos& p : r.where) {
        const int n = MatchAround(eye, a, r, p.num, w, &err);
        if (n == 0) continue;
        if (me && p.num == r.me) err -= 1.0f;   // riding: our own bike wins any close call
        if (n > bestN || (n == bestN && err < bestErr - 0.5f)) bestN = n, bestErr = err, bestRider = p.num, bestWho = w, ties = 0;
        else if (n == bestN && std::fabs(err - bestErr) <= 0.5f) ++ties;
    }
    if (bestRider < 0 || ties) { who.assign(eye.size(), -1); return; }
    who = bestWho;
}
/// A light this close to the camera (our own strip sits at 0.6 m) named as another rider's.
inline bool CloseNamedOther(const std::vector<V3>& eye, const std::vector<int>& who, int me) {
    for (size_t k = 0; k < eye.size() && k < who.size(); ++k)
        if (me >= 0 && who[k] >= 0 && who[k] != me && Dist(eye[k], V3{}) < 0.9f) return true;
    return false;
}

/// A light MatchLights couldn't name while the view was lost, drawn where one was a frame ago: the same light.
template <class Sights> void KeepNames(const std::vector<V3>& eye, const Sights& last, std::vector<int>& who) {
    for (size_t k = 0; k < eye.size(); ++k)
        for (const auto& s : last)
            if (who[k] < 0 && Dist(s.eye, eye[k]) < 0.1f) who[k] = s.num;
}
/// Our own light, once seen in its place with the way we face known, stays ours from frame to frame while it is under
/// 1 m away: in a fall it swings out of its place and would pass for one on the bike beside us.
struct OwnLight {
    V3 at;
    bool held = false;
    void keep(const std::vector<V3>& eye, std::vector<int>& who, int me, const View& view) {
        const bool was = held && me >= 0, faced = view.ahead.x != 0 || view.ahead.z != 0;
        const V3 from = at;
        held = false;
        for (size_t k = 0; k < eye.size(); ++k) {
            if (Dist(eye[k], V3{}) >= 1.0f) continue;
            if (was && Dist(eye[k], from) < 0.1f) who[k] = me;
            else if (was || !faced || me < 0 || who[k] != me) continue;
            held = true, at = eye[k];
        }
        for (size_t k = 0; was && held && k < eye.size(); ++k)
            if (who[k] == me && Dist(eye[k], at) >= 0.3f) who[k] = -1;   // the other bike's, where ours used to be
    }
};
inline std::vector<int> MatchLights(const std::vector<V3>& eye, const Race& r, float nearMax = 7.0f, bool onboard = false, View view = {}) {
    std::vector<int> who;
    MatchLights(eye, r, who, nearMax, onboard, view);
    return who;
}

/// Whether the camera is the onboard one, for MatchLights. Two signs, each held kHoldMs (our band is not
/// drawn when we look back):
///  - our own light drawn under 1 m from the camera (a chase camera never comes that close to our fork);
///  - the camera itself at our head: a draw of the world (model = identity) has the camera's eye in its
///    modelview, within dyncam::kFirstPersonM of our telemetry position (EyeOnBike). A bike with no leader
///    light of its own has only this sign: without it the leader's light 3-5 m out was taken for ours and
///    past 7 m for nobody's, dark from 2 m on.
struct Onboard {
    static constexpr uint64_t kHoldMs = 10000;
    uint64_t at = 0;
    void seen(uint64_t now) { at = now; }
    bool on(uint64_t now) const { return at && now - at < kHoldMs; }
    /// A draw's modelview, column-major as glGetFloatv gives it; `me`: our telemetry position.
    static bool EyeOnBike(const float* mv, V3 me) {
        const float bike[3] = {me.x, me.y, me.z};
        return dyncam::EyeToBike(mv, bike) < dyncam::kFirstPersonM;
    }
};

/// The view out of the world's modelview `mv` (Onboard::EyeOnBike said yes to it), for the matcher: our bike at
/// `me`, facing `yaw`. `flipX`, `flipZ`: the projection mirrors that axis, so the matcher's space does too.
inline View ViewOf(const float* mv, V3 me, float yaw, bool flipX, bool flipZ) {
    const float sx = flipX ? -1.0f : 1.0f, sz = flipZ ? -1.0f : 1.0f;
    View v;
    v.up = {sx * mv[4], mv[5], sz * mv[6]};
    if (yaw == Race::kNoYaw) return v;
    // the game's GL world is the telemetry's, or that with z mirrored (dyncam::EyeToBike): the one with the eye at our bike
    const float z = -(mv[8] * mv[12] + mv[9] * mv[13] + mv[10] * mv[14]);
    const float m = std::fabs(z + me.z) < std::fabs(z - me.z) ? -1.0f : 1.0f;
    const float h = yaw * 3.14159265f / 180.0f, x = std::sin(h), n = m * std::cos(h);
    v.ahead = {sx * (mv[0] * x + mv[8] * n), mv[1] * x + mv[9] * n, sz * (mv[2] * x + mv[10] * n)};
    return v;
}

/// Which channels another writer is feeding through the game integration's display block, from each
/// channel's seqlock count: a channel whose count moved in the last `kHoldMs` is live. Counts seen
/// before the first change are history (an app that has since stopped), not a writer.
class Writers {
public:
    static constexpr uint64_t kHoldMs = 1500;
    void observe(int ch, uint32_t seq, uint64_t nowMs) {
        if (ch < 1 || ch > laptimer::kChannels) return;
        Slot& s = slot_[ch];
        if (!s.seen) s.seen = true, s.seq = seq;
        else if (seq != s.seq) s.seq = seq, s.movedAt = nowMs, s.moved = true;
    }
    bool live(int ch, uint64_t nowMs) const {
        if (ch < 1 || ch > laptimer::kChannels) return false;
        const Slot& s = slot_[ch];
        return s.moved && s.seq != 0 && nowMs - s.movedAt < kHoldMs;
    }

private:
    struct Slot { bool seen = false, moved = false; uint32_t seq = 0; uint64_t movedAt = 0; };
    Slot slot_[laptimer::kChannels + 1];
};

/// Which animated paint an upload is: the one whose first frame (`firsts[i]`, maybe loaded at
/// another size, in either row order) is closest at 64 sample points. Closest, not first close
/// enough: paints for one bike share the stock texture outside their design, so two can both pass.
inline laptimer::Orient MatchPaint(const uint8_t* px, int w, int h, int bpp, size_t stride, bool bgr,
                                   const std::vector<const Image*>& firsts, int* which) {
    laptimer::Orient best = laptimer::NOT_A_TIMER;
    int bestDiff = 64 * 3 * 16;
    for (size_t i = 0; i < firsts.size(); ++i) {
        const Image& f0 = *firsts[i];
        if (int64_t(f0.w) * h != int64_t(f0.h) * w) continue;
        for (const laptimer::Orient o : {laptimer::TOP_FIRST, laptimer::BOTTOM_FIRST}) {
            int diff = 0;
            for (int k = 0; k < 64; ++k) {
                const int x = (k * 37 % 64) * w / 64 + w / 128, y = k * h / 64 + h / 128;
                const int fy = (o == laptimer::TOP_FIRST ? y : h - 1 - y) * f0.h / h;
                const uint8_t* a = px + y * stride + size_t(x) * bpp;
                const uint8_t* b = &f0.px[(size_t(fy) * f0.w + size_t(x) * f0.w / w) * 4];
                for (int c = 0; c < 3; ++c) diff += std::abs(a[bgr ? 2 - c : c] - b[c]);
            }
            if (diff < bestDiff) bestDiff = diff, best = o, *which = int(i);
        }
    }
    return best;
}

}  // namespace animate
