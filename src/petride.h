// petride.h - two small things about what FrostMod draws on track, kept pure so CI tests them.
//
// 1. When the panel may show. The corner pill ("Game Integration vX - F8"), the F8 menu and
//    every panel opened from it are for the pause screen, never for riding. Offline the game
//    calls RunStop when it pauses and RunTelemetry only while the simulation runs. Online it
//    keeps both going behind the Esc menu, so the game's page stack (track page on top or not)
//    and, for the Esc menu itself, two globals beside it decide there. Any one of them saying "not riding" is enough.
//
// 2. Pip, MXB App's pet, riding along. A 12 x 12 pixel chick (the same one as the app's corner
//    and Coach's line) drawn as solid quads through the plugin Draw() call, low in a corner of
//    the screen. It runs at the bike's speed, gasps in the air, is scared on a long flight or a
//    crash, cheers a landing and falls asleep when the bike sits still. The app turns it on or
//    off (`pet=` in frostmod_radar.cfg) and F8 > P moves it round the corners or hides it.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace petride {

// ---------------------------------------------------------------------------------------
// Riding or paused

/// RunTelemetry comes ten times a second while riding (Startup asks for rate 3); three missed
/// samples in a row and the simulation has stopped.
constexpr uint64_t kTelemetryFreshMs = 300;

/// Riding: the simulation was started and not stopped since, and a telemetry sample came in
/// the last kTelemetryFreshMs. `last_sample_ms` 0 means none yet.
inline bool Riding(bool running, uint64_t now_ms, uint64_t last_sample_ms) {
    if (!running || last_sample_ms == 0) return false;
    if (last_sample_ms >= now_ms) return true;   // stamped on another thread a moment later
    return now_ms - last_sample_ms <= kTelemetryFreshMs;
}

/// The game's own page stack (MX Bikes, offsets.h RVA_PAGE_*), top last. Riding shows the track
/// page ("mtrackm", or its other variant "mtrack") with nothing over it; the Esc menu, the pits,
/// chat or settings each put a page on top. Online the simulation keeps running behind the Esc
/// menu (no RunStop, telemetry keeps coming), so this is what tells the pause screen there.
inline bool TrackOnTop(const char* const* names, int n) {
    if (n <= 0 || !names[n - 1]) return false;
    const char* s = names[n - 1];
    return std::strcmp(s, "mtrackm") == 0 || std::strcmp(s, "mtrack") == 0;
}

/// The Esc menu over the track page (offsets.h RVA_UI_DEPTH / RVA_GAME_INPUT): the UI one level
/// deeper and the game no longer taking the rider's input. Both, so one odd value on its own
/// never puts the panel on screen while riding.
inline bool EscMenuOver(int ui_depth, int game_input) { return ui_depth >= 2 && game_input == 0; }

/// Riding, all signals together: `page` 1 / 0 from TrackOnTop, -1 when the stack can't be read
/// (another title, or before the game set it up), and then the telemetry alone decides.
inline bool Riding(int page, bool running, uint64_t now_ms, uint64_t last_sample_ms) {
    if (page == 0) return false;
    return Riding(running, now_ms, last_sample_ms);
}

// ---------------------------------------------------------------------------------------
// What the bike is doing, from the MX Bikes telemetry (SPluginsBikeData_t, data version 8)

constexpr int kOffSpeed    = 20;    // m_fSpeedometer, m/s
constexpr int kOffCrashed  = 136;   // m_iCrashed, 1 = rider off the bike
constexpr int kOffWheelMat = 168;   // m_aiWheelMaterial[2], 0 = wheel not touching anything
constexpr int kMinSize     = kOffWheelMat + 8;

struct Sample {
    float speed   = 0;      // m/s
    bool  air     = false;  // both wheels off the ground
    bool  crashed = false;
};

