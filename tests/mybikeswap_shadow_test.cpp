// Which shadow meshes a swap stands in for (src/mybikeswap_shadow.h): a swap casts its own shadow, every part on
// its model, not the stock bike's (My Bike Swap 1.0.5).
#include "../src/mybikeswap_shadow.h"

#include <cstdio>
#include <cstring>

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

// A model.edf as the game writes them: main object, textures, EXT objects, EXT table.
static void Put(std::string& b, uint32_t v) { b.append((const char*)&v, 4); }
static std::string Object(uint32_t mats, uint32_t tag) {
    std::string o(24, '\x01');                     // bounds
    Put(o, mats);
    for (uint32_t m = 0; m < mats; m++) {
        Put(o, 0x20u);                             // flags (alpha)
        for (int i = 0; i < 10; i++) Put(o, 0x3f000000u);
        Put(o, m + 1);                             // tex
        Put(o, 7u);                                // overlay
        Put(o, 9u);                                // companion
    }
    Put(o, 1u);                                    // one vertex: 18 floats
    for (int i = 0; i < 18; i++) Put(o, tag);
    Put(o, 0u);                                    // no triangles
    Put(o, 0u);                                    // no nodes
    return o;
}
static std::string Name(const std::string& n) { std::string s = n; s.resize(100, '\0'); return s; }
static std::string Model(const std::vector<std::string>& names, std::string* mainObj = nullptr) {
    std::string b("EDF\0", 4);
    const std::string main = Object(3, 0xAA);
    if (mainObj) *mainObj = main;
    b += main;
    const uint32_t texAt = (uint32_t)b.size();
    Put(b, 2u);
    b += std::string(5000, 'T');                   // texture data
    std::string tab;
    Put(tab, texAt);
    Put(tab, (uint32_t)names.size());
    for (size_t i = 0; i < names.size(); i++) {
        tab += Name(names[i]);
        Put(tab, (uint32_t)b.size());
        b += Object(2, 0xB0 + (uint32_t)i);
    }
    tab.append("EXT\0", 4);
    Put(tab, (uint32_t)tab.size() + 4);
    return b + tab;
}
static uint32_t U32(const std::string& b, size_t at) { uint32_t v; std::memcpy(&v, b.data() + at, 4); return v; }

static void ShadowMeshChecks() {
    using mybikeswap::ShadowMesh;
    std::string mainObj;
    const std::string edf = Model({"steer", "fsusp", "rsusp", "rsuspb", "chassisb", "steerc", "addon"}, &mainObj);
    const std::string s = ShadowMesh(edf);
    CHECK(!s.empty(), "a model.edf makes a shadow mesh");
    if (s.empty()) return;
    CHECK(s.compare(0, 4, std::string("EDF\0", 4)) == 0 && s.compare(s.size() - 8, 4, std::string("EXT\0", 4)) == 0,
          "EDF magic and EXT footer");
    const uint32_t tab = (uint32_t)s.size() - U32(s, s.size() - 4);
    const uint32_t texAt = U32(s, tab), count = U32(s, tab + 4);
    CHECK(texAt == 4 + mainObj.size(), "textures right after the main object");
    CHECK(U32(s, texAt) == 0, "no textures");
    CHECK(s.find(std::string(100, 'T')) == std::string::npos, "texture bytes gone");
    CHECK(count == 4, "main + steer, fsusp, rsusp, addon: lower-detail copies left out (got %u)", count);
    const char* want[] = {"steer", "fsusp", "rsusp", "addon"};
    size_t at = texAt + 4;
    for (uint32_t i = 0; i < count && i < 4; i++) {
        const char* name = s.data() + tab + 8 + i * 104;
        CHECK(std::string(name) == want[i], "EXT %u is %s (got %s)", i, want[i], name);
        CHECK(U32(s, tab + 8 + i * 104 + 100) == at, "EXT %u offset", i);
        at += Object(2, 0).size();
    }
    CHECK(at == tab, "objects end where the EXT table starts");
    // Every material untextured, flags/overlay/companion cleared, colours and geometry kept.
    for (size_t m = 0; m < 3; m++) {
        const size_t w = 4 + 28 + m * 56;
        CHECK(U32(s, w) == 0 && U32(s, w + 44) == 0 && U32(s, w + 48) == 0 && U32(s, w + 52) == 0,
              "main material %zu untextured", m);
        CHECK(U32(s, w + 4) == 0x3f000000u, "main material %zu colour kept", m);
    }
    CHECK(s.compare(4 + 28 + 3 * 56, mainObj.size() - 28 - 3 * 56, mainObj, 28 + 3 * 56, std::string::npos) == 0,
          "main geometry byte for byte");
    // Not a model.edf as the game writes them: nothing made.
    CHECK(ShadowMesh("").empty() && ShadowMesh("EDF\0junk").empty(), "junk makes nothing");
    // No EXT table (one object, every part a node in it: such a swap draws without its steer, fsusp, rsusp): nothing made.
    CHECK(ShadowMesh(std::string("EDF\0", 4) + Object(2, 0xCC) + std::string(8, '\0')).empty(), "no EXT table: nothing made");
    std::string bad = edf;
    bad[bad.size() - 4] = 0x7f;
    CHECK(ShadowMesh(bad).empty(), "broken EXT size: nothing made");
}

