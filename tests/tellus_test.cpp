#include "../src/tellus.h"
#include <cstdio>

static int failures;
#define CHECK(x, ...) do { if (!(x)) { ++failures; std::printf("FAIL %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
using namespace tellus;

static void Patching() {
    std::string s = "#version 110\nuniform sampler2D mask;void main(){gl_FragColor=vec4(1.0);}";
    CHECK(Patch(s, false), "a terrain source refused");
    CHECK(s.find("void rut_game_main(){") != std::string::npos && s.find("rut_game_main();") != std::string::npos,
          "the game's main is not run from ours");
    CHECK(s.find("void main(){") == s.rfind("void main(){"), "two mains");
    std::string twice = "void main(){}void main(){}";
    CHECK(!Patch(twice, false) && twice == "void main(){}void main(){}", "an ambiguous source was patched");
}

static void Encoding() {
    // A trench along z, 3 cells wide, 0.10 m deep, on a 0.25 m grid; 1 layer unit = 1 mm.
    const int n = 9;
    int32_t dfm[n * n] = {};
    for (int r = 0; r < n; ++r) for (int c = 3; c <= 5; ++c) dfm[r * n + c] = c == 4 ? 100 : 50;
    uint8_t mid[4], wall[4], far[4];
    EncodeCell(dfm, n, n, 4, 4, 0.001f, 0.25f, 0.25f, mid);
    EncodeCell(dfm, n, n, 3, 4, 0.001f, 0.25f, 0.25f, wall);
    EncodeCell(dfm, n, n, 0, 4, 0.001f, 0.25f, 0.25f, far);
    CHECK(mid[2] > 128 + 20, "dug cell not stored deeper than flat (%d)", mid[2]);
    CHECK(wall[0] > 128 && mid[0] == 128, "wall slope along x wrong (wall %d, middle %d)", wall[0], mid[0]);
    CHECK(far[3] == 0 && wall[3] == 255, "wear wrong (far %d, wall %d)", far[3], wall[3]);
}

static void Orientation() {
    int c, r;
    CellFor(0, 1, 2, 10, c, r); CHECK(c == 1 && r == 2, "identity");
    CellFor(3, 1, 2, 10, c, r); CHECK(c == 8 && r == 7, "both mirrored");
    CellFor(4, 1, 2, 10, c, r); CHECK(c == 2 && r == 1, "swapped");
    for (int o = 0; o < 8; ++o) {
        int tc, tr;
        CellFor(o, 1, 2, 10, c, r);
        TexelFor(o, c, r, 10, tc, tr);
        CHECK(tc == 1 && tr == 2, "TexelFor does not undo CellFor for orient %d", o);
    }
}

static void Ini() {
    const Config c = ParseIni("; comment\r\nshow=0\r\norient=5\r\n");
    CHECK(!c.show && c.orient == 5 && !c.debug, "tellus.ini not read (show %d orient %d)", c.show, c.orient);
    CHECK(ParseIni("").show && ParseIni("").keep, "no ini changes the game");
    const std::string prof = "[x]\r\ntesting_deformation_scale=0.080000\r\nshow_HUD=0\r\n";
    CHECK(SetLine(prof, "testing_deformation_scale", "1.500000") == "[x]\r\ntesting_deformation_scale=1.500000\r\nshow_HUD=0\r\n",
          "profile line not replaced in place");
    CHECK(SetLine("show=1\n", "keep", "0") == "show=1\nkeep=0\n", "missing key not added");
    CHECK(LineValue(prof, "show_HUD") == "0" && DepthIndex(1.4f) == 4, "profile value or depth step wrong");
}

int main() {
    Ini();
    Patching();
    Encoding();
    Orientation();
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("tellus: all passed\n");
    return 0;
}
