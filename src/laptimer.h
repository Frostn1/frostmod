// laptimer.h - live lap data drawn onto a part of a model (a watch, a dash, a jersey display).
//
// A modder textures the display part with one of the frost_* templates: any power-of-two image
// whose top and bottom sixteenths are a checkered band of 16 cells, the top band starting black
// on the left and the bottom band starting light. The light cells' shade in the bottom band says
// what the part shows (Kind: the current lap, the last lap, the personal best, the race's best
// lap, the position), one template file per kind. Everything between the bands is free. The
// game decodes the model's textures and uploads them with glTexImage2D; FrostMod looks at each
// level-0 upload, and one that carries both bands is remembered by its GL name. Every frame the
// whole texture is redrawn (bands kept, face replaced by the time) with glTexSubImage2D.
//
// Why pixels and not a name: the plugin API never sees a texture, and the game's loader hands
// GL pixels, not file names. The bands survive everything between the .tga and GL: the EDF
// export, the game's texture-quality downscale (cells are W/16 wide), RGB vs BGR (they are grey)
// and which way up the loader stores rows (the band that starts black is the image's top).
//
// Pure maths and pixels, no Win32 and no GL, so tests/laptimer_test.cpp can run it. The hooks
// and the upload live in frostmod.cpp (LAPTIMER section).
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "coachglyph.h"

