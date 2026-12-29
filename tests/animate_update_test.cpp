// A locked copy's update (src/animate_update.h): only what our key signed for this GUID, newer than
// what runs and for the same licence, goes in.

#include "../src/animate_update.h"

#include <cstdio>

static int g_failures = 0;
#define CHECK(cond, what) \
    do { \
        if (!(cond)) ++g_failures, std::printf("FAIL line %d: %s\n", __LINE__, what); \
    } while (0)

using namespace animate_update;

struct Key {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    uint8_t pub[64] = {};
    Key() {
        uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
        ULONG n = 0;
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
        BCryptGenerateKeyPair(alg, &key, 256, 0);
        BCryptFinalizeKeyPair(key, 0);
        BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof(blob), &n, 0);
        std::memcpy(pub, blob + sizeof(BCRYPT_ECCKEY_BLOB), 64);
    }
    std::string sign(const std::string& m) const {
        BCRYPT_ALG_HANDLE sha = nullptr;
        BCRYPT_HASH_HANDLE h = nullptr;
        uint8_t hash[32];
        char sig[64];
        ULONG n = 0;
        BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        BCryptCreateHash(sha, &h, nullptr, 0, nullptr, 0, 0);
        BCryptHashData(h, (PUCHAR)m.data(), ULONG(m.size()), 0);
        BCryptFinishHash(h, hash, 32, 0);
        BCryptDestroyHash(h);
        BCryptCloseAlgorithmProvider(sha, 0);
        BCryptSignHash(key, nullptr, hash, 32, (PUCHAR)sig, 64, &n, 0);
        return std::string(sig, 64);
    }
};

static std::string Locked(const std::string& licence) {
    const uint32_t n = uint32_t(licence.size());
    return "MXBSEC the plugin" + licence + std::string((const char*)&n, 4) + std::string("MXBLIC\1\0", 8);
}
static std::string Packet(const Key& k, const std::string& guid, const std::string& version, const std::string& file) {
    const std::string rest = std::string(1, char(version.size())) + std::string(1, '\0') + version + file;
    return std::string(kMagic, 8) + k.sign(std::string(kMagic, 8) + guid + rest) + rest;
}

int main() {
    const Key ours, theirs;
    const std::string me = "FF0110000100000001", other = "FF0110000100000002", licence = "a licence of mine", file = Locked(licence);
    std::string version, why;
    auto open = [&](const std::string& p, const std::string& guid = "FF0110000100000001", const char* running = "1.1.0") {
        return Open(p, guid, licence, running, &version, &why, ours.pub);
    };
    const std::string good = Packet(ours, me, "1.1.1", file);
    CHECK(open(good) == file && version == "1.1.1", "a newer version signed for this rider");
    CHECK(open(good, other).empty(), "signed for another rider");
    CHECK(open(Packet(theirs, me, "1.1.1", file)).empty(), "signed by somebody else");
    CHECK(open(good, me, "1.1.1").empty() && open(good, me, "1.2.0").empty(), "not newer");
    CHECK(open(Packet(ours, me, "1.1.1", Locked("another licence"))).empty(), "another copy's file");
    CHECK(open(Packet(ours, me, "1.1.1", "MZ" + file)).empty(), "not a locked file");
    for (size_t i : {size_t(0), size_t(8), size_t(72), size_t(75), good.size() - 1}) {
        std::string bad = good;
        bad[i] ^= 1;
        CHECK(open(bad).empty(), "one bit changed");
    }
    for (size_t n : {size_t(0), size_t(40), size_t(73), size_t(76), good.size() - 1}) CHECK(open(good.substr(0, n)).empty(), "cut short");

    CHECK(Licence(file) == licence && Licence(licence).empty() && Licence("").empty(), "the licence in a file's trailer");
    CHECK(Base64("M") == "TQ==" && Base64("Ma") == "TWE=" && Base64("Man") == "TWFu" && Base64("").empty(), "base64");
    CHECK(Newer("1.1.0", "1.0.9") && Newer("1.10.0", "1.9.9") && !Newer("1.1.0", "1.1.0") && !Newer("x", "1.0.0"), "versions");

    // Made-up GUIDs. Only a standalone copy's is taken out of the game.
    CHECK(StandaloneGuid("12ab34cd\0junk", 19) == "12AB34CD", "a standalone GUID, as the game has it");
    CHECK(StandaloneGuid("12AB34\0", 19) == "0012AB34", "the game leaves out zeros in front");
    for (const char* no : {"", "00000000", "FF011000", "FF0110", "FF", "12AB34CZ", "12AB34C", "FF0110000112AB34CD"})
        CHECK(StandaloneGuid(no, 19).empty(), "not a standalone GUID");
    CHECK(PlayerGuid() == SteamGuid(), "outside the game, the Steam account's");

    char dir[MAX_PATH], path[MAX_PATH];
    GetTempPathA(MAX_PATH, dir);
    GetTempFileNameA(dir, "ani", 0, path);
    CHECK(Install(path, good), "an install over a file");
    FILE* f = nullptr;
    std::string back(good.size() + 1, 0);
    if (!fopen_s(&f, path, "rb") && f) back.resize(std::fread(&back[0], 1, back.size(), f)), std::fclose(f);
    CHECK(back == good, "the file is the new one, whole");
    HANDLE held = CreateFileA(path, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(!Install(path, "x") && GetFileAttributesA((std::string(path) + ".new").c_str()) == INVALID_FILE_ATTRIBUTES, "a file that is held stays, and nothing is left beside it");
    CloseHandle(held);
    DeleteFileA(path);

    if (g_failures) std::printf("%d failure(s)\n", g_failures);
    else std::printf("animate_update: all passed\n");
    return g_failures ? 1 : 0;
}
