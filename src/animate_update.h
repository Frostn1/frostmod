// animate_update.h - a copy locked to one rider (animate.dlo.mxbsecure) updating itself. It asks
// mxbsecure.com with the licence inside its own file and gets the next version locked to the same
// rider, signed with our update key (control plane: src/animateupdate.ts). Nothing without that
// signature, for this GUID, goes in. tests/animate_update_test.cpp.
#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace animate_update {

constexpr const wchar_t* kHost = L"api.mxbsecure.com";
constexpr const wchar_t* kPath = L"/v1/animate/update";
constexpr char kMagic[] = "MXBUPD1";   // 8 bytes with its NUL

/// Our update key's public half: X then Y, P-256.
constexpr uint8_t kPublicKey[64] = {
    0x45, 0x34, 0x81, 0x2b, 0x89, 0x4d, 0x09, 0x14, 0x8d, 0xa8, 0x05, 0xbc, 0xb8, 0xb1, 0x9a, 0xe0,
    0xd0, 0x71, 0x00, 0x45, 0xf8, 0xda, 0x5a, 0x0c, 0x75, 0xc0, 0x6b, 0xd9, 0xb6, 0x0b, 0x20, 0x8e,
    0x46, 0xb5, 0x05, 0x9a, 0x8c, 0x89, 0x74, 0x6a, 0x52, 0x0c, 0x1f, 0xd1, 0xdf, 0xaf, 0xe0, 0x4b,
    0x2e, 0x3b, 0xbf, 0xdc, 0xdc, 0x47, 0x1d, 0x17, 0x56, 0xd5, 0x64, 0x6c, 0xbf, 0xf0, 0x95, 0xb7,
};

/// The GUID of the Steam account signed in on this PC ("FF" and its SteamID64 in hex), or "".
inline std::string SteamGuid() {
    DWORD account = 0, size = sizeof(account);
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam\\ActiveProcess", "ActiveUser", RRF_RT_REG_DWORD, nullptr, &account, &size) || !account)
        return "";
    char guid[24];
    sprintf_s(guid, "FF%016llX", 0x0110000100000000ull + account);
    return guid;
}

/// `text` (up to its NUL) when it is the GUID of a copy bought from PiBoSo's own site: 8 hex
/// characters, its own number and not the end of a Steam one. The game leaves out zero bytes in
/// front, so "12AB34" in there is 0012AB34. Otherwise "".
inline std::string StandaloneGuid(const char* text, size_t size) {
    std::string g(text, strnlen(text, size));
    if (g.empty() || g.size() > 8 || g.size() % 2 || g.find_first_not_of('0') == std::string::npos) return "";
    for (char& c : g) {
        if (!std::isxdigit((unsigned char)c)) return "";
        c = char(std::toupper((unsigned char)c));
    }
    if (!g.compare(0, 6, std::string("FF0110"), 0, g.size())) return "";   // a Steam GUID cut short
    return std::string(8 - g.size(), '0') + g;
}

/// The GUID this copy was locked to: a standalone game's own, out of the text its Profile page shows
/// (mxbikes.exe + 0xE5522C, builds beta21e to 21g), else the Steam account's. Steam can be running
/// beside a standalone copy, so the game is asked first. "" when neither has one.
inline std::string PlayerGuid() {
    constexpr size_t kGuidText = 0xE5522C;
    const auto* base = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
    const auto* nt   = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    MEMORY_BASIC_INFORMATION m{};
    if (nt->OptionalHeader.SizeOfImage > kGuidText + 19 && VirtualQuery(base + kGuidText, &m, sizeof(m)) && m.State == MEM_COMMIT &&
        !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && static_cast<const char*>(m.BaseAddress) + m.RegionSize >= base + kGuidText + 19) {
        const std::string g = StandaloneGuid(base + kGuidText, 19);
        if (!g.empty()) return g;
    }
    return SteamGuid();
}

/// The licence in a locked file's trailer: licence, its length (u32 LE), "MXBLIC\1\0".
inline std::string Licence(const std::string& file) {
    static const char mark[8] = {'M', 'X', 'B', 'L', 'I', 'C', 1, 0};
    uint32_t len = 0;
    if (file.size() < 12 || std::memcmp(file.data() + file.size() - 8, mark, 8)) return "";
    std::memcpy(&len, file.data() + file.size() - 12, 4);
    return len && len <= 256 && len <= file.size() - 12 ? file.substr(file.size() - 12 - len, len) : "";
}