namespace laptimer {

constexpr int kCells   = 16;   // checker cells across each band
constexpr int kBandDiv = 16;   // each band is H/16 rows
constexpr uint8_t kDark = 16, kLight = 240, kTol = 24;

/// Where the image's top row is in the uploaded data.
enum Orient { NOT_A_TIMER = 0, TOP_FIRST = 1, BOTTOM_FIRST = 2 };

/// What a face shows, by the template it was made from (frost_<name>.png).
enum Kind { K_LAP = 0, K_LAST, K_PB, K_RACEBEST, K_POSITION, K_COUNT };
/// The bottom band's light shade for each kind: 40 apart, so kTol never confuses two.
constexpr uint8_t kShade[K_COUNT] = {240, 200, 160, 120, 80};
/// frost_custom1..8: a face the game integration doesn't fill itself. Its pixels come from user
/// code (an MXB App extension) through the display channel of the same number. The bottom band's
/// light cells are (240, 20 * channel, 240): off the grey line every built-in kind is on, so the
/// two can never be confused, and still the same in RGB or BGR.
constexpr Kind K_CUSTOM = Kind(100);
constexpr int kChannels = 8;
constexpr uint8_t CustomGreen(int ch) { return uint8_t(20 * ch); }
inline const char* KindName(int k) {
    static const char* n[K_COUNT] = {"laptimer", "lastlap", "pb", "racebest", "position"};
    if (k == K_CUSTOM) return "custom";
    return k >= 0 && k < K_COUNT ? n[k] : "?";
}

inline bool Near(uint8_t v, uint8_t want) { return (v > want ? v - want : want - v) <= kTol; }

/// `px` rows of `w` pixels, `bpp` 3 or 4 bytes, rows `stride` bytes apart. Grey only, so RGB/BGR
/// does not matter. A band row reads as 16 cells alternating dark/light; `darkFirst` is cell 0.
inline bool BandRow(const uint8_t* row, int w, int bpp, bool darkFirst, uint8_t light = kLight) {
    for (int c = 0; c < kCells; ++c) {
        const int x = (2 * c + 1) * w / (2 * kCells);
        const uint8_t* p = row + size_t(x) * bpp;
        const bool dark = ((c & 1) == 0) == darkFirst;
        const uint8_t want = dark ? kDark : light;
        if (!Near(p[0], want) || !Near(p[1], want) || !Near(p[2], want)) return false;
        if (bpp == 4 && p[3] < 200) return false;
    }
    return true;
}

/// A custom band row: 16 cells alternating dark and (240, 20 * channel, 240), the channel the same
/// in every light cell. Gives the channel (1..8) or 0.
inline int CustomBandRow(const uint8_t* row, int w, int bpp, bool darkFirst) {
    int ch = 0;
    for (int c = 0; c < kCells; ++c) {
        const int x = (2 * c + 1) * w / (2 * kCells);
        const uint8_t* p = row + size_t(x) * bpp;
        if (bpp == 4 && p[3] < 200) return 0;
        const bool dark = ((c & 1) == 0) == darkFirst;
        if (dark) {
            if (!Near(p[0], kDark) || !Near(p[1], kDark) || !Near(p[2], kDark)) return 0;
            continue;
        }
        if (!Near(p[0], kLight) || !Near(p[2], kLight)) return 0;
        const int n = (p[1] + 10) / 20;
        if (n < 1 || n > kChannels) return 0;
        const int d = int(p[1]) - int(CustomGreen(n));
        if (d < -8 || d > 8) return 0;
        if (ch && ch != n) return 0;
        ch = n;
    }
    return ch;
}

/// Is this upload a face, which way up, and (in `kind`) which one? Checks the middle row of each
/// band: the top band is dark/240 starting dark, the bottom one dark/kShade[kind] starting light.
inline Orient Detect(const uint8_t* px, int w, int h, int bpp, size_t stride, Kind* kind = nullptr,
                     int* channel = nullptr) {
    if (!px || w < 64 || h < 32 || (bpp != 3 && bpp != 4) || w > 8192 || h > 8192) return NOT_A_TIMER;
    const int band = h / kBandDiv;
    const int r0 = band / 2, r1 = h - 1 - band / 2;
    const uint8_t* a = px + size_t(r0) * stride;
    const uint8_t* b = px + size_t(r1) * stride;
    for (int k = 0; k < K_COUNT; ++k) {
        Orient o = NOT_A_TIMER;
        if (BandRow(a, w, bpp, true) && BandRow(b, w, bpp, false, kShade[k])) o = TOP_FIRST;
        else if (BandRow(a, w, bpp, false, kShade[k]) && BandRow(b, w, bpp, true)) o = BOTTOM_FIRST;
        if (o != NOT_A_TIMER) {
            if (kind) *kind = Kind(k);
            return o;
        }
    }
    // frost_custom1..8: the top band as always, the bottom one in the channel's colour.
    int ch = 0;
    Orient o = NOT_A_TIMER;
    if (BandRow(a, w, bpp, true) && (ch = CustomBandRow(b, w, bpp, false))) o = TOP_FIRST;
    else if (BandRow(b, w, bpp, true) && (ch = CustomBandRow(a, w, bpp, false))) o = BOTTOM_FIRST;
    if (o != NOT_A_TIMER) {
        if (kind) *kind = K_CUSTOM;
        if (channel) *channel = ch;
    }
    return o;
}

/// "m:ss.000", or "--:--.---" for a negative time. Minutes grow past 9 as needed.
inline std::string Format(double seconds) {
    if (!(seconds >= 0) || seconds > 359999) return "-:--.---";
    const long long ms = (long long)std::floor(seconds * 1000.0 + 1e-6);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld:%02lld.%03lld", ms / 60000, (ms / 1000) % 60, ms % 1000);
    return buf;
}

/// The rider's lap, on track time (RunTelemetry's _fTime, which stops while paused). A lap starts
/// when the lap position wraps forwards at the line, at the moment it was crossed between the
/// two samples. Before the first crossing of a run it counts the out-lap from the run's first
/// sample, as a stopwatch started in the pits would; riding back over the line leaves it unset
/// until the next crossing.
class Clock {
public:
    void reset() { *this = Clock(); }
    /// True when this sample crossed the line.
    bool on_sample(float t, float pos) {
        bool crossed = false;
        if (first_t_ < 0) first_t_ = t;
        if (last_pos_ >= 0) {
            if (t < last_t_) valid_ = false;
            if (pos + 0.5f < last_pos_) {
                const float before = 1.0f - last_pos_, span = before + pos;
                start_   = last_t_ + (span > 0 ? (t - last_t_) * before / span : 0.0f);
                valid_   = true;
                outlap_  = false;
                crossed  = true;
            } else if (last_pos_ + 0.5f < pos) {
                valid_   = false;
                outlap_  = false;
            }
        }
        last_pos_ = pos;
        last_t_   = t;
        return crossed;
    }
    bool  valid() const { return valid_; }
    /// No line crossed yet this run: the time shown is the out-lap's.
    bool  outlap() const { return outlap_ && first_t_ >= 0; }
    float elapsed(float t) const { return t - (valid_ ? start_ : first_t_); }

private:
    float last_pos_ = -1, last_t_ = 0, start_ = 0, first_t_ = -1;
    bool  valid_    = false, outlap_ = true;
};

/// What the faces show.
struct View {
    double live = -1;      // seconds into this lap, -1 unknown
    double last = -1;      // the lap before, -1 none
    double best = -1;      // the rider's best valid lap this event, -1 none
    double pb = -1;        // the rider's best valid lap ever on this track and bike, -1 none
    double racebest = -1;  // the best valid lap anyone set this session, -1 none
    int    pos = 0, of = 0; // place in the classification and how many are in it, 0 unknown
};

/// Laps: the clock plus last/best from RunLap (SPluginsBikeLap_t: lap, invalid, time ms, best).
class Laps {
public:
    void reset() { *this = Laps(); }
    /// Back on track: no lap until the line, last and best kept.
    void restart() { clock_.reset(); }
    void on_sample(float t, float pos) {
        clock_.on_sample(t, pos);
        now_ = t;
    }
    /// True when the lap is a new personal best (to be saved).
    bool on_lap(const void* data, int size) {
        if (!data || size < 12) return false;
        int32_t v[3];
        std::memcpy(v, data, sizeof(v));
        if (v[2] <= 0) return false;
        last_ = v[2] / 1000.0;
        if (v[1] != 0) return false;
        if (best_ < 0 || last_ < best_) best_ = last_;
        if (racebest_ < 0 || last_ < racebest_) racebest_ = last_;
        if (pb_ < 0 || last_ < pb_) { pb_ = last_; return true; }
        return false;
    }
    /// The saved personal best for this track and bike (EventInit), seconds or -1.
    void set_pb(double s) { pb_ = s > 0 ? s : -1; }
    double pb() const { return pb_; }
    /// RaceClassification: the session's best lap (smallest m_iBestLap > 0, ms) and where the
    /// rider is. A new session number starts the race best over.
    void on_classification(int session, int best_ms, int pos, int of) {
        if (session != session_) { session_ = session; racebest_ = -1; }
        if (best_ms > 0 && (racebest_ < 0 || best_ms / 1000.0 < racebest_)) racebest_ = best_ms / 1000.0;
        pos_ = pos, of_ = of;
    }
    /// `ahead` adds the real time since the last sample (smooth thousandths between samples).
    View view(double ahead = 0) const {
        View v;
        if (clock_.valid() || clock_.outlap()) v.live = clock_.elapsed(now_) + ahead;
        v.last = last_;
        v.best = best_;
        v.pb = pb_;
        v.racebest = racebest_;
        v.pos = pos_, v.of = of_;
        return v;
    }

private:
    Clock  clock_;
    float  now_  = 0;
    double last_ = -1, best_ = -1, pb_ = -1, racebest_ = -1;
    int    session_ = -1, pos_ = 0, of_ = 0;
};

/// "P3/12", or "P-" before the game has classified anyone.
inline std::string Position(int pos, int of) {
    if (pos <= 0) return "P-";
    char buf[24];
    if (of > 0) std::snprintf(buf, sizeof(buf), "P%d/%d", pos, of);
    else std::snprintf(buf, sizeof(buf), "P%d", pos);
    return buf;
}

// ---------------------------------------------------------------------------------------
// The face

struct Rgba {
    uint8_t r, g, b, a;
};

/// A W x H RGBA image, row 0 = the image's TOP.
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    void init(int W, int H) {
        w = W, h = H;
        px.assign(size_t(W) * H * 4, 0);
    }
    void fill(int x0, int y0, int x1, int y1, Rgba c) {
        x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
        x1 = x1 > w ? w : x1, y1 = y1 > h ? h : y1;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                uint8_t* p = &px[(size_t(y) * w + x) * 4];
                p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = c.a;
            }
    }
};

