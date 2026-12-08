// Fetching a release from GitHub and putting it in place: `frostmod.exe --update` (src/launcher.cpp)
// and animate.dlo keeping itself current (src/animate.cpp). What may be fetched and what may be
// swapped in is updatetrust.h's call; callers check SignedBy before Swap.
#pragma once

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <string>

#include "updatetrust.h"

#pragma comment(lib, "winhttp.lib")

namespace selfupdate {

// Where updates come from (public GitHub Releases). Asked in order: the public release-only
// mirror Frostn1/frostmod-releases (same tags, same assets) first, then this source repo, which
// keeps answering until the mirror has a release. Keep the tags identical in both: updates
// compare tag_name to FROSTMOD_VERSION.
constexpr const wchar_t* kApiHost = L"api.github.com";
struct ReleaseSource { const wchar_t* apiPath; const char* pageUrl; };
constexpr ReleaseSource kReleaseSources[] = {
    { L"/repos/Frostn1/frostmod-releases/releases/latest",
      "https://github.com/Frostn1/frostmod-releases/releases/latest" },
    { L"/repos/Frostn1/frostmod/releases/latest",
      "https://github.com/Frostn1/frostmod/releases/latest" },
};

// HTTPS GET via WinHTTP. Returns the response body, or "" on any failure (offline,
// rate-limited, TLS error) - the caller treats "" as "no update info, skip".
inline std::string HttpsGet(const wchar_t* host, const wchar_t* path) {
    std::string out;
    HINTERNET hSes = WinHttpOpen(L"FrostMod-Updater",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSes) return out;
    WinHttpSetTimeouts(hSes, 3000, 3000, 4000, 4000);  // don't hang startup on a bad network
    if (HINTERNET hCon = WinHttpConnect(hSes, host, INTERNET_DEFAULT_HTTPS_PORT, 0)) {
        if (HINTERNET hReq = WinHttpOpenRequest(hCon, L"GET", path, nullptr,
                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)) {
            const wchar_t* hdrs = L"User-Agent: FrostMod\r\nAccept: application/vnd.github+json\r\n";
            if (WinHttpSendRequest(hReq, hdrs, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                for (;;) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
                    std::string chunk(avail, '\0');
                    DWORD got = 0;
                    if (!WinHttpReadData(hReq, &chunk[0], avail, &got) || got == 0) break;
                    out.append(chunk.data(), got);
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hCon);
    }
    WinHttpCloseHandle(hSes);
    return out;
}

// pull the first  "key": "value"  string out of a JSON blob (flat, good enough here).
inline std::string JsonString(const std::string& j, const char* key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);            if (p == std::string::npos) return "";
    p = j.find(':', p + k.size());   if (p == std::string::npos) return "";
    p = j.find('"', p);              if (p == std::string::npos) return "";
    size_t e = j.find('"', p + 1);   if (e == std::string::npos) return "";
    return j.substr(p + 1, e - p - 1);
}

// The latest release's JSON from the first source that has one, or "" if none answered; `pageUrl`
// gets that source's release page. A missing repo or a repo with no releases answers 404 with a
// body but no tag_name.
inline std::string LatestReleaseJson(const char** pageUrl = nullptr) {
    for (const ReleaseSource& src : kReleaseSources) {
        std::string body = HttpsGet(kApiHost, src.apiPath);
        if (!JsonString(body, "tag_name").empty()) {
            if (pageUrl) *pageUrl = src.pageUrl;
            return body;
        }
    }
    return "";
}

// compare dotted versions ("v0.9.3" vs "0.9.2"): >0 if a newer than b.
inline int VersionCompare(const std::string& a, const std::string& b) {
    auto parse = [](const std::string& s, int v[3]) {
        v[0] = v[1] = v[2] = 0;
        const char* p = s.c_str();
        if (*p == 'v' || *p == 'V') ++p;
        sscanf_s(p, "%d.%d.%d", &v[0], &v[1], &v[2]);
    };
    int x[3], y[3]; parse(a, x); parse(b, y);
    for (int i = 0; i < 3; ++i) if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}

// browser_download_url of the asset named `fileName` in the release JSON.
inline std::string FindAssetUrl(const std::string& j, const char* fileName) {
    std::string q = std::string("\"") + fileName + "\"";
    size_t p = j.find(q);                          if (p == std::string::npos) return "";
    size_t u = j.find("\"browser_download_url\"", p); if (u == std::string::npos) return "";
    size_t c = j.find(':', u);                     if (c == std::string::npos) return "";
    size_t s = j.find('"', c);                     if (s == std::string::npos) return "";
    size_t e = j.find('"', s + 1);                 if (e == std::string::npos) return "";
    return j.substr(s + 1, e - s - 1);
}

// Download `url` (HTTPS, follows redirects - GitHub asset URLs 302 to a CDN) to a
// file. Returns true only if it wrote a non-empty file with HTTP 200.
inline bool DownloadToFile(const std::string& url, const std::string& outPath) {
    // The URL comes from the release JSON: anything but https on GitHub's release hosts is
    // refused before a connection is made.
    if (!updatetrust::IsTrustedAssetUrl(url)) return false;
    wchar_t wurl[2048] = {0};
    MultiByteToWideChar(CP_UTF8, 0, url.c_str(), -1, wurl, 2047);
    URL_COMPONENTS uc; ZeroMemory(&uc, sizeof(uc)); uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[1600] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = 1599;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS) return false;

    bool ok = false;
    HINTERNET hSes = WinHttpOpen(L"FrostMod-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (hSes) {
        WinHttpSetTimeouts(hSes, 5000, 5000, 30000, 30000);
        if (HINTERNET hCon = WinHttpConnect(hSes, host, uc.nPort, 0)) {
            const DWORD flags = WINHTTP_FLAG_SECURE;   // https only, checked above
            if (HINTERNET hReq = WinHttpOpenRequest(hCon, L"GET", path, nullptr,
                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags)) {
                const wchar_t* ua = L"User-Agent: FrostMod\r\n";
                if (WinHttpSendRequest(hReq, ua, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hReq, nullptr)) {
                    DWORD status = 0, sz = sizeof(status);
                    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                    if (status == 200) {
                        FILE* f = nullptr;
                        if (fopen_s(&f, outPath.c_str(), "wb") == 0 && f) {
                            size_t total = 0;
                            for (;;) {
                                DWORD avail = 0;
                                if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
                                std::string buf(avail, '\0'); DWORD got = 0;
                                if (!WinHttpReadData(hReq, &buf[0], avail, &got) || got == 0) break;
                                fwrite(buf.data(), 1, got, f); total += got;
                            }
                            fclose(f);
                            ok = total > 0;
                        }
                    }
                }
                WinHttpCloseHandle(hReq);
            }
            WinHttpCloseHandle(hCon);
        }
        WinHttpCloseHandle(hSes);
    }
    if (!ok) DeleteFileA(outPath.c_str());
    return ok;
}

// Puts `fresh` where `self` is. `self` may be the image this process runs from: Windows lets a
// loaded image be renamed but not overwritten, so it goes aside to <self>.old (the caller deletes
// that once nothing runs from it) and comes back if `fresh` can't take its place.
inline bool Swap(const std::string& self, const std::string& fresh) {
    const std::string old = self + ".old";
    DeleteFileA(old.c_str());
    if (!MoveFileA(self.c_str(), old.c_str())) return false;
    if (MoveFileA(fresh.c_str(), self.c_str())) return true;
    MoveFileA(old.c_str(), self.c_str());
    return false;
}

}  // namespace selfupdate