/// False when the payload is too short to hold the fields (another title, a cut struct).
inline bool Read(const void* data, int size, Sample* out) {
    if (!data || size < kMinSize || !out) return false;
    const char* p = (const char*)data;
    float sp; int cr, w0, w1;
    std::memcpy(&sp, p + kOffSpeed, 4);
    std::memcpy(&cr, p + kOffCrashed, 4);
    std::memcpy(&w0, p + kOffWheelMat, 4);
    std::memcpy(&w1, p + kOffWheelMat + 4, 4);
    out->speed   = std::isfinite(sp) ? std::fabs(sp) : 0.0f;
    out->crashed = cr != 0;
    out->air     = w0 == 0 && w1 == 0 && !out->crashed;
    return true;
}

// ---------------------------------------------------------------------------------------
// Pip's mood

enum Face { IDLE, BLINK, HAPPY, WOW, SCARED, SLEEP };

constexpr float kBigAirS     = 0.9f;   // longer than this in the air: scared, not amazed
constexpr float kLandedAirS  = 0.25f;  // a flight at least this long gets a cheer on landing
constexpr float kHappyS      = 1.2f;
constexpr float kSleepAfterS = 20.0f;  // sitting still this long: asleep
constexpr float kStillMs     = 0.6f;   // below this speed (m/s) the bike counts as still
constexpr float kBlinkEvery  = 3.7f;
constexpr float kBlinkFor    = 0.15f;

struct Mood {
    float t = 0;          // seconds Pip has been drawn (drives blink and run)
    float air_for = 0;
    float happy_for = 0;
    float still_for = 0;
    float run = 0;        // the run's phase, in strides
    Face  face = IDLE;
    int   stride = 0;     // -1 / +1 the feet, 0 standing
    float hop = 0;        // 0..1 of a pixel row's worth of bounce, x kHopRows
    float shake = 0;      // -1..1, sideways while crashed

    /// One drawn frame, `dt` seconds after the last. `riding` false (paused): Pip stands and
    /// blinks, and nothing about the bike changes its mood.
    void step(const Sample& s, bool riding, float dt) {
        if (!(dt > 0.0f) || dt > 0.5f) dt = 0.0f;   // first frame, or back from a long pause
        t += dt;
        stride = 0; hop = 0; shake = 0;
        if (!riding) {
            face = std::fmod(t, kBlinkEvery) < kBlinkFor ? BLINK : (still_for >= kSleepAfterS ? SLEEP : IDLE);
            return;
        }
        if (s.crashed) {
            air_for = 0; happy_for = 0; still_for = 0;
            face  = SCARED;
            shake = std::sin(t * 40.0f) >= 0.0f ? 1.0f : -1.0f;
            return;
        }
        if (s.air) {
            air_for += dt;
            still_for = 0;
            face = air_for > kBigAirS ? SCARED : WOW;
            hop  = 1.0f;                              // up with the bike
            return;
        }
        if (air_for >= kLandedAirS) happy_for = kHappyS;
        air_for = 0;
        if (happy_for > 0) happy_for -= dt;

        if (s.speed < kStillMs) still_for += dt; else still_for = 0;
        if (s.speed >= kStillMs) {
            // Faster bike, faster feet: one to eight strides a second.
            const float rate = std::fmax(1.0f, std::fmin(8.0f, s.speed / 3.0f));
            run += rate * dt;
            stride = std::fmod(run, 2.0f) < 1.0f ? 1 : -1;
            hop    = std::fabs(std::sin(run * 3.14159265f)) * std::fmin(1.0f, s.speed / 15.0f) * 0.5f;
        }
        if (happy_for > 0)                face = HAPPY;
        else if (still_for >= kSleepAfterS) face = SLEEP;
        else face = std::fmod(t, kBlinkEvery) < kBlinkFor ? BLINK : IDLE;
    }
};

// ---------------------------------------------------------------------------------------
// Where it sits: a corner of the screen, kept clear of the game's own HUD (standings and lap
// top-left, chat bottom-left), or anywhere (CUSTOM, at petx= / pety= in frostmod_radar.cfg,
// fractions of the screen so any resolution works). 0 hides it. F8 > P moves it.

enum Corner { OFF = 0, BOTTOM_RIGHT = 1, BOTTOM_LEFT = 2, TOP_RIGHT = 3, kCorners = 4, CUSTOM = 4 };