// Shadow blocks no file can stand in for by name: pointed at the made mesh in the entry's gfx.cfg.
static std::string g_hrcAsked;
static std::string Hrc(const std::string& file, const void* ctx) {
    g_hrcAsked += file + ";";
    return ctx ? *(const std::string*)ctx : "";
}
static void RedirectChecks() {
    using mybikeswap::RedirectShadows;
    const std::string made = mybikeswap::kMadeFile;
    // Frost KTM layout: plain names, stood in for by name already. Nothing to point.
    const std::string frost = "chassis\r\n{\r\n\tmodel\r\n\t{\r\n\t\tfile = chassis.hrc\r\n\t}\r\n\tshadow\r\n\t{\r\n\t\tfile = "
                              "model_shadow.edf\r\n\t}\r\n}\r\nsteer\r\n{\r\n\tshadow\r\n\t{\r\n\t\tfile = model_shadow.edf\r\n"
                              "\t\tname = steer\r\n\t}\r\n}\r\n";
    CHECK(RedirectShadows(frost, Hrc, nullptr).empty(), "plain shadow names: gfx.cfg left as it is");
    // model.edf itself as the shadow (a turquoise smear in game): the made mesh, name = kept, model blocks untouched.
    const std::string own = "chassis\r\n{\r\n\tmodel\r\n\t{\r\n\t\tfile = model.edf\r\n\t}\r\n\tshadow\r\n\t{\r\n\t\tfile = "
                            "model.edf\r\n\t}\r\n}\r\nsteer\r\n{\r\n\tshadow\r\n\t{\r\n\t\tfile = model.edf\r\n\t\tname = steer\r\n"
                            "\t}\r\n}\r\n";
    CHECK(RedirectShadows(own, Hrc, nullptr) ==
              "chassis\r\n{\r\n\tmodel\r\n\t{\r\n\t\tfile = model.edf\r\n\t}\r\n\tshadow\r\n\t{\r\n\t\tfile = " + made +
                  "\r\n\t}\r\n}\r\nsteer\r\n{\r\n\tshadow\r\n\t{\r\n\t\tfile = " + made + "\r\n\t\tname = steer\r\n\t}\r\n}\r\n",
          "shadow = model.edf points at the made mesh (got:\n%s)", RedirectShadows(own, Hrc, nullptr).c_str());
    // Through the swap's own .hrc files, a locked one (no name readable): the part's name; chassis none.
    const std::string hrc = "chassis\n{\n\tshadow\n\t{\n\t\tfile = chassis.hrc\n\t}\n}\nsteer\n{\n\tshadow\n\t{\n\t\tfile = "
                            "steer.hrc\n\t}\n}\nfront_susp\n{\n\tshadow\n\t{\n\t\tfile = fsusp.hrc\n\t}\n}\ncockpit\n{\n\t"
                            "rear_susp\n\t{\n\t\tshadow\n\t\t{\n\t\t\tfile = rsusp.hrc\n\t\t}\n\t}\n}\n";
    g_hrcAsked.clear();
    CHECK(RedirectShadows(hrc, Hrc, nullptr) ==
              "chassis\n{\n\tshadow\n\t{\n\t\tfile = " + made + "\n\t}\n}\nsteer\n{\n\tshadow\n\t{\n\t\tfile = " + made +
                  "\n\t\tname = steer\n\t}\n}\nfront_susp\n{\n\tshadow\n\t{\n\t\tfile = " + made +
                  "\n\t\tname = fsusp\n\t}\n}\ncockpit\n{\n\trear_susp\n\t{\n\t\tshadow\n\t\t{\n\t\t\tfile = " + made +
                  "\n\t\t\tname = rsusp\n\t\t}\n\t}\n}\n",
          "shadow through locked .hrc files: made mesh, the part's object (got:\n%s)", RedirectShadows(hrc, Hrc, nullptr).c_str());
    CHECK(g_hrcAsked.find("steer.hrc;") != std::string::npos, "the .hrc is asked for its object");
    // A plain .hrc naming its object: that name.
    const std::string obj = "steer_hg";
    const std::string one = "steer\n{\n\tshadow\n\t{\n\t\tfile = steer_s.hrc\n\t}\n}\n";
    CHECK(RedirectShadows(one, Hrc, &obj) == "steer\n{\n\tshadow\n\t{\n\t\tfile = " + made + "\n\t\tname = steer_hg\n\t}\n}\n",
          "a plain .hrc's name = is kept");
    // A path to the real bike's folder (the stock bike's shadow): the made mesh.
    const std::string path = "chassis\n{\n\tshadow\n\t{\n\t\tfile = ..\\MX1OEM_2023_KTM_450_SX-F\\model_shadow.edf\n\t}\n}\n";
    CHECK(RedirectShadows(path, Hrc, nullptr) == "chassis\n{\n\tshadow\n\t{\n\t\tfile = " + made + "\n\t}\n}\n",
          "a shadow path points at the made mesh");
    // Model and temporary blocks naming .hrc or model.edf are never touched.
    CHECK(RedirectShadows("chassis\n{\n\tmodel\n\t{\n\t\tfile = chassis.hrc\n\t}\n\ttemporary\n\t{\n\t\tfile = model.edf\n\t}\n}\n",
                          Hrc, nullptr).empty(),
          "only shadow blocks are pointed");
}

