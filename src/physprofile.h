// physprofile.h - Aequa: one physics profile per server, the same for every rider on it.
//
// WHY. Each rider's game simulates its own bike, so a physics fix can only run in the rider's
// FrostMod. It is fair only when everyone on the server runs the same set, so the server picks
// the set (`physics:` in frostserver.yaml) and FrostMod applies it there and nowhere else.
//
// THE HANDSHAKE. Spoken by FrostServer and FrostMod, which never compile together.
//   1. FrostMod sees the game send to a server and asks it over HTTP:
//        GET /frostserver/physics/challenge  ->  {"profile":"aequa-0","nonce":"<32 hex>"}
//      404 means the server declares no profile, and FrostMod's physics fixes stay off.
//   2. FrostMod applies that profile's fixes and no others. A profile it does not know, it does
//      not apply and does not answer.
//   3. FrostMod answers with ONE DATAGRAM ON THE GAME'S OWN SOCKET: kAckMagic, the nonce, and
//      Proof(nonce, profile, live). FrostServer takes it off the wire before the game sees it.
//      It is only ever sent to a server that answered step 1, so no stock server receives one.
//   4. FrostServer has now seen the proof arrive from an address and port, the same ones its
//      client table holds for that rider. When the rider has loaded the session it looks them up:
//      `require_physics: true` refuses a rider with no fresh proof, through the game's own
//      refusal; false lets them ride and lists them as not applied.
//   FrostMod repeats 1-3 every kRefreshMs while it is on the server, so a lost datagram heals
//   and a proof is never older than kAttestMs.
//
// WHY THE ANSWER IS A DATAGRAM. An answer over HTTP could only be matched to a rider by IP
// address. Two riders behind one router share that, and a carrier NAT can give a rider's TCP
// and UDP different addresses. The game socket's address and port are that rider and no other.
//
// WHAT THE PROOF IS WORTH. `live` is built by the client from what the patched game code reads
// back, never from a flag, so a FrostMod whose patch did not go in (another game build, a
// changed function) cannot produce it, and the nonce stops a recorded answer being replayed.
// It is not a signature: FrostMod is open source, so a modified client can compute the proof
// without applying anything. That rider runs stock physics, which is the handicap the fixes
// remove. Catching it would need the server to re-simulate the rider.
//
// No Win32 here, so tests/physprofile_test.cpp runs anywhere.
#pragma once
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>

#include "sha256.h"