/// A `pet=` value from the cfg: OFF, a corner or CUSTOM; anything else is OFF.
inline Corner CornerFromCfg(int v) { return v >= 0 && v <= CUSTOM ? Corner(v) : OFF; }

inline Corner NextCorner(Corner c) { return Corner((int(c) + 1) % kCorners); }

inline const char* CornerName(Corner c) {
    switch (c) {
        case BOTTOM_RIGHT: return "bottom right";
        case BOTTOM_LEFT:  return "bottom left";
        case TOP_RIGHT:    return "top right";
        case CUSTOM:       return "custom";
        default:           return "off";
    }
}

// ---------------------------------------------------------------------------------------
// The sprite: 12 x 12 pixels, row 0 at the top. One character per pixel, '.' for none.

constexpr int   kW = 12, kH = 12;
constexpr float kHeight   = 0.075f;  // of the screen's height
constexpr float kMarginX  = 0.012f;  // from the screen's side, of its height (kept square)
constexpr float kMarginY  = 0.030f;
constexpr float kHopRows  = 2.0f;    // the highest bounce, in sprite pixels
constexpr float kShakeCols = 0.6f;

inline const char* const* Body() {
    static const char* const rows[kH] = {
        ".....Y.Y....",  // the tuft
        "...YYYYYY...",
        "..YOOYYOOY..",  // the goggles, pushed up
        ".KKOOKKOOKK.",
        ".YYYYYYYYYY.",
        "YYEEYYYYEEYY",  // eyes and mouth: rows 5..8, replaced by the face
        "YYEEYYYYEEYY",
        "YYYYYMMYYYYY",
        "YYYLLLLLLYYY",
        ".YLLLLLLLLY.",
        "..YYYYYYYY..",
        "...F....F...",  // the feet: replaced while running
    };
    return rows;
}

inline const char* const* FaceRows(Face f) {
    static const char* const idle[4]   = {"YYEEYYYYEEYY", "YYEEYYYYEEYY", "YYYYYMMYYYYY", "YYYLLLLLLYYY"};
    static const char* const blink[4]  = {"YYYYYYYYYYYY", "YEEEYYYYEEEY", "YYYYYMMYYYYY", "YYYLLLLLLYYY"};
    static const char* const happy[4]  = {"YYEYEYYEYEYY", "YPYYYYYYYYPY", "YYYYMMMMYYYY", "YYYLLMMLLYYY"};
    static const char* const wow[4]    = {"YEEEYYYYEEEY", "YEWEYYYYEWEY", "YYYYYMMYYYYY", "YYYLLMMLLYYY"};
    static const char* const scared[4] = {"YWWWYYYYWWWY", "YWEWYYYYWEWY", "YYYYYYYYYYYY", "YYYMLMLMLYYY"};
    static const char* const sleep[4]  = {"YYYYYYYYYYYY", "YEEEYYYYEEEY", "YYYYYYYYYYYY", "YYYLLMMLLYYY"};
    switch (f) {
        case BLINK:  return blink;
        case HAPPY:  return happy;
        case WOW:    return wow;
        case SCARED: return scared;
        case SLEEP:  return sleep;
        default:     return idle;
    }
}

// ---------------------------------------------------------------------------------------
// Pip's look, picked in MXB App (Settings > Appearance > Pip): a feather colour, something on
// its head, a size and a name. petcolor= / pethat= / petsize= / petname= / petnameshow= in
// frostmod_radar.cfg; anything missing or out of range is the stock yellow chick.

constexpr int kColours = 8;   // yellow (stock), white, brown, grey, orange, blue, pink, green
enum Hat { NO_HAT = 0, CAP = 1, HELMET = 2, CROWN = 3, SUNGLASSES = 4, kHats = 5 };
enum Size { SMALL = 0, MEDIUM = 1, LARGE = 2, kSizes = 3 };
constexpr int kNameMax = 16;

struct Look {
    int  colour = 0;
    int  hat    = NO_HAT;
    int  size   = MEDIUM;
    bool show_name = false;
    char name[kNameMax + 1] = {};
    // CUSTOM: where Pip stands, as fractions of the screen: x its middle, y under its feet.
    // Kept inside the screen when drawn, so 0 and 1 mean "right at that edge".
    float x = 0.5f, y = 0.9f;
};

