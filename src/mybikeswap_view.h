// My Bike Swap view keys: the parts with no game and no network in them, so tests run them anywhere.
//
// Every 30 s on a server the plugin tells the control plane (POST /v1/myswap/presence) the server, the track and
// the GUIDs in the rider list. The answer names the riders on that list who share their swap and whose own game
// lists us too, each with a view key per file: their locked file opens on our account until the key's expiry
// (mxbsecure-plugin, mxbsecure_view_open). The files are fetched into memory, never to disk.
//     {"ttl":300,"keys":[{"owner":"FF..","bike":"MX2OEM_..","files":[{"name":"model.edf.mxbsecure","size":1,
//      "asset_id":"model","viewkey":"<base64>","expires_at":1766000000}]}]}
#pragma once
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace mybikeswap {

inline std::string Base64(const std::string& in) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8 | (uint8_t)in[i + 2];
        out += k[v >> 18], out += k[v >> 12 & 63], out += k[v >> 6 & 63], out += k[v & 63];
    }
    if (i + 1 == in.size()) {
        const uint32_t v = (uint8_t)in[i] << 16;
        out += k[v >> 18], out += k[v >> 12 & 63], out += "==";
    } else if (i + 2 == in.size()) {
        const uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8;
        out += k[v >> 18], out += k[v >> 12 & 63], out += k[v >> 6 & 63], out += '=';
    }
    return out;
}

// Standard or URL alphabet, padding optional. Empty on a bad character.
inline std::string Unbase64(const std::string& in) {
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (const char c : in) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=') break;
        else return "";
        acc = acc << 6 | (uint32_t)v, bits += 6;
        if (bits >= 8) bits -= 8, out += (char)(acc >> bits & 0xFF);
    }
    return out;
}

// Just enough JSON for the control plane's answers.
struct Json {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;

    const Json& operator[](const char* k) const {
        static const Json none;
        const auto it = obj.find(k);
        return it == obj.end() ? none : it->second;
    }
};

namespace json_detail {
inline void Ws(const char*& p, const char* e) { while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p; }
inline bool Value(const char*& p, const char* e, Json& out, int depth);
inline bool String(const char*& p, const char* e, std::string& out) {
    if (p >= e || *p != '"') return false;
    for (++p; p < e; ++p) {
        if (*p == '"') return ++p, true;
        if (*p != '\\') { out += *p; continue; }
        if (++p >= e) return false;
        switch (*p) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                if (e - p < 5) return false;
                const unsigned cp = (unsigned)strtoul(std::string(p + 1, 4).c_str(), nullptr, 16);
                if (cp < 0x80) out += (char)cp;
                else if (cp < 0x800) out += (char)(0xC0 | cp >> 6), out += (char)(0x80 | (cp & 63));
                else out += (char)(0xE0 | cp >> 12), out += (char)(0x80 | (cp >> 6 & 63)), out += (char)(0x80 | (cp & 63));
                p += 4;
                break;
            }
            default: out += *p;
        }
    }
    return false;
}
inline bool Value(const char*& p, const char* e, Json& out, int depth) {
    if (depth > 16) return false;
    Ws(p, e);
    if (p >= e) return false;
    if (*p == '{') {
        out.kind = Json::Obj;
        ++p, Ws(p, e);
        if (p < e && *p == '}') return ++p, true;
        for (;;) {
            std::string k;
            Ws(p, e);
            if (!String(p, e, k)) return false;
            Ws(p, e);
            if (p >= e || *p != ':') return false;
            ++p;
            if (!Value(p, e, out.obj[k], depth + 1)) return false;
            Ws(p, e);
            if (p < e && *p == ',') { ++p; continue; }
            if (p < e && *p == '}') return ++p, true;
            return false;
        }
    }
    if (*p == '[') {
        out.kind = Json::Arr;
        ++p, Ws(p, e);
        if (p < e && *p == ']') return ++p, true;
        for (;;) {
            out.arr.emplace_back();
            if (!Value(p, e, out.arr.back(), depth + 1)) return false;
            Ws(p, e);
            if (p < e && *p == ',') { ++p; continue; }
            if (p < e && *p == ']') return ++p, true;
            return false;
        }
    }
    if (*p == '"') return out.kind = Json::Str, String(p, e, out.str);
    if (e - p >= 4 && !strncmp(p, "true", 4)) return out.kind = Json::Bool, out.num = 1, p += 4, true;
    if (e - p >= 5 && !strncmp(p, "false", 5)) return out.kind = Json::Bool, p += 5, true;
    if (e - p >= 4 && !strncmp(p, "null", 4)) return p += 4, true;
    char* end = nullptr;
    const std::string rest(p, (size_t)(e - p < 40 ? e - p : 40));
    out.num = strtod(rest.c_str(), &end);
    if (end == rest.c_str()) return false;
    out.kind = Json::Num;
    p += end - rest.c_str();
    return true;
}
}  // namespace json_detail

inline bool ParseJson(const std::string& text, Json& out) {
    const char* p = text.data();
    return json_detail::Value(p, p + text.size(), out, 0);
}

inline std::string JsonText(const std::string& s) {
    std::string o = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += c;
        else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += c;
    }
    return o + "\"";
}

inline std::string PresenceBody(const std::string& server, const std::string& track, const std::vector<std::string>& roster) {
    std::string r;
    for (const std::string& g : roster) r += (r.empty() ? "" : ",") + JsonText(g);
    return "{\"server\":" + JsonText(server) + ",\"track\":" + JsonText(track) + ",\"roster\":[" + r + "]}";
}

struct ViewFile {
    std::string name;      // as the server names it: model.edf.mxbsecure
    std::string key;       // the view key, raw bytes
    std::string asset;
    uint64_t size = 0, expires = 0;
    bool shadow = false;   // the model's shadow rather than the model
};
struct ViewOffer {
    std::string owner, bike;
    std::vector<ViewFile> files;
};

inline bool IsGuid(const std::string& g) {
    if (g.size() != 18 || g[0] != 'F' || g[1] != 'F') return false;
    for (size_t i = 2; i < 18; ++i) if (!isxdigit((uint8_t)g[i]) || islower((uint8_t)g[i])) return false;
    return true;
}

// The offers in a presence answer that are whole: a GUID, a bike folder, a model with a key. Others are left out.
inline std::vector<ViewOffer> ParseOffers(const std::string& body) {
    std::vector<ViewOffer> out;
    Json j;
    if (!ParseJson(body, j) || j.kind != Json::Obj) return out;
    for (const Json& k : j["keys"].arr) {
        ViewOffer o{k["owner"].str, k["bike"].str, {}};
        bool model = false;
        if (!IsGuid(o.owner) || o.bike.empty() || o.bike.find_first_of("\\/:.") != std::string::npos) continue;
        for (const Json& f : k["files"].arr) {
            ViewFile v{f["name"].str, Unbase64(f["viewkey"].str), f["asset_id"].str, (uint64_t)f["size"].num, (uint64_t)f["expires_at"].num, false};
            std::string n = v.name;
            for (char& c : n) c = (char)tolower((uint8_t)c);
            if (n == "model.edf.mxbsecure") model = true;
            else if (n == "model_shadow.edf.mxbsecure" || n == "model_s.edf.mxbsecure") v.shadow = true;
            else continue;
            if (v.key.size() < 26 || !v.expires) continue;
            o.files.push_back(v);
        }
        if (model) out.push_back(o);
    }
    return out;
}

}  // namespace mybikeswap
