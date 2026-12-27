// My Bike Swap licence (mybikeswap.lic beside the plugin), format 1 as the mxbsecure platform issues it:
//     MXBLIC=1 / product=mybikeswap / steamid=<SteamID64> / order=... / issued=... / sig=<128 hex>
// one per line, LF. sig is Ed25519 (RFC 8032, SHA-512) over every byte before "sig=".
// Issued per paid order by the Frost Models store (Frostn1/mxbsecure-platform).
#pragma once
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include "monocypher-ed25519.h"

namespace mybikeswap {

// Why the licence does not unlock the plugin for this Steam account, or nullptr when it does.
inline const char* LicenceProblem(const std::string& file, const uint8_t key[32], uint64_t steamId) {
    static const char* const kKeys[] = {"MXBLIC=", "product=", "steamid=", "order=", "issued=", "sig="};
    std::string v[6];
    size_t at = 0, signedLen = 0;
    for (int i = 0; i < 6; i++) {
        const size_t n = strlen(kKeys[i]), end = file.find('\n', at);
        if (end == std::string::npos || file.compare(at, n, kKeys[i]) != 0) return "the licence file is not a My Bike Swap licence";
        if (i == 5) signedLen = at;
        v[i] = file.substr(at + n, end - at - n);
        at = end + 1;
    }
    if (v[0] != "1" || at != file.size()) return "the licence file is not a My Bike Swap licence";
    uint8_t sig[64];
    if (v[5].size() != 128) return "the licence signature is damaged";
    for (int i = 0; i < 64; i++) {
        char h[3] = {v[5][2 * i], v[5][2 * i + 1], 0}, *e;
        sig[i] = (uint8_t)strtoul(h, &e, 16);
        if (*e || !isxdigit((unsigned char)h[0])) return "the licence signature is damaged";
    }
    if (crypto_ed25519_check(sig, key, (const uint8_t*)file.data(), signedLen) != 0)
        return "the licence was not issued by the Frost Models store";
    if (v[1] != "mybikeswap") return "the licence is for another product";
    if (v[2] != std::to_string(steamId)) return "the licence is for another Steam account";
    return nullptr;
}

}  // namespace mybikeswap
