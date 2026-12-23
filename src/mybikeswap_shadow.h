// Which shadow meshes a swap stands in for (Stands in src/mybikeswap.cpp). Pure: no Win32, no files, so the
// host tests run it (tests/mybikeswap_shadow_test.cpp).
//
// A bike's gfx.cfg casts the shadow from a low model it names (shadow { file = model_shadow.edf }, 250xf_s.edf)
// and its ground shadow from another (ambientshadow). A swap often ships its own under another name
// (<name>_s.edf, <name>_as.edf). Each name the game will ask for that the swap lacks is paired with the swap's
// own file, so the read doesn't fall through to the real bike's .pkz and cast the stock bike's shadow.
#pragma once
#include <cctype>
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

// files: the swap folder's file names, locked ones with their .mxbsecure. gfx: its gfx.cfg, or null when it has
// none and the .pkz's is used, whose shadow is the stock bikes' model_shadow.edf.
inline std::vector<std::pair<std::string, std::string>> ShadowStands(const std::vector<std::string>& files,
                                                                     const std::string* gfx) {
    const auto has = [&](const std::string& name) {
        for (const std::string& f : files)
            if (SameName(f, name) || SameName(f, name + ".mxbsecure")) return true;
        return false;
    };
    std::string low, ground, model;   // the swap's own: shadow, ambient shadow, main model
    for (const std::string& f : files) {
        const std::string n = EndsWithName(f, ".mxbsecure") ? f.substr(0, f.size() - 10) : f;
        if (low.empty() && (EndsWithName(n, "_s.edf") || EndsWithName(n, "_shadow.edf"))) low = n;
        if (ground.empty() && EndsWithName(n, "_as.edf")) ground = n;
        if (SameName(n, "model.edf")) model = n;
    }
    // No shadow mesh at all (many KTM swaps: model.edf + gfx.cfg only): the swap's own model casts the shadow. It
    // has the same objects the shadow blocks name (main, steer, fsusp, rsusp), so the shadow has the swap's outline
    // instead of the stock bike's. The ground shadow (ambientshadow) is a soft patch under the wheels: a missing one
    // stays the stock bike's.
    if (low.empty()) low = model;
    std::vector<std::pair<std::string, std::string>> out;
    const auto stand = [&](const std::string& name, const std::string& own) {
        if (own.empty() || name.empty() || name.find_first_of("\\/:") != std::string::npos || has(name)) return;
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

}  // namespace mybikeswap