namespace physprofile {

// One row per profile a server can declare. `fixes` is what a client that applied the profile
// reports as `live`: each fix's id and the bytes it read back from the patched code, in order,
// e.g. "rutedge=f30f59c1 uphill=0f2fc8". A released row never changes; a new fix set is a new
// name, so an older FrostMod does not know it and stays out.
struct Profile {
    const char* name;
    const char* fixes;
};
inline constexpr Profile kProfiles[] = {
    {"aequa-0", ""},   // no physics fix: FrostMod is there and answers, the bike is stock
};

inline const Profile* Find(std::string_view name) {
    for (const Profile& p : kProfiles)
        if (name == p.name) return &p;
    return nullptr;
}

constexpr size_t   kNonceBytes = 16;
constexpr size_t   kNonceHex   = kNonceBytes * 2;
constexpr size_t   kProofHex   = 64;
constexpr uint64_t kNonceMs    = 15000;   // a nonce is answered within this or not at all
constexpr uint64_t kAttestMs   = 45000;   // how long one proof stands
constexpr uint64_t kRefreshMs  = 15000;   // how often FrostMod proves again: two may be lost

inline std::string Hex(const unsigned char* p, size_t n) {
    static const char kDigits[] = "0123456789abcdef";
    std::string s(n * 2, '0');
    for (size_t i = 0; i < n; ++i) {
        s[i * 2]     = kDigits[p[i] >> 4];
        s[i * 2 + 1] = kDigits[p[i] & 15];
    }
    return s;
}

inline bool IsHex(std::string_view s, size_t n) {
    if (s.size() != n) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

// The fields are separated by a byte none of them can hold, so no two different triples hash
// the same input.
inline std::string Proof(std::string_view nonce, std::string_view profile, std::string_view live) {
    frostmod::Sha256 h;
    h.Init();
    h.Update(nonce.data(), nonce.size());
    h.Update("\n", 1);
    h.Update(profile.data(), profile.size());
    h.Update("\n", 1);
    h.Update(live.data(), live.size());
    unsigned char digest[32];
    h.Final(digest);
    return Hex(digest, sizeof(digest));
}

// ---- step 1: the challenge, as JSON ----------------------------------------------------------
inline std::string BuildChallenge(std::string_view profile, std::string_view nonce) {
    std::string j = "{\"profile\":\"";
    j += profile;
    j += "\",\"nonce\":\"";
    j += nonce;
    j += "\"}";
    return j;
}

inline bool ParseChallenge(const std::string& body, std::string* profile, std::string* nonce) {
    auto field = [&body](const char* key, std::string* out) {
        const std::string k = std::string("\"") + key + "\":\"";
        const size_t at = body.find(k);
        if (at == std::string::npos) return false;
        const size_t end = body.find('"', at + k.size());
        if (end == std::string::npos) return false;
        *out = body.substr(at + k.size(), end - at - k.size());
        return true;
    };
    return field("profile", profile) && field("nonce", nonce) && IsHex(*nonce, kNonceHex);
}

// ---- step 3: the answer, as one datagram -----------------------------------------------------
// Sixteen bytes that are not a game packet: the game's own datagrams are Blowfish blocks, and
// FrostServer takes this one before the game reads it.
inline constexpr char kAckMagic[] = "FrostMod\0physics";
constexpr size_t kAckMagicLen = sizeof(kAckMagic) - 1;
constexpr size_t kAckLen = kAckMagicLen + kNonceHex + kProofHex;

inline std::string BuildAck(std::string_view nonce, std::string_view proof) {
    std::string d(kAckMagic, kAckMagicLen);
    d += nonce;
    d += proof;
    return d;
}

inline bool ParseAck(const char* buf, size_t len, std::string* nonce, std::string* proof) {
    if (len != kAckLen || std::memcmp(buf, kAckMagic, kAckMagicLen) != 0) return false;
    nonce->assign(buf + kAckMagicLen, kNonceHex);
    proof->assign(buf + kAckMagicLen + kNonceHex, kProofHex);
    return IsHex(*nonce, kNonceHex) && IsHex(*proof, kProofHex);
}

// ---- who a datagram came from ----------------------------------------------------------------
// The port and the 16-byte address of a sockaddr, with an IPv4 address in its IPv6-mapped form.
// The game's socket is dual-stack and its client table keeps every address as a sockaddr_in6,
// so the same rider gives the same key from recvfrom and from the table. "" for another family.
//   sockaddr_in:  +0 family 2,  +2 port, +4 address
//   sockaddr_in6: +0 family 23, +2 port, +8 address
inline std::string AddrKey(const void* sockaddr) {
    const unsigned char* p = static_cast<const unsigned char*>(sockaddr);
    const unsigned family = p[0] | (p[1] << 8);
    std::string key(reinterpret_cast<const char*>(p + 2), 2);
    if (family == 23) {
        key.append(reinterpret_cast<const char*>(p + 8), 16);
    } else if (family == 2) {
        key.append(10, '\0');
        key.append(2, '\xff');
        key.append(reinterpret_cast<const char*>(p + 4), 4);
    } else {
        return "";
    }
    return key;
}

// ---- FrostServer's side: nonces out, proofs in ------------------------------------------------
// Not thread-safe; FrostServer holds one lock around it. Both tables are bounded. One address
// holds at most kPerPeer unanswered nonces (riders behind one router ask from the same address,
// at the same moment when a race loads), and past that it pushes out its own oldest, never
// another address's.
class Gate {
  public:
    static constexpr size_t kMax     = 1024;
    static constexpr size_t kPerPeer = 8;

    // A new nonce for whoever asked from `httpPeer`. `random` is kNonceBytes from the OS.
    std::string Challenge(uint32_t httpPeer, const unsigned char* random, uint64_t nowMs) {
        Prune(nonces_, nowMs);
        size_t held = 0;
        auto oldest = nonces_.end();
        for (auto it = nonces_.begin(); it != nonces_.end(); ++it) {
            if (it->second.peer != httpPeer) continue;
            ++held;
            if (oldest == nonces_.end() || it->second.until < oldest->second.until) oldest = it;
        }
        if (held >= kPerPeer) nonces_.erase(oldest);
        if (nonces_.size() >= kMax) nonces_.clear();
        const std::string hex = Hex(random, kNonceBytes);
        nonces_[hex] = {httpPeer, nowMs + kNonceMs};
        return hex;
    }

    // A datagram that ParseAck accepted, from `addr`. A nonce is good once, whatever the proof.
    bool Ack(const std::string& addr, const std::string& nonce, const std::string& proof,
             const Profile& profile, uint64_t nowMs) {
        const auto it = nonces_.find(nonce);
        if (it == nonces_.end()) return false;
        const bool live = nowMs < it->second.until;
        nonces_.erase(it);
        if (!live || addr.empty() || proof != Proof(nonce, profile.name, profile.fixes)) return false;
        if (proven_.size() >= kMax && proven_.find(addr) == proven_.end()) {
            Prune(proven_, nowMs);
            if (proven_.size() >= kMax) proven_.clear();
        }
        proven_[addr].until = nowMs + kAttestMs;
        return true;
    }

    bool Proven(const std::string& addr, uint64_t nowMs) const {
        const auto it = proven_.find(addr);
        return it != proven_.end() && nowMs < it->second.until;
    }

  private:
    struct Nonce { uint32_t peer = 0; uint64_t until = 0; };
    struct Until { uint64_t until = 0; };

    template <class Map>
    static void Prune(Map& m, uint64_t nowMs) {
        for (auto it = m.begin(); it != m.end();)
            it = nowMs >= it->second.until ? m.erase(it) : std::next(it);
    }

    std::unordered_map<std::string, Nonce> nonces_;
    std::unordered_map<std::string, Until> proven_;
};

// ---- the dedicated server's client table (beta21g) --------------------------------------------
// Fifty records of 0x1258 from 0x1409E4D20: the client id at +0, its address as a sockaddr_in6
// at +8, its state at +0x30 (0 = free). The game's own lookup by id, 0x140298820, walks it the
// same way, and FrostServer checks that function's bytes before it trusts these numbers.
constexpr uintptr_t kRvaClients      = 0x9E4D20;
constexpr size_t    kClientStride    = 0x1258;
constexpr int       kClients         = 50;
constexpr size_t    kClientAddrAt    = 0x08;
constexpr size_t    kClientStateAt   = 0x30;

constexpr uintptr_t kRvaClientLookup = 0x298820;   // int lookup(client** out, int id)
constexpr size_t    kLookupLen       = 0x2A;
// mov r9d,[max clients]; xor r8d,r8d; test r9d,r9d; jle; lea r10,[0x1409E4D20]; mov rax,r10;
// nop; cmp dword [rax+0x30],0; je; cmp [rax],edx; je; inc r8d; add rax,0x1258
constexpr uint8_t kLookup[kLookupLen] = {
    0x44, 0x8b, 0x0d, 0xf9, 0xc0, 0x74, 0x00, 0x45, 0x33, 0xc0, 0x45, 0x85, 0xc9, 0x7e,
    0x29, 0x4c, 0x8d, 0x15, 0xea, 0xc4, 0x74, 0x00, 0x49, 0x8b, 0xc2, 0x0f, 0x1f, 0x80,
    0x00, 0x00, 0x00, 0x00, 0x83, 0x78, 0x30, 0x00, 0x74, 0x04, 0x39, 0x10, 0x74, 0x14,
};

/// The record of client `id` in the table at `table`, or nullptr.
inline const uint8_t* ClientOf(const uint8_t* table, int32_t id) {
    for (int i = 0; i < kClients; ++i) {
        const uint8_t* c = table + (size_t)i * kClientStride;
        int32_t state, cid;
        std::memcpy(&state, c + kClientStateAt, 4);
        std::memcpy(&cid, c, 4);
        if (state != 0 && cid == id) return c;
    }
    return nullptr;
}

// ---- the server's event callback (beta21g) ----------------------------------------------------
// int event(int code, int client id, int, int) at 0x140120560: the game layer's say in what the
// network layer does. The network layer calls it through a pointer; code 6 is a client that
// has loaded the session (from the ENTERING handler, 0x14029FC17) and a non-zero answer makes that handler
// tell the client [0x2f, 7, 2, answer] and run its own departure for it. Code 7 is a client
// that left.
constexpr uintptr_t kRvaEvent   = 0x120560;
constexpr size_t    kEventLen   = 0x16;
// mov [rsp+0x10],rsi; push rdi; sub rsp,0x20; mov esi,r9d; mov edi,r8d; mov r10d,edx; cmp ecx,0x14
constexpr uint8_t kEvent[kEventLen] = {
    0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x41,
    0x8b, 0xf1, 0x41, 0x8b, 0xf8, 0x44, 0x8b, 0xd2, 0x83, 0xf9, 0x14,
};
constexpr int kEventEntering = 6;
constexpr int kEventLeft     = 7;
constexpr int kRefused       = 1;   // our answer to code 6 for a rider with no proof

// ---- what a refused rider is told (beta21g) ---------------------------------------------------
// The refusal opens the client's "Data Mismatch" box, which lists the rows the server sent just
// before it: game message 0x15 with a 0x28 body. The stock server sends one per bike a joining
// client lacks, from the same event code, at 0x14007B926; FrostServer checks those bytes and
// sends through the entry that call uses. The box has no free text: it labels a row by `what`
// and prints `name` beside it, so the reason travels as names. The client reads `name` as a C
// string, hence the cut at 31.
struct Row {
    int32_t what;
    char    name[32];
    int32_t version;   // 0 = none shown
};
static_assert(sizeof(Row) == 0x28);
constexpr int kRowMessage   = 0x15;
constexpr int kRowMissing   = 3;       // the stock server's own: a bike the client does not have
constexpr int kSendToClient = 0x329;   // send(0x329, client id, message, 0, body, length)

constexpr uintptr_t kRvaRowSend = 0x7B926;
constexpr size_t    kRowSendLen = 0x27;
// xor r9d,r9d; mov edx,r14d; mov [rsp+0x7c],eax; lea rax,[rsp+0x58]; lea r8d,[r9+0x15];
// mov ecx,0x329; mov dword [rsp+0x28],0x28; mov [rsp+0x20],rax; call [rip + disp]
constexpr uint8_t kRowSend[kRowSendLen] = {
    0x45, 0x33, 0xc9, 0x41, 0x8b, 0xd6, 0x89, 0x44, 0x24, 0x7c, 0x48, 0x8d, 0x44,
    0x24, 0x58, 0x45, 0x8d, 0x41, 0x15, 0xb9, 0x29, 0x03, 0x00, 0x00, 0xc7, 0x44,
    0x24, 0x28, 0x28, 0x00, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24, 0x20, 0xff, 0x15,
};

/// The two rows a rider refused for `p` reads.
inline void RefusalRows(const Profile& p, Row out[2]) {
    out[0] = out[1] = Row{kRowMissing, {}, 0};
    std::snprintf(out[0].name, sizeof out[0].name, "FrostMod (physics %s)", p.name);
    std::snprintf(out[1].name, sizeof out[1].name, "Get it: mxb-mods / MXB App");
}

} // namespace physprofile
