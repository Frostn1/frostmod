// riders.txt (src/mybikeswap_riders.h): what a broadcaster writes, and what is left out.
#include "../src/mybikeswap_riders.h"
#include <cstdio>

static int g_fail;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++g_fail; } } while (0)

int main() {
    std::vector<std::string> bad;
    const auto r = mybikeswap::ParseRiders(
        "\xEF\xBB\xBF# race 4\r\n"
        "FF011000010CC1FEC1, Tomac\\model.edf.mxbsecure, Tomac\\model_shadow.edf.mxbsecure\r\n"
        "  ff0110000100abcdef ,\"C:/swaps/Rider Two/model.edf\",\"C:/swaps/Rider Two/model_s.edf\"\r\n"
        "\r\n"
        "FF0110000100ABCDE0,Three\\model.edf\r\n"
        "FF01,Short\\model.edf\r\n"
        "FF0110000100ABCDE1\r\n"
        "FF0110000100ABCDE2, , x.edf", "M:\\mods\\My Bike Swap", bad);
    CHECK(r.size() == 3);
    CHECK(bad.size() == 3 && bad[0].find("line 6 ") != std::string::npos);
    CHECK(r[0].guid == "FF011000010CC1FEC1" && r[0].modelLocked && r[0].shadowLocked);
    CHECK(r[0].model == "M:\\mods\\My Bike Swap\\Tomac\\model.edf");
    CHECK(r[0].shadow == "M:\\mods\\My Bike Swap\\Tomac\\model_shadow.edf");
    CHECK(r[1].guid == "FF0110000100ABCDEF" && !r[1].modelLocked && r[1].model == "C:\\swaps\\Rider Two\\model.edf");
    CHECK(r[1].shadow == "C:\\swaps\\Rider Two\\model_s.edf");
    CHECK(r[2].shadow.empty());
    printf(g_fail ? "%d failed\n" : "ok\n", g_fail);
    return g_fail != 0;
}
