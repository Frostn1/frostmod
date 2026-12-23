// Which shadow meshes a swap stands in for (src/mybikeswap_shadow.h): a swap casts its own shadow, not the stock
// bike's (My Bike Swap 1.0.5).
#include "../src/mybikeswap_shadow.h"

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

using mybikeswap::ShadowStands;
using Stands = std::vector<std::pair<std::string, std::string>>;

static bool Is(const Stands& s, const Stands& want) {
    if (s.size() != want.size()) return false;
    for (size_t i = 0; i < s.size(); i++)
        if (s[i] != want[i]) return false;
    return true;
}

int main() {
    const std::string stock =
        "model\n{\n\tfile = model.edf\n}\nshadow\n{\n\tfile = 250xf_s.edf\n}\nambientshadow\n{\n\tfile = 250xf_as.edf\n}\n";

    // The 1.0.4 bug: the swap ships its shadow as ktm_s.edf / ktm_as.edf, gfx.cfg asks for 250xf_s / 250xf_as.
    CHECK(Is(ShadowStands({"model.edf", "ktm_s.edf", "ktm_as.edf", "gfx.cfg"}, &stock),
             {{"250xf_s.edf", "ktm_s.edf"}, {"250xf_as.edf", "ktm_as.edf"}}),
          "own shadow and ground shadow stand in for the names gfx.cfg asks for");

    // Locked files count, and stand in under their plain name.
    CHECK(Is(ShadowStands({"model.edf.mxbsecure", "ktm_s.edf.mxbsecure"}, &stock), {{"250xf_s.edf", "ktm_s.edf"}}),
          "a locked low model stands in");

    // The swap ships the asked-for name itself: nothing to do.
    CHECK(ShadowStands({"model.edf", "250XF_S.edf", "250xf_as.edf.mxbsecure", "ktm_s.edf"}, &stock).empty(),
          "names the swap has are read as they are");

    // No shadow mesh of its own (Tierra's KTM swap: model.edf + a gfx.cfg asking for model_shadow.edf): the swap's
    // model casts the shadow, not the stock bike's model_shadow.edf from the .pkz. The ground shadow stays stock.
    const std::string ktm = "chassis\n{\n\tmodel\n\t{\n\t\tfile = chassis.hrc\n\t}\n\tshadow\n\t{\n\t\tfile = "
                            "model_shadow.edf\n\t}\n}\nsteer\n{\n\tshadow\n\t{\n\t\tfile = model_shadow.edf\n\t\tname = "
                            "steer\n\t}\n}\n";
    CHECK(Is(ShadowStands({"model.edf", "gfx.cfg"}, &ktm), {{"model_shadow.edf", "model.edf"}}),
          "no own shadow mesh: the swap's model.edf casts it");
    CHECK(Is(ShadowStands({"model.edf", "gfx.cfg"}, &stock), {{"250xf_s.edf", "model.edf"}}),
          "no own shadow mesh, stock names: model.edf for the shadow, the ground shadow stays");
    CHECK(Is(ShadowStands({"MODEL.EDF.mxbsecure", "gfx.cfg"}, &ktm), {{"model_shadow.edf", "MODEL.EDF"}}),
          "a locked model.edf casts it too");
    CHECK(Is(ShadowStands({"model.edf"}, nullptr), {{"model_shadow.edf", "model.edf"}}),
          "no gfx.cfg, no shadow mesh: model.edf for the .pkz's model_shadow.edf");
    CHECK(ShadowStands({"bike.edf", "gfx.cfg"}, &ktm).empty(), "no model.edf: nothing to stand in");

    // No gfx.cfg: the .pkz's names the stock bikes' model_shadow.edf.
    CHECK(Is(ShadowStands({"model.edf", "bike_shadow.edf"}, nullptr), {{"model_shadow.edf", "bike_shadow.edf"}}),
          "no gfx.cfg: model_shadow.edf");

    // Same-line braces, CRLF, other blocks' files and paths are not shadows.
    const std::string crlf = "model {\r\n file = model_shadow.edf\r\n}\r\nshadow {\r\n FILE = low.edf \r\n}\r\n"
                             "ambientshadow\r\n{\r\nfile = ..\\other\\as.edf\r\n}\r\n";
    CHECK(Is(ShadowStands({"model.edf", "x_s.edf", "x_as.edf"}, &crlf), {{"low.edf", "x_s.edf"}}),
          "brace on the block's line, CRLF, a path is skipped");

    // Each name once.
    const std::string twice = "shadow\n{\nfile = a.edf\n}\nshadow\n{\nfile = A.edf\n}\n";
    CHECK(Is(ShadowStands({"x_s.edf"}, &twice), {{"a.edf", "x_s.edf"}}), "a name twice stands in once");

    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