/// Body, belly, wing shade of a feather colour (the same as the app's Pip).
struct Feathers { uint32_t body, belly, dark; };
inline Feathers FeathersOf(int colour) {
    static const Feathers k[kColours] = {
        {0xffc93c, 0xffe48a, 0xf2b21f},  // yellow
        {0xf4f1ea, 0xffffff, 0xd6cfc2},  // white
        {0xa8693a, 0xd9a77a, 0x8a5129},  // brown
        {0x8c8f99, 0xc4c7cf, 0x6d707a},  // grey
        {0xff8a3d, 0xffc08a, 0xe8691a},  // orange
        {0x5aa9ff, 0xa8d4ff, 0x3a86e0},  // blue
        {0xff8fb8, 0xffc6dc, 0xe86c9a},  // pink
        {0x6cc96a, 0xb4e6a8, 0x4ea84c},  // green
    };
    return k[colour >= 0 && colour < kColours ? colour : 0];
}

inline int Clamp(int v, int n, int def) { return v >= 0 && v < n ? v : def; }

/// The name as the game's font can draw it: printable ASCII only, at most kNameMax, trimmed.
inline void SetName(Look& l, const char* s) {
    int n = 0;
    for (; s && *s && n < kNameMax; ++s) {
        const unsigned char c = (unsigned char)*s;
        if (c == '\r' || c == '\n') break;
        if (c >= 32 && c < 127 && !(n == 0 && c == ' ')) l.name[n++] = (char)c;
    }
    while (n > 0 && l.name[n - 1] == ' ') --n;
    l.name[n] = 0;
}

/// Reads one cfg line into `l` if it is one of Pip's look keys.
inline bool ParseLookLine(const char* line, Look& l) {
    int v;
    auto num = [&](const char* key, int* out) {
        const size_t k = std::strlen(key);
        if (std::strncmp(line, key, k) != 0 || line[k] != '=') return false;
        char* e = nullptr;
        const long x = std::strtol(line + k + 1, &e, 10);
        if (e == line + k + 1) return false;
        *out = (int)x;
        return true;
    };
    if (num("petcolor", &v))    { l.colour = Clamp(v, kColours, 0);   return true; }
    if (num("pethat", &v))      { l.hat    = Clamp(v, kHats, NO_HAT); return true; }
    if (num("petsize", &v))     { l.size   = Clamp(v, kSizes, MEDIUM); return true; }
    if (num("petnameshow", &v)) { l.show_name = v == 1;               return true; }
    auto frac = [&](const char* key, float* out) {
        const size_t k = std::strlen(key);
        if (std::strncmp(line, key, k) != 0 || line[k] != '=') return false;
        char* e = nullptr;
        const float f = std::strtof(line + k + 1, &e);
        if (e == line + k + 1 || !std::isfinite(f)) return true;   // ours, but unreadable: kept as it was
        *out = std::fmax(0.0f, std::fmin(1.0f, f));
        return true;
    };
    if (frac("petx", &l.x)) return true;
    if (frac("pety", &l.y)) return true;
    if (std::strncmp(line, "petname=", 8) == 0) { SetName(l, line + 8); return true; }
    return false;
}