inline std::string Base64(const std::string& s) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < s.size(); i += 3) {
        uint32_t v = 0;
        for (size_t j = 0; j < 3; ++j) v = v << 8 | (i + j < s.size() ? uint8_t(s[i + j]) : 0);
        for (size_t j = 0; j < 4; ++j) out += i + j > s.size() ? '=' : k[v >> (18 - 6 * j) & 63];
    }
    return out;
}

inline bool Newer(const std::string& a, const char* b) {
    int x[3] = {}, y[3] = {};
    if (std::sscanf(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]) != 3 || std::sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]) != 3) return false;
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i]) return x[i] > y[i];
    return false;
}

inline bool SignedOk(const std::string& message, const uint8_t signature[64], const uint8_t key[64]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE pub = nullptr;
    uint8_t hash[32], blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
    auto* head = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob);
    head->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC, head->cbKey = 32;
    std::memcpy(blob + sizeof(*head), key, 64);
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0;
    BCRYPT_HASH_HANDLE h = nullptr;
    ok = ok && BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0 &&
         BCryptHashData(h, (PUCHAR)message.data(), ULONG(message.size()), 0) == 0 && BCryptFinishHash(h, hash, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0), alg = nullptr;
    ok = ok && BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0 &&
         BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &pub, blob, sizeof(blob), 0) == 0 &&
         BCryptVerifySignature(pub, nullptr, hash, 32, (PUCHAR)signature, 64, 0) == 0;
    if (pub) BCryptDestroyKey(pub);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/// The file in the server's answer, if it is signed by us for this GUID, newer than `running`, and
/// the same copy (`licence`). Otherwise "" and why.
/// "MXBUPD1\0" | signature (64) | version length (u16 LE) | version | file; the signature is over
/// "MXBUPD1\0" | GUID | everything after the signature.
inline std::string Open(const std::string& packet, const std::string& guid, const std::string& licence, const char* running,
                        std::string* version, std::string* why, const uint8_t key[64] = kPublicKey) {
    const auto no = [&](const char* w) { *why = w; return std::string(); };
    if (packet.size() < 74 || std::memcmp(packet.data(), kMagic, 8)) return no("not an update");
    const size_t n = uint8_t(packet[72]) | size_t(uint8_t(packet[73])) << 8;
    if (n > 16 || packet.size() < 74 + n) return no("cut short");
    if (!SignedOk(std::string(kMagic, 8) + guid + packet.substr(72), (const uint8_t*)packet.data() + 8, key)) return no("not signed by mxbsecure for this GUID");
    *version = packet.substr(74, n);
    if (!Newer(*version, running)) return no("not newer than this version");
    std::string file = packet.substr(74 + n);
    if (file.compare(0, 6, "MXBSEC") || Licence(file) != licence) return no("not this copy");
    return file;
}

/// POST `json`; the HTTP status, 0 when the server can't be reached.
inline DWORD Post(const std::string& json, std::string* body) {
    DWORD status = 0;
    HINTERNET ses = WinHttpOpen(L"Animate", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return 0;
    WinHttpSetTimeouts(ses, 5000, 5000, 30000, 30000);
    if (HINTERNET con = WinHttpConnect(ses, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0)) {
        if (HINTERNET req = WinHttpOpenRequest(con, L"POST", kPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)) {
            if (WinHttpSendRequest(req, L"Content-Type: application/json\r\n", (DWORD)-1, (void*)json.data(), DWORD(json.size()), DWORD(json.size()), 0) &&
                WinHttpReceiveResponse(req, nullptr)) {
                DWORD size = sizeof(status), got = 0;
                WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
                std::vector<char> buf(64 * 1024);
                while (body->size() < (64u << 20)) {
                    if (!WinHttpReadData(req, buf.data(), DWORD(buf.size()), &got)) { status = 0; break; }   // dropped on the way: nothing changed
                    if (!got) break;
                    body->append(buf.data(), got);
                }
            }
            WinHttpCloseHandle(req);
        }
        WinHttpCloseHandle(con);
    }
    WinHttpCloseHandle(ses);
    return status;
}

/// `bytes` as `path`, whole or not at all.
inline bool Install(const std::string& path, const std::string& bytes) {
    const std::string fresh = path + ".new";
    FILE* f = nullptr;
    if (fopen_s(&f, fresh.c_str(), "wb") || !f) return false;
    const bool wrote = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    const bool closed = std::fclose(f) == 0;
    if (wrote && closed && MoveFileExA(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    const DWORD err = GetLastError();
    DeleteFileA(fresh.c_str());
    SetLastError(err);
    return false;
}

}  // namespace animate_update