inline const uint8_t* Glyph(char c) {
    static const uint8_t colon[7] = {0, 12, 12, 0, 12, 12, 0};
    if (c == ':') return colon;
    return coachglyph::Glyph(c);
}

/// Width in font columns ('.' and ':' are narrow: 3 lit + 1 gap; others 5 + 1).
inline int TextCols(const std::string& s) {
    int n = 0;
    for (char c : s) n += (c == '.' || c == ':') ? 4 : coachglyph::kAdvance;
    return n > 0 ? n - 1 : 0;
}

/// Draws `s` with its top-left at (x, y), each font pixel `scale` image pixels.
inline void Text(Image& im, const std::string& s, int x, int y, int scale, Rgba colour) {
    for (char c : s) {
        const bool narrow = c == '.' || c == ':';
        if (const uint8_t* g = Glyph(c)) {
            for (int r = 0; r < 7; ++r)
                for (int k = 0; k < 5; ++k) {
                    if (!(g[r] & (16 >> k))) continue;
                    const int col = narrow ? k - 1 : k;   // the narrow ones are lit in columns 1..3
                    if (col < 0) continue;
                    im.fill(x + col * scale, y + r * scale, x + (col + 1) * scale, y + (r + 1) * scale, colour);
                }
        }
        x += (narrow ? 4 : coachglyph::kAdvance) * scale;
    }
}