/// 0xRRGGBB of a pixel character; false for none.
inline bool Colour(char c, const Feathers& f, uint32_t* rgb) {
    switch (c) {
        case 'Y': *rgb = f.body;   return true;  // body
        case 'L': *rgb = f.belly;  return true;  // belly
        case 'D': *rgb = f.dark;   return true;  // tuft / wing shade
        case 'K': *rgb = 0x2b2b2b; return true;  // goggle strap
        case 'O': *rgb = 0xff7a1a; return true;  // goggle lens
        case 'E': *rgb = 0x1b1b1b; return true;  // eye
        case 'W': *rgb = 0xffffff; return true;  // eye white
        case 'M': *rgb = 0x7a2230; return true;  // mouth
        case 'P': *rgb = 0xff8a9a; return true;  // cheek
        case 'F': *rgb = 0xe8761a; return true;  // feet
        case 'R': *rgb = 0xe53935; return true;  // cap, crown jewel
        case 'r': *rgb = 0xa82020; return true;  // cap brim
        case 'H': *rgb = 0xf4f4f4; return true;  // helmet
        case 'B': *rgb = 0x2f6fe0; return true;  // helmet stripe
        case 'G': *rgb = 0xffd23f; return true;  // crown
        case 'g': *rgb = 0xc99a00; return true;  // crown band
        case 'S': *rgb = 0x141414; return true;  // sunglasses
        case 's': *rgb = 0x6a7a90; return true;  // sunglasses shine
        default:  return false;
    }
}
inline bool Colour(char c, uint32_t* rgb) { return Colour(c, FeathersOf(0), rgb); }

inline const char* Row(int r, Face f, int stride) {
    if (r >= 5 && r <= 8) return FaceRows(f)[r - 5];
    if (r == kH - 1 && stride != 0) return stride > 0 ? "..F......F.." : "....F..F....";
    return Body()[r];
}

/// Rows above the head a hat may use; the composed sprite is kHatRows + kH tall.
constexpr int kHatRows = 3;

/// What a hat paints over rows -kHatRows..6 ('.' leaves what is under it).
inline const char* const* HatRows(int hat) {
    static const char* const none[kHatRows + 7] = {
        "............", "............", "............", "............", "............",
        "............", "............", "............", "............", "............"};
    static const char* const cap[kHatRows + 7] = {
        "............",
        "....RRRR....",
        "...RRRRRR...",
        "..RRRRRRRR..",  // row 0: over the tuft
        ".rrrrrrrrrr.",  // the brim
        "............", "............", "............", "............", "............"};
    static const char* const helmet[kHatRows + 7] = {
        "............",
        "...HHHHHH...",
        "..HHBBBBHH..",
        ".HHHHBBHHHH.",
        ".HHHHHHHHHH.",
        "HH........HH",  // the goggles stay on the front
        "H..........H",
        "............", "............", "............"};
    static const char* const crown[kHatRows + 7] = {
        "...G.GG.G...",
        "...GGGGGG...",
        "...GRGGRG...",
        "...gggggg...",
        "............", "............", "............", "............", "............", "............"};
    static const char* const shades[kHatRows + 7] = {
        "............", "............", "............", "............", "............",
        "..YYYYYYYY..",  // no goggles: the forehead is bare
        ".YYYYYYYYYY.",
        "............",
        ".SsSSSSSSsS.",  // row 5: over the eyes, whatever the face
        ".SSSS..SSSS."};
    switch (hat) {
        case CAP:        return cap;
        case HELMET:     return helmet;
        case CROWN:      return crown;
        case SUNGLASSES: return shades;
        default:         return none;
    }
}

/// One row of the composed sprite, r from -kHatRows to kH-1, into `out` (kW chars, no NUL needed).
inline void ComposedRow(int r, Face f, int stride, int hat, char* out) {
    if (r >= 0) std::memcpy(out, Row(r, f, stride), kW);
    else std::memset(out, '.', kW);
    if (r == 0 && hat != NO_HAT && hat != SUNGLASSES) std::memset(out, '.', kW);  // tuft under the hat
    if (r <= 6) {
        const char* over = HatRows(hat)[r + kHatRows];
        for (int c = 0; c < kW; ++c) if (over[c] != '.') out[c] = over[c];
    }
}

/// A screen rectangle in the plugin Draw() space: 0..1 both ways, top-left origin.
struct Quad {
    float x0, y0, x1, y1;
    uint32_t rgb;   // 0xRRGGBB, opaque
    float alpha;
};

/// Where the sprite's box goes: `aspect` is the screen's width over its height.
struct Box { float x0, y0, w, h; };

inline float SizeScale(int size) { return size == SMALL ? 0.75f : size == LARGE ? 1.35f : 1.0f; }

/// Room under Pip for its name, of the screen's height.
constexpr float kNameH = 0.028f;
/// The closest a CUSTOM spot comes to the screen's edge, of its height.
constexpr float kEdge = 0.012f;

