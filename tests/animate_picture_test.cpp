// A creator's own PNG or GIF on a screen, read by the plugin's own code (DecodePicture in src/animate.cpp) through
// Windows' decoder. Any rider with the bike loads the file, so an odd one must never take the game down.
#include "../src/animate.cpp"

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

static std::string U16(int v) { return {char(v & 255), char(v >> 8)}; }

/// A w x h frame at (left, top), all of colour `c`, cleared again before the next one (disposal 2).
static std::string GifFrame(int left, int top, int w, int h, int c) {
    std::string s = std::string("\x21\xF9\x04\x08", 4) + U16(10) + std::string(2, '\0');
    s += "\x2C" + U16(left) + U16(top) + U16(w) + U16(h) + std::string(1, '\0') + "\x02";
    std::string data;   // 3-bit codes: 4 clears the table, 5 ends; a clear every two pixels keeps them 3 bits wide
    uint32_t hold = 0;
    int bits = 0;
    auto put = [&](int code) {
        for (hold |= uint32_t(code) << bits, bits += 3; bits >= 8; bits -= 8, hold >>= 8) data += char(hold & 255);
    };
    for (int i = 0; i < w * h; ++i) {
        if (i % 2 == 0) put(4);
        put(c);
    }
    put(5);
    if (bits) data += char(hold);
    return s + char(data.size()) + data + std::string(1, '\0');
}

static std::string Gif(int w, int h, const std::string& frames) {
    // four colours: black, red, green, blue
    return "GIF89a" + U16(w) + U16(h) + std::string("\x91\0\0", 3) + std::string("\0\0\0\xFF\0\0\0\xFF\0\0\0\xFF", 12) + frames + "\x3B";
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    {
        Live l;
        const bool ok = DecodePicture(Gif(8, 8, GifFrame(0, 0, 8, 8, 1) + GifFrame(2, 2, 4, 4, 2)), l);
        CHECK(ok && l.frames.size() == 2, "a GIF with two frames");
        if (ok && l.frames.size() == 2) {
            CHECK(l.frames[0].px[0] == 255, "the first is red");
            const uint8_t* mid = &l.frames[1].px[(3 * 8 + 3) * 4];
            CHECK(l.frames[1].px[0] == 0 && mid[0] == 0 && mid[1] == 255, "cleared, then a green square on the second");
        }
    }
    std::printf("a frame outside the picture\n");
    {
        Live l;
        DecodePicture(Gif(8, 8, GifFrame(0, 0, 8, 8, 1) + GifFrame(100, 2, 4, 4, 2) + GifFrame(0, 0, 8, 8, 3)), l);
        std::printf("%zu frames read\n", l.frames.size());
        CHECK(!l.frames.empty() && l.frames[0].px[0] == 255, "the frames that fit are still there");
    }
    {
        Live l;
        DecodePicture(Gif(8, 8, GifFrame(6, 6, 4, 4, 1) + GifFrame(0, 0, 8, 8, 2)), l);
        CHECK(l.frames.size() == 2, "a frame over the edge is cut there");
    }
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
