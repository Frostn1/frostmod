// tellus.h - Tellus: the game's own ruts, drawn so they read. Trench walls lit by the sun,
// churned dirt in the trench, packed dirt on the line. tellus.dlo in <MX Bikes>\plugins.
//
// The game already digs the track: each terrain slot carries a rut layer (track +0x7A8, one
// int32 per heightfield cell, 16.16 fixed in the grid's height units, positive = dug), the
// physics rides it and the server syncs it. What it does not do is shade it: the terrain
// shaders light the ground with one per-vertex term and a tiled texture, so a trench the bike
// sits in reads as a faint dip. Tellus copies that layer once a second into a texture laid over
// the terrain (the same gl_TexCoord[0] the game's own terrain mask uses), and the terrain
// fragment shaders get a few lines appended that light the trench walls from the layer's slope
// and darken the dug dirt. Nothing is written into the game; the geometry stays the game's.
//
// Pure C++ here (tests/tellus_test.cpp); the plugin is tellus.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace tellus {

// The value of `key=` on a line of its own in `text`, or "".
inline std::string LineValue(const std::string& text, const char* key) {
    const std::string k = std::string(key) + "=";
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        if (text.compare(at, k.size(), k) == 0) {
            std::string v = text.substr(at + k.size(), end - at - k.size());
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
            return v;
        }
        at = end + 1;
    }
    return "";
}

// `text` with `key=value`: the line replaced where it is, else added at the end. Every other line
// stays as it was, so a hand-edited file or the game's own profile.ini keeps its order.
inline std::string SetLine(const std::string& text, const char* key, const std::string& value) {
    const std::string k = std::string(key) + "=";
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        if (text.compare(at, k.size(), k) == 0) {
            const size_t stop = end > at && text[end - 1] == '\r' ? end - 1 : end;
            return text.substr(0, at) + k + value + text.substr(stop);
        }
        at = end + 1;
    }
    const bool crlf = text.find("\r\n") != std::string::npos;
    std::string out = text;
    if (!out.empty() && out.back() != '\n') out += crlf ? "\r\n" : "\n";
    return out + k + value + (crlf ? "\r\n" : "\n");
}

// tellus.ini beside the plugin, re-read while the game runs; the menu (F6) writes it.
struct Config {
    bool show = true;     // show=0: the game's own ground, for an A/B in one session
    bool keep = true;     // keep=0: every session starts on a fresh track (the saved ruts removed)
    bool debug = false;   // debug=1: dug ground red, raised green (read at game start only)
    int  orient = 0;      // orient=0..7: bit 0 mirror columns, bit 1 mirror rows, bit 2 swap
};

inline Config ParseIni(const std::string& text) {
    Config c;
    const std::string show = LineValue(text, "show"), keep = LineValue(text, "keep");
    c.show = show != "0";
    c.keep = keep != "0";
    c.debug = LineValue(text, "debug") == "1";
    c.orient = std::atoi(LineValue(text, "orient").c_str()) & 7;
    return c;
}

// Rut depth is the game's own Testing deformation (testing_deformation_scale in the profile):
// how hard the wheels dig. 0.08 is the game's default.
constexpr float kDepths[] = {0.08f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f};
constexpr int   kDepthCount = int(sizeof(kDepths) / sizeof(kDepths[0]));
inline int DepthIndex(float scale) {
    int best = 0;
    for (int i = 1; i < kDepthCount; ++i)
        if (std::fabs(kDepths[i] - scale) < std::fabs(kDepths[best] - scale)) best = i;
    return best;
}

// The game's terrain fragment shaders (the ones that sample the whole-terrain `mask` at
// gl_TexCoord[0].st), as mxbikes.exe beta21e passes them: FNV-1a 64 and length, like
// shaderup's table.
struct Terrain { uint64_t hash; uint32_t len; };
inline const Terrain* TerrainTable(size_t* n) {
    static const Terrain t[] = {
        {0x7cc97b44c7d90876ull, 684},  {0x11f71c7e9543ee2full, 788},  {0xa7f04a545e20ff08ull, 842},
        {0x769fc7a015a49bd5ull, 946},  {0x4e2a1b0d70610225ull, 853},  {0xec0885b4ca6523acull, 957},
        {0x7a9253a6859d9865ull, 994},  {0xbe06e071bd70a292ull, 1098}, {0x97b8aa352dbe8d2aull, 1478},
        {0xcc7a3a75286861ffull, 1582},
    };
    *n = sizeof(t) / sizeof(t[0]);
    return t;
}
inline bool IsTerrain(uint64_t hash, size_t len) {
    size_t n = 0;
    const Terrain* t = TerrainTable(&n);
    for (size_t i = 0; i < n; ++i)
        if (t[i].hash == hash && t[i].len == len) return true;
    return false;
}

constexpr int   kUnit   = 15;     // texture unit the layer sits on; the game uses the first few
constexpr int   kGrid   = 2049;   // cells a side, as every track's .dfm has it
constexpr float kRangeM = 0.5f;   // depth stored: +-0.5 m
constexpr float kSlope  = 2.0f;   // slope stored: +-2 (63 degrees)