inline Box Place(Corner c, float aspect, const Look& l = Look()) {
    if (!(aspect > 0.2f && aspect < 10.0f)) aspect = 16.0f / 9.0f;
    Box b;
    b.h = kHeight * SizeScale(l.size);
    b.w = b.h * float(kW) / float(kH) / aspect;
    const float mx = kMarginX / aspect;
    const float under = l.show_name && l.name[0] ? kNameH : 0.0f;
    if (c == CUSTOM) {
        // x the middle, y the feet; then pulled in so the hat, the body and the name all stay
        // on screen whatever the size.
        const float top = kEdge + b.h * kHopRows / kH                // room for a hop
                        + (l.hat == NO_HAT || l.hat == SUNGLASSES ? 0.0f : b.h * kHatRows / kH);
        const float ex = kEdge / aspect;
        b.x0 = std::fmax(ex, std::fmin(1.0f - ex - b.w, l.x - b.w * 0.5f));
        b.y0 = std::fmax(top, std::fmin(1.0f - kEdge - under - b.h, l.y - b.h));
        return b;
    }
    switch (c) {
        case BOTTOM_LEFT:  b.x0 = mx;              b.y0 = 1.0f - kMarginY - under - b.h; break;
        case TOP_RIGHT:    b.x0 = 1.0f - mx - b.w; b.y0 = kMarginY + (l.hat == NO_HAT || l.hat == SUNGLASSES ? 0.0f : b.h * kHatRows / kH); break;
        default:           b.x0 = 1.0f - mx - b.w; b.y0 = 1.0f - kMarginY - under - b.h; break;
    }
    return b;
}

/// Pip as quads, one per run of one colour in a row, plus a soft shadow under it. Nothing for
/// Corner OFF. The shadow stays on the ground while Pip hops.
inline void Build(std::vector<Quad>& out, Corner c, float aspect, const Mood& m, const Look& l = Look()) {
    if (c == OFF) return;
    const Box   b  = Place(c, aspect, l);
    const Feathers fe = FeathersOf(l.colour);
    const float pw = b.w / float(kW), ph = b.h / float(kH);
    const float lift = m.hop * kHopRows * ph;
    const float dx   = m.shake * kShakeCols * pw;

    const float sy = b.y0 + b.h - ph * 0.35f;
    out.push_back({b.x0 + 2 * pw, sy, b.x0 + 10 * pw, sy + ph * 0.7f, 0x000000, m.hop > 0.5f ? 0.18f : 0.30f});

    char row[kW];
    for (int r = -kHatRows; r < kH; ++r) {
        ComposedRow(r, m.face, m.stride, l.hat, row);
        const float y0 = b.y0 + float(r) * ph - lift, y1 = y0 + ph;
        for (int col = 0; col < kW;) {
            uint32_t rgb;
            if (!Colour(row[col], fe, &rgb)) { ++col; continue; }
            int end = col;
            while (end < kW && row[end] == row[col]) ++end;
            out.push_back({b.x0 + float(col) * pw + dx, y0, b.x0 + float(end) * pw + dx, y1, rgb, 1.0f});
            col = end;
        }
    }
}

/// Where the sleeping "z z" goes, above Pip's head (top-left of the text).
inline void ZPos(Corner c, float aspect, float* x, float* y, const Look& l = Look()) {
    const Box b = Place(c, aspect, l);
    *x = b.x0 + b.w * 0.55f;
    *y = std::fmax(0.004f, b.y0 - b.h * (l.hat != NO_HAT && l.hat != SUNGLASSES ? 0.55f : 0.35f));
}

/// The name's text size (of the screen's height) and a generous width per character for it:
/// the game's font runs about half its size wide.
constexpr float kNameSize = 0.022f;
constexpr float kNameCharW = 0.56f * kNameSize;

