// Paint sync without MXB App (src/paintsync.h): what is published, what a join answer yields, and
// which destinations another rider may put a file at.

#include "../src/paintsync.h"

#include <cstdio>
#include <string>

using namespace frostmod::paintsync;

static int g_failures = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n");                                                  \
        }                                                                       \
    } while (0)

static const std::string kA(64, 'a');
static const std::string kB(64, 'b');

int main() {
    // The look: [paint] only, the bike being ridden first, empty rows left out.
    {
        const std::string ini =
            "[info]\r\nbikeid=KTM450\r\n[paint]\r\nYZ250=Blue\r\nKTM450=Red Bull v2\r\nCR125=\r\n"
            "[helmet_paint]\r\nKTM450=Glory\r\n";
        const auto rows = BikePaints(ini, "ktm450");
        CHECK(rows.size() == 2, "%zu rows, want 2 (the empty CR125 row and other sections are not paints)", rows.size());
        CHECK(rows.size() == 2 && rows[0].first == "KTM450" && rows[0].second == "Red Bull v2",
              "the bike being ridden is not first");
        CHECK(BikePaintRel("KTM450", "Red Bull v2") == "bikes/KTM450/paints/Red Bull v2.pnt", "rel dest shape");
    }

    // Another rider's destination: below mods\, a .pnt, nothing Windows would reinterpret.
    CHECK(SafeRelDest("bikes/KTM450/paints/Red.pnt") == "bikes\\KTM450\\paints\\Red.pnt", "a plain bike paint");
    for (const char* bad : {"../../mxbikes.ini", "bikes/../../x.pnt", "/bikes/a.pnt", "C:/x/a.pnt", "a.pnt",
                            "bikes\\KTM\\paints\\a.pnt", "bikes/KTM/paints/a.exe", "bikes//a.pnt",
                            "bikes/KTM./a.pnt", "bikes/K:TM/a.pnt", "bikes/KTM/a.pnt "}) {
        CHECK(SafeRelDest(bad).empty(), "%s was accepted", bad);
    }

    // The join answer: the room key, what to upload, and every other rider's paints (view-only
    // ones skipped, and a brace or the key in a rider's name not splitting anything).
    {
        const std::string doc =
            "{\"server\":\"name:gi lab\",\"missing\":[\"" + kA + "\",\"nope\"],\"riders\":["
            "{\"riderName\":\"Rig {\\\"paints\\\":[\",\"guid\":null,\"joinedAt\":1,\"paints\":["
            "{\"slot\":\"paint\",\"fileName\":\"Blue.pnt\",\"sha256\":\"" + kB + "\",\"size\":5,"
            "\"relDest\":\"bikes/YZ250/paints/Blue.pnt\"},"
            "{\"slot\":\"helmet_paint\",\"fileName\":\"V.pnt\",\"sha256\":\"" + kA + "\",\"size\":5,"
            "\"relDest\":\"rider/helmets/H/paints/V.pnt\",\"viewOnly\":true}]}],"
            "\"room\":\"/v1/paintsync/room?server=name%3Agi%20lab\"}";
        Joined j;
        CHECK(ParseJoined(doc, j), "a join answer did not parse");
        CHECK(j.server == "name:gi lab", "server %s", j.server.c_str());
        CHECK(j.missing.size() == 1 && j.missing[0] == kA, "missing: %zu", j.missing.size());
        CHECK(j.theirs.size() == 1 && j.theirs[0].sha256 == kB && j.theirs[0].relDest == "bikes/YZ250/paints/Blue.pnt",
              "theirs: %zu (a view-only paint must never be fetched)", j.theirs.size());
        CHECK(!ParseJoined("{\"error\":\"too many\"}", j), "an error body parsed as a join");
    }

    // The body the control plane validates (bikeRows): one paint slot per bike.
    {
        const std::string body = JoinBody("GI \"Lab\"", "Rig A", {{"KTM450", "Red.pnt", kA, "bikes/KTM450/paints/Red.pnt", 5}});
        CHECK(body == "{\"server\":{\"name\":\"GI \\\"Lab\\\"\"},\"riderName\":\"Rig A\",\"bikes\":[{\"bikeId\":\"KTM450\","
                      "\"paints\":[{\"slot\":\"paint\",\"fileName\":\"Red.pnt\",\"sha256\":\"" + kA +
                      "\",\"size\":5,\"relDest\":\"bikes/KTM450/paints/Red.pnt\"}]}]}",
              "join body: %s", body.c_str());
    }

    // Never over the player's own file; over our own one only when the grid moved on.
    CHECK(Decide(false, "", "", kA) == Action::Fetch, "a missing file is fetched");
    CHECK(Decide(true, kA, "", kA) == Action::Have, "an identical file is kept as is");
    CHECK(Decide(true, kB, "", kA) == Action::KeepYours, "the player's own file was replaced");
    CHECK(Decide(true, kB, kA, kA) == Action::KeepYours, "a file changed since we wrote it is the player's now");
    CHECK(Decide(true, kB, kB, kA) == Action::Fetch, "our own older variant was not replaced");

    // The manifest round-trips and drops anything it would not write.
    {
        const auto m = ParseManifest(kA + "\tbikes/KTM450/paints/Red.pnt\r\n" + kB + "\t../evil.pnt\njunk\n");
        CHECK(m.size() == 1 && m.at("bikes/KTM450/paints/Red.pnt") == kA, "manifest: %zu", m.size());
        CHECK(ParseManifest(FormatManifest(m)) == m, "manifest does not round-trip");
    }

    // The install key: the shape the control plane takes, and a v4 UUID minted from any bytes.
    {
        const unsigned char ones[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        const std::string key = FormatInstallKey(ones);
        CHECK(IsInstallKey(key), "%s is not an install key", key.c_str());
        CHECK(!IsInstallKey("0f8fad5b-d9cb-069f-a165-70867728950e"), "version 0 accepted");
        CHECK(!IsInstallKey("0f8fad5b-d9cb-469f-c165-70867728950e"), "variant c accepted");
    }

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("paintsync: all checks passed\n");
    return g_failures ? 1 : 0;
}
