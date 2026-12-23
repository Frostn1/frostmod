// animate_print.h - how animate.dlo finds a screen's texture without its name: a print of its
// picture. The game hands GL pixels, never a name, so animate.ini keeps the print and each upload is
// compared with it. Also the reader that gets names and pictures out of a model's .edf, for the
// picker and for an animate.ini written by hand. Pure C++; tests/animate_test.cpp.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace animate {

/// The mean colour of each cell of an 8 x 8 grid, the picture's top row first. Means survive the
/// game's texture-quality downscale; single pixels don't.
struct Print {
    static constexpr int kGrid = 8, kBytes = kGrid * kGrid * 3;
    int w = 0, h = 0;
    uint8_t c[kBytes] = {};
    bool valid() const { return w > 0 && h > 0; }
};

/// `bgr`: blue first. `bottomFirst`: the pixels' first row is the picture's bottom.
inline Print MakePrint(const uint8_t* px, int w, int h, int bpp, size_t stride, bool bgr, bool bottomFirst) {
    Print p;
    p.w = w, p.h = h;
    constexpr int G = Print::kGrid, kSide = 32;   // at most 32 x 32 samples a cell: 0.2 ms for any size
    for (int gy = 0; gy < G; ++gy)
        for (int gx = 0; gx < G; ++gx) {
            const int x0 = gx * w / G, x1 = (gx + 1) * w / G, y0 = gy * h / G, y1 = (gy + 1) * h / G;
            const int nx = x1 - x0 < kSide ? x1 - x0 : kSide, ny = y1 - y0 < kSide ? y1 - y0 : kSide;
            uint32_t sum[3] = {};
            for (int j = 0; j < ny; ++j) {
                const int y = y0 + int((2 * int64_t(j) + 1) * (y1 - y0) / (2 * ny));
                const uint8_t* row = px + size_t(bottomFirst ? h - 1 - y : y) * stride;
                for (int i = 0; i < nx; ++i) {
                    const uint8_t* s = row + size_t(x0 + int((2 * int64_t(i) + 1) * (x1 - x0) / (2 * nx))) * bpp;
                    for (int k = 0; k < 3; ++k) sum[k] += s[bgr ? 2 - k : k];
                }
            }
            for (int k = 0; k < 3 && nx * ny; ++k) p.c[(gy * G + gx) * 3 + k] = uint8_t((sum[k] + nx * ny / 2) / (nx * ny));
        }
    return p;
}

/// The mean difference per channel, 0..255; 255 for another shape. `flip`: b upside down.
inline double Diff(const Print& a, const Print& b, bool flip = false) {
    if (!a.valid() || !b.valid() || int64_t(a.w) * b.h != int64_t(a.h) * b.w) return 255;
    constexpr int G = Print::kGrid;
    int sum = 0;
    for (int y = 0; y < G; ++y)
        for (int i = 0; i < G * 3; ++i) sum += std::abs(int(a.c[y * G * 3 + i]) - int(b.c[(flip ? G - 1 - y : y) * G * 3 + i]));
    return double(sum) / Print::kBytes;
}

/// Two prints this close are one picture, loaded at whatever size.
constexpr double kSamePicture = 2.0;

/// One colour all over: any other flat texture of that colour has the same print, so the part's
/// triangle count has to agree too.
inline bool Flat(const Print& p) {
    for (int k = 0; k < 3; ++k) {
        int lo = 255, hi = 0;
        for (int i = k; i < Print::kBytes; i += 3) lo = p.c[i] < lo ? p.c[i] : lo, hi = p.c[i] > hi ? p.c[i] : hi;
        if (hi - lo > 2) return false;
    }
    return true;
}

/// "512x256 1a2b3c..."
inline std::string PrintText(const Print& p) {
    std::string s = std::to_string(p.w) + "x" + std::to_string(p.h) + " ";
    for (uint8_t b : p.c) s += "0123456789abcdef"[b >> 4], s += "0123456789abcdef"[b & 15];
    return s;
}
inline bool ParsePrint(const std::string& v, Print* out) {
    Print p;
    int at = 0;
    if (std::sscanf(v.c_str(), "%dx%d %n", &p.w, &p.h, &at) != 2 || !p.valid() || v.size() != size_t(at) + Print::kBytes * 2) return false;
    for (int i = 0; i < Print::kBytes * 2; ++i) {
        const char ch = v[size_t(at) + i];
        const int n = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (n < 0) return false;
        p.c[i / 2] = uint8_t(p.c[i / 2] << 4 | n);
    }
    *out = p;
    return true;
}