/// The largest whole scale at which `s` fits in `w` x `h` (7 rows tall), at least 1.
inline int FitScale(const std::string& s, int w, int h) {
    const int cols = TextCols(s);
    int k = cols > 0 ? w / cols : 1;
    if (h / 7 < k) k = h / 7;
    return k < 1 ? 1 : k;
}

/// The big value and the small line under it, for a kind.
inline void Lines(const View& v, Kind k, std::string& big, std::string& sub) {
    switch (k) {
        case K_LAST:     big = Format(v.last);     sub = "LAST LAP"; break;
        case K_PB:       big = Format(v.pb);       sub = "PERSONAL BEST"; break;
        case K_RACEBEST: big = Format(v.racebest); sub = "RACE BEST"; break;
        case K_POSITION: big = Position(v.pos, v.of); sub = "POSITION"; break;
        default:         big = Format(v.live);     sub = "L " + Format(v.last) + "  B " + Format(v.best); break;
    }
}

/// The whole face, row 0 = image top: the two bands as the template has them (so the texture
/// still reads as a face of its kind), a black face, the value big, a smaller line underneath.
inline void Render(Image& im, int w, int h, const View& v, Kind kind = K_LAP) {
    im.init(w, h);
    const int band = h / kBandDiv;
    const Rgba dark{kDark, kDark, kDark, 255}, light{kLight, kLight, kLight, 255};
    const uint8_t sh = kShade[kind >= 0 && kind < K_COUNT ? kind : 0];
    const Rgba shade{sh, sh, sh, 255};
    for (int c = 0; c < kCells; ++c) {
        const int x0 = c * w / kCells, x1 = (c + 1) * w / kCells;
        im.fill(x0, 0, x1, band, (c & 1) ? light : dark);
        im.fill(x0, h - band, x1, h, (c & 1) ? dark : shade);
    }
    const Rgba face{8, 10, 12, 255}, lcd{250, 250, 245, 255}, dim{150, 160, 170, 255};
    im.fill(0, band, w, h - band, face);

    std::string big, row2;
    Lines(v, kind, big, row2);
    const int fy0 = band, fh = h - 2 * band;
    const int pad = w / 24;
    // Big row: the top 60% of the face.
    const int bigH = fh * 60 / 100;
    const int k1 = FitScale(big, w - 2 * pad, bigH - fh / 10);
    const int tw1 = TextCols(big) * k1;
    Text(im, big, (w - tw1) / 2, fy0 + (bigH - 7 * k1) / 2 + fh / 20, k1, lcd);
    const int smallH = fh - bigH;
    const int k2 = FitScale(row2, w - 2 * pad, smallH * 70 / 100);
    const int tw2 = TextCols(row2) * k2;
    Text(im, row2, (w - tw2) / 2, fy0 + bigH + (smallH - 7 * k2) / 2, k2, dim);
}

