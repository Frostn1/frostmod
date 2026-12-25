// Which files a bike folder's sound needs (SoundSet in src/mybikeswap.cpp). Pure: no Win32, no files, so the host
// tests run it (tests/mybikeswap_shadow_test.cpp).
//
// The game reads a bike's engine sound from its folder: sfx.cfg's engine block names an .scl (scl = engine.scl) and
// the limiter's wav, and the .scl names the rest (Wav = ...). The other blocks (starter, transmission, gearbox,
// brakes, tyres) come from the game's own effects\sounds. A sound set counts only when every file it needs opens.
#pragma once
#include <string>
#include <vector>

#include "mybikeswap_shadow.h"

namespace mybikeswap {

// The value of every `key = value` line, in order, with the block path it sits in ("engine", "engine/limiter").
struct CfgValue {
    std::string block, key, value;
};

inline std::vector<CfgValue> CfgValues(const std::string& text) {
    std::vector<CfgValue> out;
    std::vector<std::string> stack;
    std::string pending;   // a bare word: the name of the block whose { comes next
    for (size_t at = 0; at <= text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (const size_t c = line.find(';'); c != std::string::npos) line.resize(c);
        line = TrimLine(line);
        while (!line.empty()) {
            if (line[0] == '{') {
                stack.push_back(pending), pending.clear();
                line = TrimLine(line.substr(1));
            } else if (line[0] == '}') {
                if (!stack.empty()) stack.pop_back();
                line = TrimLine(line.substr(1));
            } else if (const size_t eq = line.find('='); eq != std::string::npos && line.find_first_of("{}") > eq) {
                std::string path;
                for (const std::string& b : stack) path += (path.empty() ? "" : "/") + b;
                out.push_back({path, TrimLine(line.substr(0, eq)), TrimLine(line.substr(eq + 1))});
                line.clear();
            } else {
                const size_t brace = line.find_first_of("{}");
                pending = TrimLine(line.substr(0, brace));
                line = brace == std::string::npos ? "" : line.substr(brace);
            }
        }
        if (at > text.size()) break;
    }
    return out;
}

// sfx.cfg: the engine's .scl files and wavs, as named (relative to the bike's folder).
inline std::vector<std::string> SfxFiles(const std::string& sfx) {
    std::vector<std::string> out;
    for (const CfgValue& v : CfgValues(sfx)) {
        const bool engine = SameName(v.block, "engine") || (v.block.size() > 7 && SameName(v.block.substr(0, 7), "engine/"));
        if (engine && (SameName(v.key, "scl") || SameName(v.key, "wav")) && !v.value.empty()) out.push_back(v.value);
    }
    return out;
}

// An .scl: the wavs its samples name.
inline std::vector<std::string> SclFiles(const std::string& scl) {
    std::vector<std::string> out;
    for (const CfgValue& v : CfgValues(scl))
        if (SameName(v.key, "wav") && !v.value.empty()) out.push_back(v.value);
    return out;
}

// Why the game would play this wav as silence, or null when it plays it. head: the file's first bytes (4 KB holds the
// fmt chunk). The game plays plain PCM (format 1) of 8 or 16 bits, mono or stereo; 24 and 32 bits, float, and the
// WAVE_FORMAT_EXTENSIBLE header that many editors write even for 16 bits come out silent (seen in the game, with
// and without the plugin).
inline const char* WavProblem(const std::string& head) {
    const auto u16 = [&](size_t at) { return (unsigned)(unsigned char)head[at] | (unsigned)(unsigned char)head[at + 1] << 8; };
    const auto u32 = [&](size_t at) { return u16(at) | u16(at + 2) << 16; };
    if (head.size() < 12 || head.compare(0, 4, "RIFF") || head.compare(8, 4, "WAVE")) return "is not a wav";
    for (size_t at = 12; at + 8 <= head.size();) {
        const size_t size = u32(at + 4);
        if (!head.compare(at, 4, "fmt ")) {
            if (at + 24 > head.size() || size < 16) return "is not a wav";
            const unsigned tag = u16(at + 8), bits = u16(at + 22);
            if (tag == 0xFFFE) return "has a WAVE_FORMAT_EXTENSIBLE header, which the game plays silent";
            if (tag == 3) return "is 32-bit float, which the game plays silent";
            if (tag != 1) return "is not PCM, which the game plays silent";
            if (bits == 24) return "is 24-bit, which the game plays silent";
            if (bits != 8 && bits != 16) return "is not 8 or 16-bit, which the game plays silent";
            return nullptr;
        }
        at += 8 + size + (size & 1);
    }
    return "is not a wav";
}

}  // namespace mybikeswap