/// Raw DEFLATE (RFC 1951). False unless it fills `out` exactly.
inline bool Inflate(const uint8_t* in, size_t n, std::vector<uint8_t>& out, size_t want) {
    constexpr int kFast = 10;
    struct Huff {
        uint16_t count[16], symbol[288], fast[1 << kFast];   // fast: symbol << 4 | length, 0 for a longer code
        void build(const uint8_t* len, int num) {
            std::memset(this, 0, sizeof(*this));
            for (int i = 0; i < num; ++i) ++count[len[i]];
            count[0] = 0;
            uint16_t offs[16] = {}, next[16] = {};
            for (int i = 1; i < 15; ++i) offs[i + 1] = uint16_t(offs[i] + count[i]);
            for (int i = 1, code = 0; i < 16; ++i) code = (code + count[i - 1]) << 1, next[i] = uint16_t(code);
            for (int i = 0; i < num; ++i) {
                const int l = len[i];
                if (!l) continue;
                symbol[offs[l]++] = uint16_t(i);
                const uint32_t code = next[l]++;
                if (l > kFast) continue;
                uint32_t r = 0;   // codes come first bit first
                for (int b = 0; b < l; ++b) r |= (code >> b & 1) << (l - 1 - b);
                for (; r < 1u << kFast; r += 1u << l) fast[r] = uint16_t(i << 4 | l);
            }
        }
    };
    size_t at = 0, size = 0;
    uint64_t hold = 0;
    int bits = 0;
    bool bad = false;
    auto fill = [&] { while (bits <= 56 && at < n) hold |= uint64_t(in[at++]) << bits, bits += 8; };
    auto take = [&](int k) {
        if (bits < k) fill();
        if (bits < k) { bad = true; return 0u; }
        const uint32_t v = uint32_t(hold & ((1ull << k) - 1));
        hold >>= k, bits -= k;
        return v;
    };
    auto decode = [&](const Huff& h) {
        if (bits < 15) fill();
        if (const int f = h.fast[hold & ((1 << kFast) - 1)]) {
            if ((f & 15) > bits) return -1;
            hold >>= f & 15, bits -= f & 15;
            return f >> 4;
        }
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= int(take(1));
            if (bad) return -1;
            const int c = h.count[len];
            if (code - c < first) return int(h.symbol[index + (code - first)]);
            index += c, first += c, first <<= 1, code <<= 1;
        }
        return -1;
    };
    static const uint16_t lbase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lext[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dbase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dext[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    out.resize(want);
    Huff lit, dist;
    for (bool last = false; !last;) {
        last = take(1) != 0;
        const uint32_t type = take(2);
        if (bad || type == 3) return false;
        if (type == 0) {
            take(bits & 7);
            const uint32_t len = take(16), nlen = take(16);
            if (bad || (len ^ 0xFFFF) != nlen || size + len > want) return false;
            for (uint32_t i = 0; i < len; ++i) out[size++] = uint8_t(take(8));
            if (bad) return false;
            continue;
        }
        uint8_t len[320] = {};
        if (type == 1) {
            for (int i = 0; i < 288; ++i) len[i] = uint8_t(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
            lit.build(len, 288);
            std::memset(len, 5, 30);
            dist.build(len, 30);
        } else {
            static const uint8_t order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = int(take(5)) + 257, ndist = int(take(5)) + 1, ncode = int(take(4)) + 4;
            if (bad || nlen > 286 || ndist > 30) return false;
            for (int i = 0; i < ncode; ++i) len[order[i]] = uint8_t(take(3));
            dist.build(len, 19);
            std::memset(len, 0, sizeof(len));
            for (int i = 0; i < nlen + ndist;) {
                const int s = decode(dist);
                if (s < 0 || s > 18 || (s == 16 && !i)) return false;
                if (s < 16) { len[i++] = uint8_t(s); continue; }
                const uint8_t prev = s == 16 ? len[i - 1] : uint8_t(0);
                int rep = s == 16 ? 3 + int(take(2)) : s == 17 ? 3 + int(take(3)) : 11 + int(take(7));
                if (i + rep > nlen + ndist) return false;
                while (rep--) len[i++] = prev;
            }
            lit.build(len, nlen);
            dist.build(len + nlen, ndist);
        }
        for (;;) {
            const int s = decode(lit);
            if (s < 0 || s > 285) return false;
            if (s < 256) {
                if (size >= want) return false;
                out[size++] = uint8_t(s);
                continue;
            }
            if (s == 256) break;
            const size_t run = lbase[s - 257] + take(lext[s - 257]);
            const int ds = decode(dist);
            if (ds < 0 || ds > 29) return false;
            const size_t back = dbase[ds] + take(dext[ds]);
            if (bad || back > size || size + run > want) return false;
            const uint8_t* from = out.data() + size - back;
            uint8_t* to = out.data() + size;
            for (size_t i = 0; i < run; ++i) to[i] = from[i];
            size += run;
        }
    }
    return size == want;
}

/// A colour texture in a model: its name and its picture's print.
struct Named {
    std::string name;
    Print print;
};

/// Every colour texture of an .edf, calling `found(Named)`. A record is the name (100 bytes), type
/// (0 colour), width, height, the pixels' MD5 (16), 0, the size, 0, 0, then RGBA rows, the picture's
/// bottom first, as raw DEFLATE. Found by that shape; a locked model has none.
template <class F>
inline void EdfTextures(const uint8_t* b, size_t n, F found) {
    auto u32 = [&](size_t at) { uint32_t v; std::memcpy(&v, b + at, 4); return v; };
    auto side = [](uint32_t v) { return v >= 4 && v <= 8192 && !(v & (v - 1)); };
    std::vector<uint8_t> px;
    for (size_t at = 100; at + 44 < n; ++at) {
        // the cheap test first: a small type, then two powers of two
        if (b[at + 1] || b[at + 2] || b[at + 3] || b[at] > 15 || b[at + 6] || b[at + 7] || b[at + 10] || b[at + 11]) continue;
        const uint32_t w = u32(at + 4), h = u32(at + 8);
        if (!side(w) || !side(h) || u32(at + 28) || u32(at + 36) || u32(at + 40)) continue;
        const uint32_t size = u32(at + 32);
        if (size <= 8 || size - 8 > n - at - 44) continue;
        const char* name = (const char*)b + at - 100;
        size_t len = 0;
        while (len < 100 && name[len] >= 32 && name[len] < 127) ++len;
        if (!len || len == 100 || name[len]) continue;
        if (b[at] == 0) {
            if (!Inflate(b + at + 44, size - 8, px, size_t(w) * h * 4)) continue;
            Named t;
            t.name.assign(name, len);
            t.print = MakePrint(px.data(), int(w), int(h), 4, size_t(w) * 4, false, true);
            found(t);
        }
        at += 43 + size - 8;   // on to the next record
    }
}

}  // namespace animate