/// Box-filters a w x h RGBA image to the next level down (each side halved, at least 1).
inline void Half(const std::vector<uint8_t>& in, int w, int h, std::vector<uint8_t>& out, int& ow, int& oh) {
    ow = w > 1 ? w / 2 : 1, oh = h > 1 ? h / 2 : 1;
    out.assign(size_t(ow) * oh * 4, 0);
    const int sx = w > 1 ? 2 : 1, sy = h > 1 ? 2 : 1;
    for (int y = 0; y < oh; ++y)
        for (int x = 0; x < ow; ++x)
            for (int ch = 0; ch < 4; ++ch) {
                int sum = 0;
                for (int dy = 0; dy < sy; ++dy)
                    for (int dx = 0; dx < sx; ++dx) sum += in[((size_t(y) * sy + dy) * w + x * sx + dx) * 4 + ch];
                out[(size_t(y) * ow + x) * 4 + ch] = uint8_t(sum / (sx * sy));
            }
}

/// Rows top-to-bottom as the upload wants them: flipped when the data's row 0 is the image's
/// bottom.
inline void ToUpload(std::vector<uint8_t>& px, int w, int h, Orient o) {
    if (o != BOTTOM_FIRST) return;
    const size_t row = size_t(w) * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < h / 2; ++y) {
        uint8_t* a = &px[size_t(y) * row];
        uint8_t* b = &px[size_t(h - 1 - y) * row];
        std::memcpy(tmp.data(), a, row);
        std::memcpy(a, b, row);
        std::memcpy(b, tmp.data(), row);
    }
}

/// A custom face with nothing on its channel yet: the bands in the channel's colour, "CUSTOM n"
/// and "NO SIGNAL", so a modder sees the part is found and which channel feeds it.
inline void RenderCustomIdle(Image& im, int w, int h, int ch) {
    im.init(w, h);
    const int band = h / kBandDiv;
    const Rgba dark{kDark, kDark, kDark, 255}, light{kLight, kLight, kLight, 255};
    const Rgba tint{kLight, CustomGreen(ch), kLight, 255};
    for (int c = 0; c < kCells; ++c) {
        const int x0 = c * w / kCells, x1 = (c + 1) * w / kCells;
        im.fill(x0, 0, x1, band, (c & 1) ? light : dark);
        im.fill(x0, h - band, x1, h, (c & 1) ? dark : tint);
    }
    im.fill(0, band, w, h - band, Rgba{8, 10, 12, 255});
    const std::string big = "CUSTOM " + std::to_string(ch), row2 = "NO SIGNAL";
    const int fh = h - 2 * band, pad = w / 24, bigH = fh * 60 / 100;
    const int k1 = FitScale(big, w - 2 * pad, bigH - fh / 10);
    Text(im, big, (w - TextCols(big) * k1) / 2, band + (bigH - 7 * k1) / 2 + fh / 20, k1, Rgba{250, 250, 245, 255});
    const int k2 = FitScale(row2, w - 2 * pad, (fh - bigH) * 70 / 100);
    Text(im, row2, (w - TextCols(row2) * k2) / 2, band + bigH + (fh - bigH - 7 * k2) / 2, k2, Rgba{150, 160, 170, 255});
}

/// A user frame (RGBA, `sw` x `sh`, top row first) stretched over the whole face (`w` x `h`):
/// nearest texel, so text drawn at the face's own size stays sharp.
inline void Scale(const uint8_t* src, int sw, int sh, Image& dst, int w, int h) {
    dst.init(w, h);
    if (!src || sw <= 0 || sh <= 0) return;
    if (sw == w && sh == h) {   // the app drew at the face's size: one copy, every frame of a video
        std::memcpy(dst.px.data(), src, size_t(w) * h * 4);
        for (size_t i = 3; i < dst.px.size(); i += 4) dst.px[i] = 255;
        return;
    }
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = src + size_t(y * sh / h) * sw * 4;
        uint8_t* out = &dst.px[size_t(y) * w * 4];
        for (int x = 0; x < w; ++x) {
            std::memcpy(out + size_t(x) * 4, row + size_t(x * sw / w) * 4, 4);
            out[x * 4 + 3] = 255;   // a display is opaque, whatever the canvas had behind it
        }
    }
}

}  // namespace laptimer
