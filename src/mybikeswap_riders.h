// mods\My Bike Swap\riders.txt: which rider gets which swap, one rider per line:
//   GUID, path to the model (.edf or .edf.mxbsecure), path to its shadow
// Paths are full, or start from the folder riders.txt is in. The shadow may be left out. # starts a comment.
#pragma once
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace mybikeswap {

// model and shadow are named as the game opens them: without .mxbsecure.
struct Rider { std::string guid, model, shadow; bool modelLocked, shadowLocked; };

// Reads the list. bad: a message per line left out.
inline std::vector<Rider> ParseRiders(const std::string& text, const std::string& dir, std::vector<std::string>& bad) {
    std::vector<Rider> out;
    const auto path = [&](std::string p, bool& locked) {
        while (!p.empty() && strchr(" \t\r\"", p.back())) p.pop_back();
        p.erase(0, p.find_first_not_of(" \t\""));
        for (char& c : p) if (c == '/') c = '\\';
        static const char kExt[] = ".mxbsecure";
        const size_t n = sizeof(kExt) - 1;
        locked = p.size() > n && !_stricmp(p.c_str() + p.size() - n, kExt);
        if (locked) p.resize(p.size() - n);
        return p.empty() || p[0] == '\\' || (p.size() > 1 && p[1] == ':') ? p : dir + "\\" + p;
    };
    int no = 0;
    for (size_t at = text.compare(0, 3, "\xEF\xBB\xBF") ? 0 : 3; at < text.size();) {   // Notepad's UTF-8 mark
        const size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? nl : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        ++no;
        line.erase(0, line.find_first_not_of(" \t\r"));
        if (line.empty() || line[0] == '#') continue;
        const size_t a = line.find(','), b = a == std::string::npos ? a : line.find(',', a + 1);
        Rider r{};
        for (const char c : line.substr(0, a)) if (!isspace((unsigned char)c)) r.guid += (char)toupper((unsigned char)c);
        bool ok = r.guid.size() == 18 && !r.guid.compare(0, 2, "FF") && r.guid.find_first_not_of("0123456789ABCDEF") == std::string::npos;
        if (a != std::string::npos) r.model = path(line.substr(a + 1, b == std::string::npos ? b : b - a - 1), r.modelLocked);
        if (b != std::string::npos) r.shadow = path(line.substr(b + 1), r.shadowLocked);
        ok &= !r.model.empty();
        if (ok) out.push_back(r);
        else bad.push_back("riders.txt line " + std::to_string(no) + " is not \"GUID, model, shadow\"");
    }
    return out;
}

}  // namespace mybikeswap
