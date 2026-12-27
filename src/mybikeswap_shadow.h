// Which shadow meshes a swap stands in for (Stands in src/mybikeswap.cpp), and the shadow mesh made from a swap's
// model.edf when it ships none (ShadowMesh). Pure: no Win32, no files, so the host tests run it
// (tests/mybikeswap_shadow_test.cpp).
//
// A bike's gfx.cfg casts the shadow from a low model it names (shadow { file = model_shadow.edf }, 250xf_s.edf)
// and its ground shadow from another (ambientshadow). A swap often ships its own under another name
// (<name>_s.edf, <name>_as.edf). Each name the game will ask for that the swap lacks is paired with the swap's
// own file, so the read doesn't fall through to the real bike's .pkz and cast the stock bike's shadow.
#pragma once
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace mybikeswap {

inline bool SameName(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return true;
}

inline bool EndsWithName(const std::string& s, const char* end) {
    const size_t n = strlen(end);
    return s.size() >= n && SameName(s.substr(s.size() - n), end);
}

inline std::string TrimLine(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

// A stand naming this is made from the swap's model.edf (ShadowMesh), not read from a file of the swap's.
constexpr const char* kMadeShadow = "model.edf (made into a shadow mesh)";

// files: the swap folder's file names, locked ones with their .mxbsecure. gfx: its gfx.cfg, or null when it has
// none and the .pkz's is used, whose shadow is the stock bikes' model_shadow.edf. make: false once no shadow mesh
// could be made from the swap's model.edf, for the stands that are left then (its own low model, else stock).
inline std::vector<std::pair<std::string, std::string>> ShadowStands(const std::vector<std::string>& files,
                                                                     const std::string* gfx, bool make = true) {
    const auto has = [&](const std::string& name) {
        for (const std::string& f : files)
            if (SameName(f, name) || SameName(f, name + ".mxbsecure")) return true;
        return false;
    };
    std::string low, ground, model;   // the swap's own: shadow, ambient shadow, plain main model
    for (const std::string& f : files) {
        const std::string n = EndsWithName(f, ".mxbsecure") ? f.substr(0, f.size() - 10) : f;
        if (low.empty() && (EndsWithName(n, "_s.edf") || EndsWithName(n, "_shadow.edf"))) low = n;
        if (ground.empty() && EndsWithName(n, "_as.edf")) ground = n;
        if (SameName(f, "model.edf")) model = f;
    }
    // A plain model.edf: the shadow is made from it (kMadeShadow: ShadowMesh, written into its entry under every
    // name the shadow blocks ask for, shipped or not), so it has the swap's outline and every part drawn on it. A
    // shipped *_s.edf often lacks parts added to the model only (handguards, a welded-on part: Tierra's Yamaha), and
    // many swaps ship none (KTM swaps: model.edf + gfx.cfg only). model.edf itself can't be read as one: its
    // textured materials draw a smear on the ground and no shadow. A locked model stays locked: no shadow mesh is
    // made from it, its own low model is used, else the stock bike's. The ground shadow (ambientshadow) is a soft
    // patch under the wheels: a missing one stays the stock bike's.
    if (make && !model.empty()) low = kMadeShadow;
    std::vector<std::pair<std::string, std::string>> out;
    const auto stand = [&](const std::string& name, const std::string& own) {
        if (own.empty() || name.empty() || name.find_first_of("\\/:") != std::string::npos) return;
        // Never over the drawn model, nor as an .hrc (the model blocks read the same name): RedirectShadows has those.
        if (own == kMadeShadow ? SameName(name, "model.edf") || !EndsWithName(name, ".edf") : has(name)) return;
        for (const auto& o : out)
            if (SameName(o.first, name)) return;
        out.push_back({name, own});
    };
    if (!gfx) {
        stand("model_shadow.edf", low);
        return out;
    }
    std::string prev, block;
    for (size_t at = 0; at < gfx->size();) {
        size_t end = gfx->find('\n', at);
        if (end == std::string::npos) end = gfx->size();
        std::string line = TrimLine(gfx->substr(at, end - at));
        at = end + 1;
        if (line.size() > 1 && line.back() == '{') prev = TrimLine(line.substr(0, line.size() - 1)), line = "{";
        if (line == "{") block = prev;
        else if (line == "}") block.clear();
        else if (const size_t eq = line.find('='); eq != std::string::npos && SameName(TrimLine(line.substr(0, eq)), "file")) {
            const std::string v = TrimLine(line.substr(eq + 1));
            if (SameName(block, "shadow")) stand(v, low);
            else if (SameName(block, "ambientshadow")) stand(v, ground);
        }
        if (!line.empty()) prev = line;
    }
    return out;
}

// The made mesh's own name in a swap's entry, for the shadow blocks RedirectShadows points at it.
constexpr const char* kMadeFile = "mybikeswap_shadow.edf";

// A swap's gfx.cfg with every shadow block that no file of that name can stand in for pointed at the made mesh
// (kMadeFile), for the entry: one naming model.edf itself (the game casts the textured model: a turquoise smear), an
// .hrc (the game casts the .edf the .hrc names: model.edf again, or a shadow mesh the swap doesn't ship, so the stock
// bike's), or a path (..\<bike>\model_shadow.edf: the stock bike's). Such a block keeps its name =, else gets the
// .hrc's (hrcObject: its name =, empty when it has none or can't be read), else its part's (steer, fsusp, rsusp; the
// chassis has none). Empty when no block needs it.
inline std::string RedirectShadows(const std::string& gfx, std::string (*hrcObject)(const std::string&, const void*),
                                   const void* ctx) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < gfx.size();) {
        size_t end = gfx.find('\n', at);
        end = end == std::string::npos ? gfx.size() : end + 1;
        lines.push_back(gfx.substr(at, end - at));
        at = end;
    }
    std::vector<std::string> stack, out;
    std::string prev, file, indent, eol = gfx.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    size_t fileAt = 0;
    bool named = false, changed = false;
    for (const std::string& raw : lines) {
        std::string line = TrimLine(raw);
        out.push_back(raw);
        if (line.size() > 1 && line.back() == '{') prev = TrimLine(line.substr(0, line.size() - 1)), line = "{";
        if (line == "{") {
            stack.push_back(prev);
            if (SameName(prev, "shadow")) file.clear(), named = false;
        } else if (line == "}" && !stack.empty()) {
            const bool shadow = SameName(stack.back(), "shadow");
            stack.pop_back();
            const bool hrc = EndsWithName(file, ".hrc");
            if (shadow && !file.empty() &&
                (SameName(file, "model.edf") || hrc || file.find_first_of("\\/:") != std::string::npos)) {
                out[fileAt] = indent + "file = " + kMadeFile + eol;
                std::string name = named || !hrc ? "" : hrcObject(file, ctx);
                for (auto it = stack.rbegin(); !named && name.empty() && it != stack.rend(); ++it)
                    name = SameName(*it, "steer") ? "steer" : SameName(*it, "front_susp") ? "fsusp"
                         : SameName(*it, "rear_susp") ? "rsusp" : SameName(*it, "chassis") ? "-" : "";
                if (!named && !name.empty() && name != "-") out[fileAt] += indent + "name = " + name + eol;
                changed = true;
            }
        } else if (const size_t eq = line.find('='); eq != std::string::npos && !stack.empty() &&
                                                       SameName(stack.back(), "shadow")) {
            const std::string key = TrimLine(line.substr(0, eq));
            if (SameName(key, "file"))
                file = TrimLine(line.substr(eq + 1)), fileAt = out.size() - 1,
                indent = raw.substr(0, raw.find_first_not_of(" \t"));
            else if (SameName(key, "name")) named = true;
        }
        if (!line.empty()) prev = line;
    }
    if (!changed) return "";
    std::string s;
    for (const std::string& l : out) s += l;
    return s;
}

