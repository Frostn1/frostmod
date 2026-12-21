// mybikeswap_view.h: base64, the presence body and which offers in an answer are used.
#include "../src/mybikeswap_view.h"

#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main() {
    using namespace mybikeswap;
    for (const char* s : {"", "a", "ab", "abc", "abcd", "\xff\x00\x10"}) CHECK(Unbase64(Base64(s)) == s);
    CHECK(Base64("hello") == "aGVsbG8=");
    CHECK(Unbase64("aGVsbG8") == "hello");
    CHECK(Unbase64("a$b").empty());

    CHECK(PresenceBody("Creste \"test\"", "Hawkstone", {"FF011000010CC1FEC1", "FF0110000100ABCDEF"}) ==
          "{\"server\":\"Creste \\\"test\\\"\",\"track\":\"Hawkstone\",\"roster\":[\"FF011000010CC1FEC1\",\"FF0110000100ABCDEF\"]}");

    const std::string key = Base64(std::string(40, '\x07'));
    const std::string body = std::string("{\"ttl\":300,\"keys\":[") +
        "{\"owner\":\"FF0110000100ABCDEF\",\"bike\":\"MX2OEM_2023_KTM_250_SX-F\",\"files\":[" +
        "{\"name\":\"model.edf.mxbsecure\",\"size\":195221280,\"asset_id\":\"model\",\"viewkey\":\"" + key + "\",\"expires_at\":1766000000}," +
        "{\"name\":\"model_shadow.edf.mxbsecure\",\"size\":10,\"asset_id\":\"shadow\",\"viewkey\":\"" + key + "\",\"expires_at\":1766000000}," +
        "{\"name\":\"evil.dlo\",\"size\":1,\"asset_id\":\"x\",\"viewkey\":\"" + key + "\",\"expires_at\":1}]}," +
        "{\"owner\":\"ff0110000100abcdef\",\"bike\":\"X\",\"files\":[]}," +                         // lower-case GUID
        "{\"owner\":\"FF0110000100ABCDE0\",\"bike\":\"..\\\\..\\\\x\",\"files\":[]}," +              // a path for a bike
        "{\"owner\":\"FF0110000100ABCDE1\",\"bike\":\"Y\",\"files\":[{\"name\":\"model_s.edf.mxbsecure\",\"viewkey\":\"" + key + "\",\"expires_at\":5}]}" +   // no model
        "]}";
    const auto offers = ParseOffers(body);
    CHECK(offers.size() == 1);
    if (offers.size() == 1) {
        CHECK(offers[0].owner == "FF0110000100ABCDEF");
        CHECK(offers[0].bike == "MX2OEM_2023_KTM_250_SX-F");
        CHECK(offers[0].files.size() == 2);
        CHECK(!offers[0].files[0].shadow && offers[0].files[1].shadow);
        CHECK(offers[0].files[0].key == std::string(40, '\x07'));
        CHECK(offers[0].files[0].expires == 1766000000ull && offers[0].files[0].size == 195221280ull);
    }
    CHECK(ParseOffers("not json").empty());
    CHECK(ParseOffers("{\"keys\":[{\"owner\":1}]}").empty());
    std::printf(g_fail ? "%d failed\n" : "ok\n", g_fail);
    return g_fail != 0;
}