int main() {
    const std::string stock =
        "model\n{\n\tfile = model.edf\n}\nshadow\n{\n\tfile = 250xf_s.edf\n}\nambientshadow\n{\n\tfile = 250xf_as.edf\n}\n";

    const std::string made = mybikeswap::kMadeShadow;

    // The 1.0.4 bug: the swap ships its shadow as ktm_s.edf / ktm_as.edf, gfx.cfg asks for 250xf_s / 250xf_as.
    // When no mesh can be made from its model (make false), its own low model stands in.
    CHECK(Is(ShadowStands({"model.edf", "ktm_s.edf", "ktm_as.edf", "gfx.cfg"}, &stock, false),
             {{"250xf_s.edf", "ktm_s.edf"}, {"250xf_as.edf", "ktm_as.edf"}}),
          "own shadow and ground shadow stand in for the names gfx.cfg asks for");

    // Tierra's Yamaha: model.edf with handguards, a model_s.edf without them, gfx.cfg asking for model_shadow.edf.
    // The shadow is made from the model (every part on it), its own ground shadow still stands in.
    CHECK(Is(ShadowStands({"model.edf", "ktm_s.edf", "ktm_as.edf", "gfx.cfg"}, &stock),
             {{"250xf_s.edf", made}, {"250xf_as.edf", "ktm_as.edf"}}),
          "a plain model.edf makes the shadow, not the shipped low model that may lack its parts");
    const std::string frost = "chassis\n{\n\tshadow\n\t{\n\t\tfile = model_shadow.edf\n\t}\n}\nsteer\n{\n\tshadow\n\t{\n\t\t"
                              "file = model_shadow.edf\n\t\tname = steer\n\t}\n}\n";
    CHECK(Is(ShadowStands({"chassis.hrc", "gfx.cfg", "model.edf", "model_s.edf", "steer.hrc"}, &frost),
             {{"model_shadow.edf", made}}),
          "Frost layout (model_s.edf, gfx.cfg asks for model_shadow.edf): made from the model");

    // Locked files count, and stand in under their plain name.
    CHECK(Is(ShadowStands({"model.edf.mxbsecure", "ktm_s.edf.mxbsecure"}, &stock), {{"250xf_s.edf", "ktm_s.edf"}}),
          "a locked low model stands in");
    CHECK(Is(ShadowStands({"model.edf.mxbsecure", "model_s.edf"}, &frost), {{"model_shadow.edf", "model_s.edf"}}),
          "a locked model.edf is never made into a mesh: its own low model stands in");

    // The swap ships the asked-for name itself: read as it is when no mesh is made, else the made one is written
    // under that name too (a shipped model_s.edf lacking the handguards).
    CHECK(ShadowStands({"model.edf", "250XF_S.edf", "250xf_as.edf.mxbsecure", "ktm_s.edf"}, &stock, false).empty(),
          "names the swap has are read as they are");
    CHECK(Is(ShadowStands({"model.edf", "250XF_S.edf", "250xf_as.edf.mxbsecure"}, &stock), {{"250xf_s.edf", made}}),
          "a shipped name gets the made mesh, the ground shadow it ships is read as it is");
    CHECK(ShadowStands({"model.edf.mxbsecure", "250XF_S.edf"}, &stock).empty(), "locked model, shipped name: as it is");

    // A shadow block naming the drawn model itself: never written over.
    const std::string self = "shadow\n{\n\tfile = model.edf\n}\n";
    CHECK(ShadowStands({"model.edf", "gfx.cfg"}, &self).empty(), "the drawn model.edf is never replaced");

    // No shadow mesh of its own (Tierra's KTM swap: model.edf + a gfx.cfg asking for model_shadow.edf): one is made
    // from the swap's model (kMadeShadow), not the stock bike's model_shadow.edf from the .pkz, and not model.edf
    // itself (its textured materials draw no shadow). The ground shadow stays stock.
    const std::string ktm = "chassis\n{\n\tmodel\n\t{\n\t\tfile = chassis.hrc\n\t}\n\tshadow\n\t{\n\t\tfile = "
                            "model_shadow.edf\n\t}\n}\nsteer\n{\n\tshadow\n\t{\n\t\tfile = model_shadow.edf\n\t\tname = "
                            "steer\n\t}\n}\n";
    CHECK(Is(ShadowStands({"model.edf", "gfx.cfg"}, &ktm), {{"model_shadow.edf", made}}),
          "no own shadow mesh: one is made from the swap's model.edf");
    CHECK(Is(ShadowStands({"model.edf", "gfx.cfg"}, &stock), {{"250xf_s.edf", made}}),
          "no own shadow mesh, stock names: made for the shadow, the ground shadow stays");
    CHECK(ShadowStands({"MODEL.EDF.mxbsecure", "gfx.cfg"}, &ktm).empty(),
          "a locked model.edf is not made into a shadow mesh: stock shadow");
    CHECK(Is(ShadowStands({"model.edf"}, nullptr), {{"model_shadow.edf", made}}),
          "no gfx.cfg, no shadow mesh: made for the .pkz's model_shadow.edf");
    CHECK(ShadowStands({"bike.edf", "gfx.cfg"}, &ktm).empty(), "no model.edf: nothing to stand in");

    // No gfx.cfg: the .pkz's names the stock bikes' model_shadow.edf.
    CHECK(Is(ShadowStands({"model.edf", "bike_shadow.edf"}, nullptr, false), {{"model_shadow.edf", "bike_shadow.edf"}}),
          "no gfx.cfg: model_shadow.edf");
    CHECK(Is(ShadowStands({"model.edf", "bike_shadow.edf"}, nullptr), {{"model_shadow.edf", made}}),
          "no gfx.cfg, plain model: made for model_shadow.edf");

    // Same-line braces, CRLF, other blocks' files and paths are not shadows.
    const std::string crlf = "model {\r\n file = model_shadow.edf\r\n}\r\nshadow {\r\n FILE = low.edf \r\n}\r\n"
                             "ambientshadow\r\n{\r\nfile = ..\\other\\as.edf\r\n}\r\n";
    CHECK(Is(ShadowStands({"model.edf", "x_s.edf", "x_as.edf"}, &crlf, false), {{"low.edf", "x_s.edf"}}),
          "brace on the block's line, CRLF, a path is skipped");

    // Each name once.
    const std::string twice = "shadow\n{\nfile = a.edf\n}\nshadow\n{\nfile = A.edf\n}\n";
    CHECK(Is(ShadowStands({"x_s.edf"}, &twice), {{"a.edf", "x_s.edf"}}), "a name twice stands in once");

    // A shadow block through the swap's own .hrc: the made mesh is never written under the .hrc's name (the model
    // block reads it too: the bike would not load). RedirectShadows points that block at the made mesh instead.
    const std::string viaHrc = "chassis\n{\n\tmodel\n\t{\n\t\tfile = chassis.hrc\n\t}\n\tshadow\n\t{\n\t\tfile = chassis.hrc\n"
                               "\t}\n}\nsteer\n{\n\tshadow\n\t{\n\t\tfile = model_shadow.edf\n\t\tname = steer\n\t}\n}\n";
    CHECK(Is(ShadowStands({"chassis.hrc", "gfx.cfg", "model.edf"}, &viaHrc), {{"model_shadow.edf", made}}),
          "the made mesh stands in for .edf names only, never an .hrc");
    ShadowMeshChecks();
    RedirectChecks();

    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