// A shadow mesh made from a model.edf: what a bike's own *_s.edf is. The main object and the objects the shadow
// blocks name (steer, fsusp, rsusp, any other), with no textures and every material untextured; the lower-detail
// copies (chassisb, steerc: chassis or a kept name, plus one letter) are left out. Geometry, nodes and bounds are the model's
// bytes as they are. Empty when the file isn't a model.edf laid out as the game writes them (an EXT table).
inline std::string ShadowMesh(const std::string& edf) {
    const auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, edf.data() + at, 4);
        return v;
    };
    const auto put = [](std::string& out, uint32_t v) { out.append((const char*)&v, 4); };
    const size_t n = edf.size();
    if (n < 16 || edf.compare(0, 4, std::string("EDF\0", 4)) || edf.compare(n - 8, 4, std::string("EXT\0", 4))) return "";
    const uint32_t tabSize = u32(n - 4);
    if (tabSize < 16 || tabSize > n - 4) return "";
    const size_t tab = n - tabSize;
    const uint32_t texAt = u32(tab), count = u32(tab + 4);
    if (8 + (uint64_t)count * 104 + 8 != tabSize || texAt < 4 || texAt > tab) return "";
    struct Obj { std::string name; size_t at, end; };
    std::vector<Obj> objs{{"", 4, texAt}};
    for (uint32_t i = 0; i < count; i++) {
        const char* p = edf.data() + tab + 8 + i * 104;
        objs.push_back({std::string(p, strnlen(p, 100)), u32(tab + 8 + i * 104 + 100), 0});
    }
    for (size_t i = 1; i < objs.size(); i++) {
        objs[i].end = i + 1 < objs.size() ? objs[i + 1].at : tab;
        if (objs[i].at < (size_t)texAt + 4 || objs[i].end < objs[i].at || objs[i].end > tab) return "";
    }
    const auto lod = [&](const std::string& name) {
        if (name.size() < 2 || !std::strchr("bcdefgBCDEFG", name.back())) return false;
        const std::string stem = name.substr(0, name.size() - 1);
        if (SameName(stem, "chassis")) return true;   // the main object's
        for (const Obj& o : objs)
            if (!o.name.empty() && SameName(o.name, stem)) return true;
        return false;
    };
    std::string out("EDF\0", 4);
    std::vector<std::pair<std::string, uint32_t>> ext;
    for (const Obj& o : objs) {
        if (!o.name.empty() && lod(o.name)) continue;
        if (o.end - o.at < 28) return "";
        const uint32_t mats = u32(o.at + 24);
        if (28 + (uint64_t)mats * 56 > o.end - o.at) return "";
        if (!o.name.empty()) ext.push_back({o.name, (uint32_t)out.size()});
        const size_t start = out.size();
        out.append(edf, o.at, o.end - o.at);
        for (uint32_t m = 0; m < mats; m++) {   // flags, ambient, diffuse, reserved, tex, overlay, companion
            char* w = &out[start + 28 + m * 56];
            std::memset(w, 0, 4);
            std::memset(w + 44, 0, 12);
        }
        if (o.name.empty()) put(out, 0);   // no textures
    }
    std::string table;
    put(table, 4 + (uint32_t)(objs[0].end - objs[0].at));
    put(table, (uint32_t)ext.size());
    for (const auto& e : ext) {
        std::string name = e.first.substr(0, 99);
        name.resize(100, '\0');
        table += name;
        put(table, e.second);
    }
    table.append("EXT\0", 4);
    put(table, (uint32_t)table.size() + 4);
    return out + table;
}

}  // namespace mybikeswap