/// Where Pip's name goes: centred under its feet, pulled in from the screen's edge when it is
/// wider than Pip (the text is drawn centred on x). False when it has none to show.
inline bool NamePos(Corner c, float aspect, const Look& l, float* x, float* y) {
    if (c == OFF || !l.show_name || !l.name[0]) return false;
    if (!(aspect > 0.2f && aspect < 10.0f)) aspect = 16.0f / 9.0f;
    const Box b = Place(c, aspect, l);
    const float half = float(std::strlen(l.name)) * kNameCharW / aspect * 0.5f;
    const float edge = kMarginX / aspect;
    *x = std::fmax(edge + half, std::fmin(1.0f - edge - half, b.x0 + b.w * 0.5f));
    *y = b.y0 + b.h + 0.004f;
    return true;
}

// ---------------------------------------------------------------------------------------
// Moving Pip (F8 > P on the pause screen): quick spots to jump between, arrows to nudge.

struct Spot {
    const char* name;
    Corner corner;      // a corner, CUSTOM (at x, y) or OFF
    float x, y;         // CUSTOM only: middle and feet, of the screen
};

/// The quick spots, in the order P walks them. The edge middles sit right at their edge (the
/// draw keeps Pip on screen); "above the speedo" stands Pip on the game's gear display
/// (misc/hud/hud.cfg: x 0.894..0.924, y 0.88..0.94).
inline const Spot* Spots(int* n) {
    static const Spot k[] = {
        {"bottom right",     BOTTOM_RIGHT, 0.0f,  0.0f},
        {"bottom left",      BOTTOM_LEFT,  0.0f,  0.0f},
        {"top right",        TOP_RIGHT,    0.0f,  0.0f},
        {"top middle",       CUSTOM,       0.5f,  0.0f},
        {"bottom middle",    CUSTOM,       0.5f,  1.0f},
        {"left middle",      CUSTOM,       0.0f,  0.55f},
        {"right middle",     CUSTOM,       1.0f,  0.55f},
        {"above the speedo", CUSTOM,       0.909f, 0.865f},
        {"off",              OFF,          0.0f,  0.0f},
    };
    *n = int(sizeof(k) / sizeof(k[0]));
    return k;
}

/// Which quick spot this is, or -1 for a spot of the player's own.
inline int SpotIndex(Corner c, const Look& l) {
    int n; const Spot* s = Spots(&n);
    for (int i = 0; i < n; ++i) {
        if (s[i].corner != c) continue;
        if (c != CUSTOM) return i;
        if (std::fabs(s[i].x - l.x) < 0.0005f && std::fabs(s[i].y - l.y) < 0.0005f) return i;
    }
    return -1;
}

/// The spot's name for the menu row and the move hint.
inline const char* SpotName(Corner c, const Look& l) {
    int n; const Spot* s = Spots(&n);
    const int i = SpotIndex(c, l);
    return i >= 0 ? s[i].name : CornerName(c);
}

/// P while moving: the next quick spot after where Pip is now.
inline void NextSpot(Corner* c, Look* l) {
    int n; const Spot* s = Spots(&n);
    const int i = (SpotIndex(*c, *l) + 1) % n;   // a spot of one's own (-1) goes to the first
    *c = s[i].corner;
    if (*c == CUSTOM) { l->x = s[i].x; l->y = s[i].y; }
}

/// An arrow while moving: Pip goes `dx`, `dy` (of the screen) from where it is drawn now and
/// becomes CUSTOM. From the edge it stays at the edge rather than drifting off past it, so the
/// next arrow the other way moves it at once. Off: it comes back bottom right first.
inline void Nudge(Corner* c, Look* l, float aspect, float dx, float dy) {
    if (*c == OFF) *c = BOTTOM_RIGHT;
    const Box b = Place(*c, aspect, *l);
    *c = CUSTOM;
    l->x = b.x0 + b.w * 0.5f;
    l->y = b.y0 + b.h;
    l->x = std::fmax(0.0f, std::fmin(1.0f, l->x + dx));
    l->y = std::fmax(0.0f, std::fmin(1.0f, l->y + dy));
    const Box nb = Place(CUSTOM, aspect, *l);      // and back to where it is drawn
    l->x = nb.x0 + nb.w * 0.5f;
    l->y = nb.y0 + nb.h;
}

}  // namespace petride
