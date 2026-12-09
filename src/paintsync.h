// Paint sync without MXB App: what the app's paint room does (paintroom.rs in mxb-app-src), cut
// to what the game integration needs when no app is running to do it.
//
// Join the server's room with the bike paints this rider wears, upload the ones the control plane
// says it lacks, fetch the other riders' paints this machine lacks into the mods folder, and let
// the paint refresh put them on the bikes already on track. The control plane knows this install
// by X-Install-Key, a random id kept beside the plugin, since there is no app account to use.
//
// Narrower than the app on purpose: bike paints only (the [paint] row of profile.ini, loose
// files under mods\bikes\<bike>\paints\), no store of variants, and no socket. The join is
// repeated as the heartbeat and is how later arrivals are found.
//
// The same rules as the app where it matters: only .pnt files below the mods folder are written
// (SafeRelDest), only after their hash is checked, never over a file this plugin did not write,
// and a view-only paint is never asked for (the control plane does not send one to an install).
//
// Pure, so tests/paintsync_test.cpp pins the rules without a game or a network.
#pragma once

#include "servermsg.h"   // JsonEscape / ObjectString / ObjectNumber: the same shape-aware scanner

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace frostmod::paintsync {

// The control plane's limits, mirrored so one paint over them does not refuse the whole join.
constexpr size_t   kMaxBikes      = 32;
constexpr uint64_t kMaxPaintBytes = 192ull * 1024 * 1024;

struct Paint {
    std::string bikeId, fileName, sha256, relDest;
    uint64_t size = 0;
};

// The X-Install-Key shape the control plane accepts (validate.ts isInstallId): a UUID, v1-5.
inline bool IsInstallKey(const std::string& s) {
    if (s.size() != 36) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash != (s[i] == '-')) return false;
        if (!dash && !isxdigit((unsigned char)s[i])) return false;
    }
    return s[14] >= '1' && s[14] <= '5' && strchr("89abAB", s[19]) != nullptr;
}

// 16 random bytes as a v4 UUID.
inline std::string FormatInstallKey(const unsigned char (&r)[16]) {
    unsigned char b[16];
    memcpy(b, r, 16);
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
    char out[37];
    snprintf(out, sizeof(out),
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13],
             b[14], b[15]);
    return out;
}

inline bool IsSha256(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

// Every bike's paint in profile.ini's [paint] section, as (bike id, paint name), the bike being
// ridden first. Shadow and empty rows are not this rider's look.
inline std::vector<std::pair<std::string, std::string>> BikePaints(const std::string& profileIni,
                                                                  const std::string& ridden) {
    std::vector<std::pair<std::string, std::string>> out;
    std::string section;
    size_t at = 0;
    while (at < profileIni.size()) {
        size_t end = profileIni.find('\n', at);
        if (end == std::string::npos) end = profileIni.size();
        std::string line = profileIni.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            section = line.substr(1, line.find(']') - 1);
            continue;
        }
        if (_stricmp(section.c_str(), "paint") != 0) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= line.size()) continue;
        std::pair<std::string, std::string> row{line.substr(0, eq), line.substr(eq + 1)};
        if (_stricmp(row.first.c_str(), ridden.c_str()) == 0) out.insert(out.begin(), row);
        else out.push_back(row);
    }
    if (out.size() > kMaxBikes) out.resize(kMaxBikes);
    return out;
}

// Where a bike paint lives below mods\, with forward slashes, as the control plane stores it.
inline std::string BikePaintRel(const std::string& bike, const std::string& paint) {
    return "bikes/" + bike + "/paints/" + paint + ".pnt";
}

// A destination another rider sent, as a path below mods\ with backslashes, or "" when it is not
// one this plugin will write: the app's safe_dest rules (mxb_core names.rs). This is the line
// between a stranger's string and a file on this machine.
inline std::string SafeRelDest(const std::string& rel) {
    if (rel.empty() || rel.size() > 256) return "";
    if (rel[0] == '/' || (rel.size() > 1 && rel[1] == ':')) return "";
    std::string out;
    int segments = 0;
    size_t at = 0;
    while (at <= rel.size()) {
        size_t end = rel.find('/', at);
        if (end == std::string::npos) end = rel.size();
        const std::string seg = rel.substr(at, end - at);
        if (seg.empty() || seg == "." || seg == "..") return "";
        for (unsigned char c : seg)
            if (c < 0x20 || c == 0x7f || strchr("\\:*?\"<>|", c)) return "";
        // A name Windows would not keep as written: a trailing dot or space is dropped, and the
        // file would land somewhere the sender chose rather than where the path says.
        if (seg.back() == '.' || seg.back() == ' ') return "";
        if (!out.empty()) out += '\\';
        out += seg;
        ++segments;
        at = end + 1;
    }
    if (segments < 2) return "";
    if (out.size() < 4 || _stricmp(out.c_str() + out.size() - 4, ".pnt") != 0) return "";
    return out;
}

