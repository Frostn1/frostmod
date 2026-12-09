// The physics profile handshake (src/physprofile.h): what FrostServer hands out, what FrostMod
// answers, and who FrostServer then counts as having applied the profile. Pure logic, builds
// and runs anywhere.

#include "../src/physprofile.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_failures = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n  (%s)\n", #cond);                                   \
        }                                                                       \
    } while (0)

using namespace physprofile;

// A sockaddr_in / sockaddr_in6 as Windows lays them out.
static std::string V4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
    std::string s(16, '\0');
    s[0] = 2; s[2] = (char)(port >> 8); s[3] = (char)port;
    s[4] = (char)a; s[5] = (char)b; s[6] = (char)c; s[7] = (char)d;
    return s;
}
static std::string Mapped(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
    std::string s(28, '\0');
    s[0] = 23; s[2] = (char)(port >> 8); s[3] = (char)port;
    s[18] = s[19] = '\xff';
    s[20] = (char)a; s[21] = (char)b; s[22] = (char)c; s[23] = (char)d;
    return s;
}

static const unsigned char kRandomA[kNonceBytes] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const unsigned char kRandomB[kNonceBytes] = {0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10, 1, 2, 3, 4, 5, 6, 7, 8};

int main() {
    // A profile with a fix in it, so that "applied" and "not applied" give different proofs.
    const Profile withFix = {"test-1", "rutedge=f30f59c1"};
    const std::string rider = AddrKey(Mapped(203, 0, 113, 7, 54321).data());

    {   // the profile table
        CHECK(Find("aequa-0") != nullptr, "the first profile is known");
        CHECK(Find("") == nullptr, "no name is no profile");
        CHECK(Find("aequa-0 ") == nullptr, "names match exactly");
        CHECK(Find("fix-v9") == nullptr, "a profile this build does not have is not applied");
    }

    {   // step 1, both ends
        std::string profile, nonce;
        const std::string hex = Hex(kRandomA, kNonceBytes);
        CHECK(ParseChallenge(BuildChallenge("aequa-0", hex), &profile, &nonce), "FrostMod reads what FrostServer wrote");
        CHECK(profile == "aequa-0" && nonce == hex, "profile '%s' nonce '%s'", profile.c_str(), nonce.c_str());
        CHECK(!ParseChallenge("not found", &profile, &nonce), "a 404 body is not a challenge");
        CHECK(!ParseChallenge("{\"profile\":\"aequa-0\",\"nonce\":\"zz\"}", &profile, &nonce), "a nonce must be hex of the right length");
    }

    {   // step 3, both ends
        const std::string nonce = Hex(kRandomA, kNonceBytes);
        const std::string proof = Proof(nonce, "aequa-0", "");
        const std::string d = BuildAck(nonce, proof);
        std::string n2, p2;
        CHECK(ParseAck(d.data(), d.size(), &n2, &p2) && n2 == nonce && p2 == proof, "FrostServer reads what FrostMod sent");
        CHECK(!ParseAck(d.data(), d.size() - 1, &n2, &p2), "a short one is not ours");
        std::string other = d; other[0] ^= 1;
        CHECK(!ParseAck(other.data(), other.size(), &n2, &p2), "another magic is the game's packet, not ours");
        const std::string game(kAckLen, '\x5a');
        CHECK(!ParseAck(game.data(), game.size(), &n2, &p2), "a game packet of the same length is left to the game");
    }

    {   // the proof depends on all three of its inputs
        const std::string nonce = Hex(kRandomA, kNonceBytes);
        const std::string base = Proof(nonce, "test-1", "rutedge=f30f59c1");
        CHECK(base.size() == kProofHex && IsHex(base, kProofHex), "64 hex characters");
        CHECK(Proof(Hex(kRandomB, kNonceBytes), "test-1", "rutedge=f30f59c1") != base, "another nonce");
        CHECK(Proof(nonce, "test-2", "rutedge=f30f59c1") != base, "another profile");
        CHECK(Proof(nonce, "test-1", "") != base, "the fix not applied");
        CHECK(Proof(nonce, "test-1r", "utedge=f30f59c1") != base, "fields do not run together");
    }

    {   // one rider, one address: IPv4 and its IPv6-mapped form are the same rider
        CHECK(AddrKey(V4(203, 0, 113, 7, 54321).data()) == rider, "recvfrom on an IPv4 socket and the client table agree");
        CHECK(AddrKey(V4(203, 0, 113, 7, 54322).data()) != rider, "another port is another rider behind the same router");
        CHECK(AddrKey(V4(203, 0, 113, 8, 54321).data()) != rider, "another address");
        std::string odd = V4(203, 0, 113, 7, 54321); odd[0] = 1;
        CHECK(AddrKey(odd.data()).empty(), "another address family is nobody");
    }

    {   // a rider who applied the profile is proven, for kAttestMs
        Gate g;
        const uint64_t t = 1000;
        const std::string nonce = g.Challenge(0x0100007F, kRandomA, t);
        CHECK(!g.Proven(rider, t), "asking for a nonce proves nothing");
        CHECK(g.Ack(rider, nonce, Proof(nonce, withFix.name, withFix.fixes), withFix, t + 50), "the right proof is taken");
        CHECK(g.Proven(rider, t + 50), "and the rider is proven");
        CHECK(g.Proven(rider, t + 50 + kAttestMs - 1), "until the proof is kAttestMs old");
        CHECK(!g.Proven(rider, t + 50 + kAttestMs), "and then no longer");
        CHECK(!g.Proven(AddrKey(Mapped(203, 0, 113, 7, 54322).data()), t + 50), "their housemate on another port is not");
    }

    {   // a client that only claims it
        Gate g;
        const uint64_t t = 1000;
        std::string nonce = g.Challenge(1, kRandomA, t);
        CHECK(!g.Ack(rider, nonce, Proof(nonce, withFix.name, ""), withFix, t), "the fix did not go in: not proven");
        CHECK(!g.Proven(rider, t), "so not counted");
        CHECK(!g.Ack(rider, nonce, Proof(nonce, withFix.name, withFix.fixes), withFix, t), "and that nonce is spent, right proof or not");

        nonce = g.Challenge(1, kRandomA, t);
        CHECK(!g.Ack(rider, nonce, Proof(nonce, "aequa-0", ""), withFix, t), "a proof of another profile");
        nonce = g.Challenge(1, kRandomA, t);
        CHECK(!g.Ack(rider, nonce, std::string(kProofHex, '0'), withFix, t), "a made-up proof");
        CHECK(!g.Ack(rider, Hex(kRandomB, kNonceBytes), Proof(Hex(kRandomB, kNonceBytes), withFix.name, withFix.fixes), withFix, t),
              "a nonce this server never gave out");
        CHECK(!g.Proven(rider, t), "none of which counts");
    }

    {   // replay and expiry
        Gate g;
        const uint64_t t = 1000;
        const std::string nonce = g.Challenge(1, kRandomA, t);
        const std::string proof = Proof(nonce, withFix.name, withFix.fixes);
        const std::string thief = AddrKey(V4(198, 51, 100, 9, 4000).data());
        CHECK(g.Ack(rider, nonce, proof, withFix, t), "first use");
        CHECK(!g.Ack(thief, nonce, proof, withFix, t + 1), "a recorded proof replayed from elsewhere is refused");
        CHECK(!g.Proven(thief, t + 1), "and proves nothing");

        const std::string late = g.Challenge(2, kRandomB, t);
        CHECK(!g.Ack(thief, late, Proof(late, withFix.name, withFix.fixes), withFix, t + kNonceMs), "a nonce answered too late");
    }

    {   // riders behind one router ask from one address, at the same moment
        Gate g;
        const std::string housemate = AddrKey(Mapped(203, 0, 113, 7, 54322).data());
        const std::string mine   = g.Challenge(1, kRandomA, 0);
        const std::string theirs = g.Challenge(1, kRandomB, 0);
        CHECK(g.Ack(rider, mine, Proof(mine, withFix.name, withFix.fixes), withFix, 1), "the first to ask keeps their nonce");
        CHECK(g.Ack(housemate, theirs, Proof(theirs, withFix.name, withFix.fixes), withFix, 1), "and so does the second");
    }

    {   // one address asking over and over pushes out only its own oldest nonce
        Gate g;
        unsigned char r[kNonceBytes] = {0};
        const std::string other = g.Challenge(2, kRandomB, 0);
        std::vector<std::string> asked;
        for (size_t i = 0; i <= Gate::kPerPeer; ++i) {
            r[0] = (unsigned char)(i + 1);
            asked.push_back(g.Challenge(1, r, i));
        }
        CHECK(!g.Ack(rider, asked.front(), Proof(asked.front(), withFix.name, withFix.fixes), withFix, 100), "its oldest is gone");
        CHECK(g.Ack(rider, asked.back(), Proof(asked.back(), withFix.name, withFix.fixes), withFix, 100), "its newest works");
        CHECK(g.Ack(rider, other, Proof(other, withFix.name, withFix.fixes), withFix, 100), "another address's nonce is untouched");
    }

    {   // the server's client table: the rider entering the track is found by id
        std::vector<uint8_t> table(kClients * kClientStride, 0);
        auto put = [&table](int slot, int32_t id, int32_t state, const std::string& addr) {
            uint8_t* c = table.data() + (size_t)slot * kClientStride;
            std::memcpy(c, &id, 4);
            std::memcpy(c + kClientStateAt, &state, 4);
            std::memcpy(c + kClientAddrAt, addr.data(), addr.size());
        };
        put(0, 11, 0, Mapped(10, 0, 0, 1, 1));               // a freed record that still holds id 11
        put(3, 11, 4, Mapped(203, 0, 113, 7, 54321));
        put(49, 12, 2, Mapped(10, 0, 0, 2, 2));
        const uint8_t* c = ClientOf(table.data(), 11);
        CHECK(c == table.data() + 3 * kClientStride, "the live record, not the freed one");
        CHECK(c && AddrKey(c + kClientAddrAt) == rider, "its address is the one the proof came from");
        CHECK(ClientOf(table.data(), 12) == table.data() + 49 * kClientStride, "the last record is in reach");
        CHECK(ClientOf(table.data(), 13) == nullptr, "an id nobody has");
    }

    {   // the numbers above are the ones in the game's own lookup, whose bytes FrostServer checks
        int32_t disp;
        std::memcpy(&disp, kLookup + 0x12, 4);                          // lea r10, [rip + disp]
        CHECK(kRvaClientLookup + 0x16 + (uintptr_t)disp == kRvaClients, "the table the lookup walks");
        CHECK(kLookup[0x20] == 0x83 && kLookup[0x21] == 0x78 && kLookup[0x22] == kClientStateAt,
              "cmp dword [rax + state], 0");
        CHECK(kEvent[kEventLen - 1] == 0x14 && kEventEntering < 0x14 && kEventLeft < 0x14, "codes the callback handles");
    }

    {   // a refused rider reads why, in the rows of the game's own box
        Row rows[2];
        RefusalRows(*Find("aequa-0"), rows);
        CHECK(std::string(rows[0].name) == "FrostMod (physics aequa-0)", "what the server needs");
        CHECK(std::string(rows[1].name).find("mxb-mods") != std::string::npos, "where to get it");
        CHECK(rows[0].what == kRowMissing && rows[1].what == kRowMissing && rows[1].version == 0, "rows the box prints by name");

        const Profile longName{"a-profile-name-longer-than-the-row-holds", ""};
        RefusalRows(longName, rows);
        CHECK(rows[0].name[sizeof rows[0].name - 1] == 0 && std::strlen(rows[0].name) == 31, "the client reads a C string");

        // the numbers above are the ones in the game's own send, whose bytes FrostServer checks
        int32_t command, length;
        std::memcpy(&command, kRowSend + 0x14, 4);                      // mov ecx, command
        std::memcpy(&length, kRowSend + 0x1c, 4);                       // mov dword [rsp+0x28], length
        CHECK(command == kSendToClient && length == sizeof(Row) && kRowSend[0x12] == kRowMessage, "the game's row send");
    }

    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("physprofile: all checks passed\n");
    return 0;
}
