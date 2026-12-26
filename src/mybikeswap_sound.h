// Which files a bike folder's sound needs (SoundSet in src/mybikeswap.cpp). Pure: no Win32, no files, so the host
// tests run it (tests/mybikeswap_files_test.cpp).
//
// The game reads a bike's engine sound from its folder: sfx.cfg's engine block names an .scl (scl = engine.scl) and
// the limiter's wav, and the .scl names the rest (Wav = ...). The other blocks (starter, transmission, gearbox,
// brakes, tyres) come from the game's own effects\sounds. A sound mod may ship only some of these and lean on the
// bike's .pkz for the rest, as the game reads a loose folder over a .pkz (SoundSet).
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

// Why the game would play this wav as silence, or null when it plays it. read(at, n): up to n bytes of the file from
// at, so the fmt chunk is found however big the chunks before it are (JUNK, bext, LIST). The game plays plain PCM
// (format 1) of 8 or 16 bits, mono or stereo; 24 and 32 bits (integer or float) and the WAVE_FORMAT_EXTENSIBLE header
// that many editors write even for 16 bits come out silent (seen in the game, with and without the plugin).
template <class Read>
const char* WavProblemIn(Read read) {
    const auto u16 = [](const std::string& b, size_t at) {
        return (unsigned)(unsigned char)b[at] | (unsigned)(unsigned char)b[at + 1] << 8;
    };
    const std::string head = read(0, 12);
    if (head.size() < 12 || head.compare(0, 4, "RIFF") || head.compare(8, 4, "WAVE")) return "is not a wav";
    unsigned long long at = 12;
    for (int chunks = 0; chunks < 256; ++chunks) {
        const std::string h = read(at, 8);
        if (h.size() < 8) break;
        const unsigned long long size = u16(h, 4) | (unsigned long long)u16(h, 6) << 16;
        if (!h.compare(0, 4, "fmt ")) {
            const std::string f = read(at + 8, 16);
            if (size < 16 || f.size() < 16) return "is not a wav";
            const unsigned tag = u16(f, 0), bits = u16(f, 14);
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

// The same for a whole file held in memory.
inline const char* WavProblem(const std::string& file) {
    return WavProblemIn([&](unsigned long long at, size_t n) { return at < file.size() ? file.substr((size_t)at, n) : std::string(); });
}

}  // namespace mybikeswap