// The sampler is declared last and named to sort last, so a driver that hands out locations in
// either order puts it after every uniform the game already holds a location for (a late-start
// relink refuses one that moves).
// The game's main() renamed, and a main() that runs it and then reworks its colour. The
// game's colour is un-fogged first so the sun term and the darkening act on the lit ground,
// then fogged again exactly as the game does it.
inline bool Patch(std::string& src, bool debug) {
    const char* kMain = "void main(){";
    const size_t at = src.find(kMain);
    if (at == std::string::npos || src.find(kMain, at + 1) != std::string::npos) return false;
    src.replace(at, std::strlen(kMain), "void rut_game_main(){");
    src += "uniform sampler2D zrut_layer;void main(){rut_game_main();"
           "vec4 r=texture2D(zrut_layer,gl_TexCoord[0].st*(2048.0/2049.0)+0.5/2049.0);"
           "if(r.a<0.004)return;";
    if (debug) {
        src += "float d=(r.b-0.5)*1.0;gl_FragColor.rgb=mix(gl_FragColor.rgb,d>0.0?vec3(1.0,0.0,0.0):vec3(0.0,1.0,0.0),"
               "0.35+0.65*clamp(abs(d)*20.0,0.0,1.0));}";
        return true;
    }
    src += "float d=(r.b-0.5)*" + std::to_string(2.0f * kRangeM) + ";"
           "vec2 g=(r.rg-0.5)*" + std::to_string(2.0f * kSlope) + ";"
           "vec3 L=normalize(gl_LightSource[0].position.xyz);"
           "float l0=max(dot(normalize(gl_NormalMatrix*vec3(0.0,1.0,0.0)),L),0.0);"
           "float l1=max(dot(normalize(gl_NormalMatrix*normalize(vec3(g.x,1.0,g.y))),L),0.0);"
           "float f=clamp(exp2(-gl_Fog.density*gl_FogFragCoord*1.442695),0.001,1.0);"
           "vec3 c=(gl_FragColor.rgb-gl_Fog.color.rgb*(1.0-f))/f;"
           "c*=(0.35+l1)/(0.35+l0);"
           "float churn=smoothstep(0.005,0.06,d)*r.a;"
           "float pk=r.a*(1.0-churn);"
           "c*=mix(vec3(1.0),vec3(0.60,0.54,0.48),churn);"
           "c*=1.0+0.10*pk;"
           "gl_FragColor.rgb=mix(gl_Fog.color.rgb,c,f);}";
    return true;
}

inline uint8_t Byte(float v01) { return uint8_t(std::lround(std::clamp(v01, 0.0f, 1.0f) * 255.0f)); }

// One cell of the layer as the texture holds it: R, G the depth's slope along world x and z,
// B the depth, A how worn (0 untouched: the shader leaves those pixels alone).
// `m` is metres per layer unit; `dx`, `dz` cell size in metres. Columns run +x and rows +z (fitted
// against a ridden line on Hawkstone: the dug cells sit under it only that way round).
inline void EncodeCell(const int32_t* dfm, int cols, int rows, int c, int r, float m, float dx, float dz,
                       uint8_t* out) {
    auto at = [&](int cc, int rr) {
        cc = std::clamp(cc, 0, cols - 1), rr = std::clamp(rr, 0, rows - 1);
        return float(dfm[size_t(rr) * cols + cc]) * m;
    };
    const float d  = at(c, r);
    const float gx = (at(c + 1, r) - at(c - 1, r)) / (2.0f * dx);
    const float gz = (at(c, r + 1) - at(c, r - 1)) / (2.0f * dz);
    float wear = 0;   // a cell next to a dug one is worn too, so the edge of a rut is not cut off
    for (int k = -1; k <= 1; ++k)
        for (int j = -1; j <= 1; ++j) wear = (std::max)(wear, std::fabs(at(c + j, r + k)));
    out[0] = Byte(0.5f + gx / (2.0f * kSlope));
    out[1] = Byte(0.5f + gz / (2.0f * kSlope));
    out[2] = Byte(0.5f + d / (2.0f * kRangeM));
    out[3] = Byte(wear / 0.01f);
}

// Texel (tc, tr) <- cell, per Config::orient.
inline void CellFor(int orient, int tc, int tr, int n, int& c, int& r) {
    c = tc, r = tr;
    if (orient & 4) std::swap(c, r);
    if (orient & 1) c = n - 1 - c;
    if (orient & 2) r = n - 1 - r;
}

// Cell (c, r) -> texel, the inverse of CellFor.
inline void TexelFor(int orient, int c, int r, int n, int& tc, int& tr) {
    tc = orient & 1 ? n - 1 - c : c;
    tr = orient & 2 ? n - 1 - r : r;
    if (orient & 4) std::swap(tc, tr);
}

}  // namespace tellus
