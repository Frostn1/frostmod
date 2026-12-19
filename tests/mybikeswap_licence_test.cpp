// The licence check in src/mybikeswap_licence.h against the platform's test vector
// (LICENCE-FORMAT.md): signed with a throwaway key, never the production one.
#include "../src/mybikeswap_licence.h"

#include <cstdio>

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

using mybikeswap::LicenceProblem;

static const uint8_t kKey[32] = {0x69, 0x9f, 0xe6, 0x20, 0x12, 0x26, 0xde, 0xad, 0x1d, 0xcf, 0xbb,
                                 0x7a, 0x6d, 0x65, 0xa4, 0x6e, 0x75, 0x95, 0xec, 0x60, 0x3e, 0xa7,
                                 0x88, 0x82, 0x63, 0x85, 0x06, 0xe8, 0x74, 0x3f, 0xb9, 0x5d};
static const std::string kFile =
    "MXBLIC=1\nproduct=mybikeswap\nsteamid=76561198000000042\norder=ord_0123456789abcdef\n"
    "issued=2026-12-19T18:00:00.000Z\nsig=d6bb2b623f6a4856afa6bb712c76935d029d1cf2ceeb2bf736c37644adb1abfc"
    "d4f5129ee735b1ab90de8033460c7965efdccf3659c98cf1342b43d43089dd05\n";

static std::string Swapped(std::string s, const std::string& from, const std::string& to) {
    return s.replace(s.find(from), from.size(), to);
}

int main() {
    const char* p = LicenceProblem(kFile, kKey, 76561198000000042ull);
    CHECK(!p, "the test vector must unlock: %s", p);
    p = LicenceProblem(kFile, kKey, 76561198000000043ull);
    CHECK(p && strstr(p, "another Steam account"), "another account: %s", p ? p : "unlocked");
    p = LicenceProblem(Swapped(kFile, "000000042", "000000043"), kKey, 76561198000000043ull);
    CHECK(p && strstr(p, "not issued"), "edited steamid: %s", p ? p : "unlocked");
    uint8_t other[32];
    memcpy(other, kKey, 32);
    other[0] ^= 1;
    CHECK(LicenceProblem(kFile, other, 76561198000000042ull), "a different key must not unlock");
    CHECK(LicenceProblem(Swapped(kFile, "\n", "\r\n"), kKey, 76561198000000042ull), "CRLF changes the signed bytes");
    CHECK(LicenceProblem(kFile.substr(0, kFile.size() - 1), kKey, 76561198000000042ull), "missing final LF");
    CHECK(LicenceProblem("", kKey, 76561198000000042ull), "empty file");
    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