inline std::string JoinBody(const std::string& server, const std::string& riderName,
                            const std::vector<Paint>& paints) {
    using servermsg::JsonEscape;
    std::string j = "{\"server\":{\"name\":\"" + JsonEscape(server) + "\"},\"riderName\":\"" +
                    JsonEscape(riderName) + "\",\"bikes\":[";
    for (size_t i = 0; i < paints.size(); ++i) {
        const Paint& p = paints[i];
        if (i) j += ',';
        j += "{\"bikeId\":\"" + JsonEscape(p.bikeId) + "\",\"paints\":[{\"slot\":\"paint\",\"fileName\":\"" +
             JsonEscape(p.fileName) + "\",\"sha256\":\"" + p.sha256 + "\",\"size\":" + std::to_string(p.size) +
             ",\"relDest\":\"" + JsonEscape(p.relDest) + "\"}]}";
    }
    return j + "]}";
}

// Each top-level {...} in the array that follows "key", string-aware so a brace in a rider's
// name does not split it (the scanner servermsg::ParseFeedJson uses).
template <class Fn>
inline void ForEachObject(const std::string& doc, const char* key, Fn fn) {
    const size_t k = doc.find(std::string("\"") + key + "\"");
    if (k == std::string::npos) return;
    const size_t open = doc.find('[', k);
    if (open == std::string::npos) return;
    int depth = 0;
    size_t start = 0;
    bool inStr = false;
    for (size_t i = open + 1; i < doc.size(); ++i) {
        const char c = doc[i];
        if (inStr) {
            if (c == '\\') ++i;
            else if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') inStr = true;
        else if (c == '{') { if (depth++ == 0) start = i; }
        else if (c == '}') { if (--depth == 0) fn(doc.substr(start, i - start + 1)); }
        else if (c == ']' && depth == 0) return;
    }
}

struct Joined {
    std::string server;                 // the room key the control plane settled on; echoed on leave
    std::vector<std::string> missing;   // hashes of ours nobody holds: upload these
    std::vector<Paint> theirs;          // every other rider's paints
};

inline bool ParseJoined(const std::string& doc, Joined& out) {
    out = {};
    if (!servermsg::ObjectString(doc, "server", out.server) || out.server.empty()) return false;
    const size_t m = doc.find("\"missing\"");
    const size_t open = m == std::string::npos ? m : doc.find('[', m);
    const size_t close = open == std::string::npos ? open : doc.find(']', open);
    if (close != std::string::npos) {
        for (size_t q = doc.find('"', open); q < close; q = doc.find('"', q + 1)) {
            const size_t e = doc.find('"', q + 1);
            if (e == std::string::npos || e > close) break;
            const std::string sha = doc.substr(q + 1, e - q - 1);
            if (IsSha256(sha)) out.missing.push_back(sha);
            q = e;
        }
    }
    ForEachObject(doc, "riders", [&](const std::string& rider) {
        ForEachObject(rider, "paints", [&](const std::string& obj) {
            Paint p;
            double size = 0;
            // Never sent to an install; skipped all the same if a control plane ever did.
            if (obj.find("\"viewOnly\":true") != std::string::npos) return;
            if (!servermsg::ObjectString(obj, "sha256", p.sha256) || !IsSha256(p.sha256)) return;
            if (!servermsg::ObjectString(obj, "relDest", p.relDest)) return;
            servermsg::ObjectString(obj, "fileName", p.fileName);
            if (servermsg::ObjectNumber(obj, "size", size) && size > 0) p.size = (uint64_t)size;
            out.theirs.push_back(p);
        });
    });
    return true;
}

// What to do with one destination another rider wears, given what is on disk there and what
// this plugin last wrote there (`ours`, "" for nothing).
enum class Action { Have, Fetch, KeepYours };
inline Action Decide(bool exists, const std::string& diskSha, const std::string& ours, const std::string& want) {
    if (!exists) return Action::Fetch;
    if (diskSha == want) return Action::Have;
    // Ours, and the grid now wears another variant of that file: swap it. Anything else at
    // that path is the player's own and stays.
    return !ours.empty() && ours == diskSha ? Action::Fetch : Action::KeepYours;
}

// The record of what this plugin wrote, one "sha256<TAB>relDest" a line, so a later sync knows a
// file is its own to replace.
inline std::map<std::string, std::string> ParseManifest(const std::string& text) {
    std::map<std::string, std::string> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t tab = line.find('\t');
        if (tab != 64 || !IsSha256(line.substr(0, 64))) continue;
        std::string rel = line.substr(tab + 1);
        if (!rel.empty() && rel.back() == '\r') rel.pop_back();
        if (!SafeRelDest(rel).empty()) out[rel] = line.substr(0, 64);
    }
    return out;
}

inline std::string FormatManifest(const std::map<std::string, std::string>& m) {
    std::string out;
    for (const auto& [rel, sha] : m) out += sha + "\t" + rel + "\n";
    return out;
}

}  // namespace frostmod::paintsync
