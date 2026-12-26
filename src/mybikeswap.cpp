// mybikeswap.dlo - My Bike Swap: a modelswap drawn on your own bike only. Every other rider, bot
// and server keeps seeing the stock bike, and physics never changes.
//
// A swap is installed like any other: mods\bikes\<bike>\ with model.edf (or a locked model.edf.mxbsecure)
// beside the bike's own <bike>.pkz. The game alone would draw it on every rider on that bike. Here:
//   - the game's file opens are hooked, and that folder's look files are hidden, so the game falls back to the
//     .pkz: the real bike looks stock for everyone (Hidden). Its sound files are not: a sound mod installed there
//     sounds as it does without this plugin, on the swap too;
//   - each swap gets a bike-list entry mods\bikes\MyBikeSwap_<hash>: the game's own 250xf base files from
//     bikes.pkz, nothing else. Any file it lacks is read from the swap's folder, then from the real bike's
//     .pkz, which is what the game does with the folder itself (HkOpen, HkFopen);
//   - while the game builds the own rider's bike gfx, on track or in the main menu, the hooks hand it that
//     entry's index instead of the real bike's. Files read during that build that name the real bike's folder
//     (a stock .hrc names bikes\<bike>\model.edf) come from the swap when it has them (OwnScope). The vehicle record's bike folder (+0x30), which physics
//     and the server read, is never written. A shadow mesh the game asks for by a name the swap lacks is the
//     swap's own low model, not the real bike's (Stands); a plain model.edf gets one made from it (MakeShadows).
//   - the own swapped bike's engine sound is never silent: the swap's own, with the real bike's files for what it
//     lacks, when every file it needs is somewhere and plays; else the real bike's as the game reads it (its sound
//     mod over the .pkz, else stock); else the .pkz's stock set when that sound mod would be silent (SoundSet).
// A locked file opens through the mxbsecure plugin's own hook; when it doesn't open (another account's
// file) the bike stays stock (Opens).
// 1.0.2 and older read swaps from <save>\My Bike Swap\ (the model may sit one or two folders down), named for the bike or mapped in mybikeswap.ini
// ([swaps] <bike> = <folder>). Those still work and win over mods\bikes.
// The game scans the bike list before plugin Startup, so a new entry makes it scan again (Rescan). An entry
// whose swap is gone is removed at Shutdown, never while the game still lists it.
// Runs only with mybikeswap.lic beside it: a Frost Models store licence for the Steam account the game is
// signed into (src/mybikeswap_licence.h). No licence, or another account's, and nothing is set up.
// RVAs in offsets.h (beta21f/21g).
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <share.h>
#include <string>
#include <utility>
#include <vector>

#include "MinHook.h"
#include "miniz.h"
#include "mybikeswap_licence.h"
#include "mybikeswap_shadow.h"
#include "mybikeswap_sound.h"
#include "offsets.h"

namespace {

// The Frost Models store's licence signing key (LICENCE_SIGNING_KEY on the platform).
constexpr uint8_t kLicenceKey[32] = {0xad, 0x4d, 0x04, 0x77, 0xf7, 0xab, 0x5e, 0x95, 0x84, 0x09, 0x9d,
                                     0x72, 0xbe, 0xfd, 0xf6, 0x5d, 0xf7, 0x33, 0x61, 0x18, 0x0b, 0x8c,
                                     0x12, 0x54, 0x3d, 0xb9, 0x89, 0xc5, 0x63, 0x69, 0x14, 0x7d};

constexpr const char* kPrefix = "MyBikeSwap_";
constexpr const char* kMarker = "mybikeswap.txt";
constexpr const char* kBase = "bikes/250xf/";   // stock base files: every install has bikes.pkz

// Where the own swapped bike's sound comes from (SoundSet): the swap's own, the bike's folder in mods\bikes as the
// game reads it for the real bike (its sound mod over the .pkz, else stock), or the .pkz's stock set when that
// folder's sound mod would be silent somewhere.
enum Sound { kOwnSound, kBikeSound, kStockSound };

// src: the swap's own folder. installed: it is in mods\bikes. hide: mods\bikes\<bike> has loose files to hide.
// stands: shadow meshes the game asks for that the swap doesn't ship, and its own file read in their place (Stands).
struct Swap {
    std::string bike, folder, entry, src;
    bool installed, hide;
    std::vector<std::string> paints, locked;
    std::vector<std::pair<std::string, std::string>> stands;
    Sound sound = kBikeSound;
};

uintptr_t g_base;
FILE* g_log;
std::vector<Swap> g_swaps;
std::string g_bikes;   // <mods>\bikes
volatile LONG g_logged[4][mxb::VEHICLE_MAX + 1];   // last: the menu bike

void Log(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
}

std::string Trim(std::string s) {
    const size_t b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

bool IsDir(const std::string& p) {
    const DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::vector<std::string> List(const std::string& dir, bool dirs) {
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd;
    const HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.cFileName[0] == '.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != !dirs) continue;
        out.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return out;
}

bool ReadOnly(const std::string& f) {
    const DWORD a = GetFileAttributesA(f.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY);
}

// Windows deletes no read-only file, and 1.0.5 and older linked read-only paints in as they were.
void Delete(const std::string& f) {
    if (!DeleteFileA(f.c_str()) && ReadOnly(f) && SetFileAttributesA(f.c_str(), FILE_ATTRIBUTE_NORMAL)) DeleteFileA(f.c_str());
}

// Only the shallow shape Build makes, so a folder of ours never takes anything else with it.
void Remove(const std::string& dir) {
    for (const std::string& f : List(dir + "\\paints", false)) Delete(dir + "\\paints\\" + f);
    RemoveDirectoryA((dir + "\\paints").c_str());
    for (const std::string& f : List(dir, false)) Delete(dir + "\\" + f);
    RemoveDirectoryA(dir.c_str());
}

// A read-only file is copied, not linked: a link shares the flag, and the copy can lose it.
bool LinkOrCopy(const std::string& from, const std::string& to) {
    if (ReadOnly(from)) return CopyFileA(from.c_str(), to.c_str(), FALSE) && SetFileAttributesA(to.c_str(), FILE_ATTRIBUTE_NORMAL);
    return CreateHardLinkA(to.c_str(), from.c_str(), nullptr) || CopyFileA(from.c_str(), to.c_str(), FALSE);
}

bool WriteText(const std::string& path, const std::string& text) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") || !f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    return fclose(f) == 0 && ok;
}

bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool EndsWith(const std::string& s, const char* end) {
    const size_t n = strlen(end);
    return s.size() >= n && !_stricmp(s.c_str() + s.size() - n, end);
}

// The locked files of a swap folder, named as the game opens them.
std::vector<std::string> Locked(const std::string& dir) {
    std::vector<std::string> out;
    for (const std::string& f : List(dir, false)) if (EndsWith(f, ".edf.mxbsecure")) out.push_back(f.substr(0, f.size() - 10));
    return out;
}

bool HasModel(const std::string& dir) {
    for (const std::string& f : List(dir, false)) if (EndsWith(f, ".edf") || EndsWith(f, ".edf.mxbsecure")) return true;
    return false;
}

// A small text file of the swap's (gfx.cfg, an .hrc); false when it can't be opened.
bool ReadText(const std::string& path, std::string& text) {
    FILE* f = nullptr;
    text.clear();
    if (fopen_s(&f, path.c_str(), "rb") || !f) return false;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (1u << 20);) text.append(buf, n);
    fclose(f);
    return true;
}

// The swap's own shadow meshes, for the files the game's shadow blocks name and the swap lacks (ShadowStands in
// src/mybikeswap_shadow.h). Without this the lacking name is read from the real bike's .pkz and the swap casts the
// stock bike's shadow.
std::vector<std::pair<std::string, std::string>> Stands(const std::string& dir, bool make = true) {
    std::string gfx;
    return mybikeswap::ShadowStands(List(dir, false), ReadText(dir + "\\gfx.cfg", gfx) ? &gfx : nullptr, make);
}

// The object a shadow block's .hrc casts (its name =), for RedirectShadows; empty when it names none, isn't plain
// text (a locked .hrc) or isn't the swap's own.
std::string HrcObject(const std::string& file, const void* swapDir) {
    std::string hrc;
    if (file.find_first_of("\\/:") != std::string::npos || !ReadText(*(const std::string*)swapDir + "\\" + file, hrc) ||
        hrc.find("scene") == std::string::npos)
        return "";
    for (size_t at = 0; at < hrc.size();) {
        size_t end = hrc.find('\n', at);
        if (end == std::string::npos) end = hrc.size();
        const std::string line = Trim(hrc.substr(at, end - at));
        at = end + 1;
        if (const size_t eq = line.find('='); eq != std::string::npos && !_stricmp(Trim(line.substr(0, eq)).c_str(), "name"))
            return Trim(line.substr(eq + 1));
    }
    return "";
}

// The folder of a swap that holds its model: the folder itself, or the one folder inside it that does, two levels
// at most ("KTM 28\KTM 28\model.edf", as a swap's zip often unpacks). Empty when none or several do.
std::string ModelDir(const std::string& dir, int depth = 2) {
    if (HasModel(dir)) return dir;
    std::string hit;
    if (depth)
        for (const std::string& d : List(dir, true)) {
            const std::string m = ModelDir(dir + "\\" + d, depth - 1);
            if (m.empty()) continue;
            if (!hit.empty()) return "";
            hit = m;
        }
    return hit;
}

// The shadow meshes the gfx.cfg asks for are made from the swap's model.edf and written into its entry (ShadowMesh),
// where the game reads them first. When none can be made the swap's own low model stands in, else the stock bike's
// is cast. One line in the log says which and why.
void MakeShadows(Swap& s, const std::string& dir) {
    std::vector<std::string> names;
    for (const auto& st : s.stands) if (st.second == mybikeswap::kMadeShadow) names.push_back(st.first);
    std::string why = s.locked.empty() ? "" : "its model is locked, so no shadow mesh is made from it";
    // Shadow blocks no file can stand in for by name (model.edf, an .hrc, a path): the entry's own gfx.cfg points
    // them at the made mesh. Only with a plain model.edf to make it from.
    std::string gfx, redirected;
    if (Exists(s.src + "\\model.edf") && ReadText(s.src + "\\gfx.cfg", gfx))
        redirected = mybikeswap::RedirectShadows(gfx, HrcObject, &s.src);
    if (!redirected.empty()) names.push_back(mybikeswap::kMadeFile);
    if (!names.empty()) {
        std::string edf, mesh;
        FILE* f = nullptr;
        if (!fopen_s(&f, (s.src + "\\model.edf").c_str(), "rb") && f) {
            _fseeki64(f, 0, SEEK_END);
            const long long size = _ftelli64(f);
            _fseeki64(f, 0, SEEK_SET);
            if (size > 0) edf.resize((size_t)size);
            const bool read = size > 0 && fread(&edf[0], 1, edf.size(), f) == edf.size();
            fclose(f);
            if (read) mesh = mybikeswap::ShadowMesh(edf);
            why = !read                ? "its model.edf could not be read"
                  : !mesh.empty()        ? ""
                  : edf.size() >= 8 && !edf.compare(0, 4, std::string("EDF\0", 4)) && edf.compare(edf.size() - 8, 4, std::string("EXT\0", 4))
                      ? "its model.edf is one object with no object table (no steer, fsusp, rsusp objects), no shadow mesh is made from it"
                      : "its model.edf is not laid out as a model.edf";
        } else {
            why = "its model.edf could not be opened";
        }
        std::string list;
        bool wrote = !mesh.empty();
        for (const std::string& n : names) {
            wrote = wrote && WriteText(dir + "\\" + n, mesh);
            list += (list.empty() ? "" : ", ") + n;
        }
        wrote = wrote && (redirected.empty() || WriteText(dir + "\\gfx.cfg", redirected));
        if (wrote) {
            Log("%s: shadow made from the swap's model.edf (%zu MB, %zu KB made) as %s%s", s.bike.c_str(),
                edf.size() >> 20, mesh.size() / 1024, list.c_str(),
                redirected.empty() ? "" : " (its gfx.cfg's shadow blocks name model.edf, an .hrc or a path, which cast a smear or "
                                          "the stock bike's shadow: they cast the made mesh)");
            for (auto it = s.stands.begin(); it != s.stands.end();) it = it->second == mybikeswap::kMadeShadow ? s.stands.erase(it) : it + 1;
            return;
        }
        if (why.empty()) why = "the made shadow mesh could not be written";
        for (const std::string& n : names) Delete(dir + "\\" + n);
        Delete(dir + "\\gfx.cfg");
        if (!redirected.empty()) why += std::string(why.empty() ? "" : "; ") + "its gfx.cfg's shadow blocks name model.edf, an .hrc or a path: a smear or the stock bike's shadow";
        s.stands = Stands(s.src, false);
    }
    const std::string reason = why.empty() ? "" : " (" + why + ")";
    if (!s.stands.empty())
        for (const auto& st : s.stands)
            Log("%s: shadow %s is the swap's own %s%s", s.bike.c_str(), st.first.c_str(), st.second.c_str(), reason.c_str());
    else
        Log("%s: shadow is the swap's own files where it ships the names gfx.cfg asks for, else the stock bike's%s", s.bike.c_str(), reason.c_str());
}

// A file of a bike's sound set: sfx.cfg, an .scl or a .wav.
bool IsSound(const char* rel) {
    const char* name = (std::max)(strrchr(rel, '\\'), strrchr(rel, '/'));
    name = name ? name + 1 : rel;
    const char* dot = strrchr(name, '.');
    return !_stricmp(name, "sfx.cfg") || (dot && (!_stricmp(dot, ".scl") || !_stricmp(dot, ".wav")));
}

// Whether the game's own open (vfs_open: the loose file, else the folder's .pkz) finds this file. The bike's .pkz
// can't be read from here, so the game is asked, and the handle it gives is closed again. Code that isn't beta21f/21g's
// vfs_open and vfs_close is never called: then every file counts as there, as 1.0.6 had it.
bool VfsHas(const std::string& path) {
    static const uint8_t open[] = {0x40,0x53,0x41,0x54,0x41,0x55,0x41,0x56,0x48,0x81,0xEC,0x28,0x04,0x00,0x00};
    static const uint8_t close[] = {0x41,0x55,0x41,0x57,0x48,0x83,0xEC,0x38,0x44,0x8B,0xF9,0x8B,0xD1,0x48,0x8B,0x0D};
    const uint8_t* const o = (const uint8_t*)(g_base + mxb::RVA_VFS_OPEN);
    const bool hooked = o[0] == 0xE9;   // FrostMod's jump in front: the rest is still the game's
    if (memcmp(o + (hooked ? 5 : 0), open + (hooked ? 5 : 0), sizeof(open) - (hooked ? 5 : 0)) ||
        memcmp((const void*)(g_base + mxb::RVA_VFS_CLOSE), close, sizeof(close)))
        return true;
    int handle = 0;
    if (((int(__fastcall*)(int*, const char*))o)(&handle, path.c_str()) != 0) return false;
    ((int(__fastcall*)(int))(g_base + mxb::RVA_VFS_CLOSE))(handle);
    return true;
}
bool (*g_inPkz)(const std::string& path) = VfsHas;

// Why a loose wav can't be used, or null: the game plays it as silence.
const char* WavFileProblem(const std::string& path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return "did not open";
    const char* why = mybikeswap::WavProblemIn([&](unsigned long long at, size_t n) {
        std::string b(n, '\0');
        if (_fseeki64(f, (long long)at, SEEK_SET)) return std::string();
        b.resize(fread(&b[0], 1, n, f));
        return b;
    });
    fclose(f);
    return why;
}

// Where the game finds a file of a bike's sound: loose in the first of dirs that has it, else the bike's .pkz (pkz
// set). Empty when it is nowhere.
std::string SoundFind(const std::vector<std::string>& dirs, const std::string& bike, const std::string& rel, bool& pkz) {
    pkz = false;
    for (const std::string& d : dirs)
        if (Exists(d + "\\" + rel)) return d + "\\" + rel;
    const std::string real = g_bikes + "\\" + bike + "\\" + rel;
    return (pkz = g_inPkz(real)) ? real : "";
}

// What keeps the sound in dirs[0] from playing as the game reads it: each file it needs that is nowhere (not in dirs,
// not in the bike's .pkz) or a wav the game plays silent, with why. A file the set lacks counts when the game finds it
// further on: dirs[1] (the bike's folder in mods\bikes, for a swap's own sound), then the .pkz. Without an sfx.cfg
// anywhere loose, the game reads the .pkz's with the loose files over it: then every loose .scl and wav is checked.
// has: dirs[0] has sound files.
std::string SoundMissing(const std::vector<std::string>& dirs, const std::string& bike, bool& has) {
    has = false;
    for (const std::string& f : List(dirs[0], false)) has |= IsSound(f.c_str());
    if (!has) return "";
    std::vector<std::string> files;
    const auto need = [&](const std::string& f) {
        for (const std::string& g : files) if (!_stricmp(g.c_str(), f.c_str())) return;
        files.push_back(f);
    };
    bool pkz = false;
    std::string sfx;
    const std::string at = SoundFind(dirs, bike, "sfx.cfg", pkz);
    if (!at.empty() && !pkz && ReadText(at, sfx))
        for (const std::string& f : mybikeswap::SfxFiles(sfx)) need(f);
    else
        for (const std::string& f : List(dirs[0], false))
            if (EndsWith(f, ".scl") || EndsWith(f, ".wav")) need(f);
    std::string missing;
    for (size_t i = 0; i < files.size(); ++i) {   // grows: an .scl's wavs go on the end
        const std::string path = SoundFind(dirs, bike, files[i], pkz);
        const char* why = path.empty() ? "did not open" : nullptr;
        std::string scl;
        if (!why && !pkz && EndsWith(files[i], ".wav")) why = WavFileProblem(path);
        if (!why && !pkz && EndsWith(files[i], ".scl") && ReadText(path, scl))
            for (const std::string& w : mybikeswap::SclFiles(scl)) need(w);
        if (why) missing += (missing.empty() ? "" : ", ") + files[i] + " " + why;
    }
    return missing;
}

// The own swapped bike sounds like one set, as the game would read it: the swap's own when it plays (its files, with
// the bike's folder in mods\bikes and then the .pkz for what it lacks), else the bike's folder in mods\bikes as the game
// reads it without the plugin (its sound mod over the .pkz, else stock), else the .pkz's stock set when that sound mod
// would be silent somewhere. One line in the log says which and why.
void SoundSet(Swap& s) {
    const std::string bike = g_bikes + "\\" + s.bike;
    const bool same = !_stricmp(s.src.c_str(), bike.c_str());
    bool own = false, mod = false;
    const std::string ownMissing = SoundMissing(same ? std::vector<std::string>{bike} : std::vector<std::string>{s.src, bike}, s.bike, own);
    if (own && ownMissing.empty()) {
        s.sound = kOwnSound;
        return Log("%s: sound is the swap's own, from %s", s.bike.c_str(), s.src.c_str());
    }
    const std::string modMissing = same ? ownMissing : SoundMissing({bike}, s.bike, mod);
    if (same) mod = own, own = false;
    std::string why = own ? " (the swap's own sound in " + s.src + " is not used: " + ownMissing + ")" : "";
    if (mod && modMissing.empty()) {
        s.sound = kBikeSound;
        return Log("%s: sound is the sound mod in %s%s", s.bike.c_str(), bike.c_str(), why.c_str());
    }
    if (mod) why += " (the sound mod in " + bike + " is not used: " + modMissing + ")";
    s.sound = mod ? kStockSound : kBikeSound;
    Log("%s: sound is the stock bike's%s", s.bike.c_str(), why.c_str());
}

// Only what the bike list needs to show the entry: .ini, .cfg, .geom and .engn. The cfg names 250xf.geom and
// 250xf.engn, so those keep their names as well as taking the folder's. An old-style swap's paints are linked
// in, for the game to list; an installed one's are the real bike's already.
bool Build(mz_zip_archive& pkz, const std::string& dir, const std::string& name, const Swap& s, std::vector<std::string>& paints) {
    if (!CreateDirectoryA(dir.c_str(), nullptr)) return false;
    std::string ini;
    for (mz_uint i = 0, n = mz_zip_reader_get_num_files(&pkz); i < n; ++i) {
        char path[260];
        mz_zip_reader_get_filename(&pkz, i, path, sizeof(path));
        if (_strnicmp(path, kBase, strlen(kBase)) != 0 || mz_zip_reader_is_file_a_directory(&pkz, i)) continue;
        const std::string rel = path + strlen(kBase), ext = rel.substr(rel.find_last_of('.') + 1);
        if (_strnicmp(rel.c_str(), "250xf.", 6) || !_stricmp(ext.c_str(), "edf")) continue;
        size_t size = 0;
        char* data = (char*)mz_zip_reader_extract_to_heap(&pkz, i, &size, 0);
        if (!data) return false;
        const std::string bytes(data, size);
        mz_free(data);
        if (!_stricmp(ext.c_str(), "ini")) { ini = bytes; continue; }
        if (!WriteText(dir + "\\" + rel, bytes) || !WriteText(dir + "\\" + name + "." + ext, bytes)) return false;
    }
    if (ini.empty()) return false;

    if (!s.installed && IsDir(s.src + "\\paints")) {
        if (!CreateDirectoryA((dir + "\\paints").c_str(), nullptr)) return false;
        for (const std::string& f : List(s.src + "\\paints", false)) {
            if (!LinkOrCopy(s.src + "\\paints\\" + f, dir + "\\paints\\" + f)) return false;
            if (EndsWith(f, ".pnt")) paints.push_back(f.substr(0, f.size() - 4));
        }
    }

    // The picker shows this entry: it says what it is. Its paint default is the swap's own.
    std::string out;
    size_t at = 0;
    while (at < ini.size()) {
        size_t nl = ini.find('\n', at);
        if (nl == std::string::npos) nl = ini.size();
        std::string line = ini.substr(at, nl - at), key = Trim(line.substr(0, line.find('=')));
        at = nl + 1;
        if (!_stricmp(key.c_str(), "name")) line = "name = My Bike Swap: " + s.folder + "\r";
        else if (!_stricmp(key.c_str(), "short_name")) line = "short_name = My Bike Swap\r";
        else if (!_stricmp(key.c_str(), "default") && !paints.empty()) line = "default = " + paints[0] + "\r";
        out += line + "\n";
    }
    return WriteText(dir + "\\" + name + ".ini", out) && WriteText(dir + "\\" + kMarker, s.bike + "\n" + s.folder + "\n");
}

// An entry of ours has the marker. One left without it (the game closed while it was being made, or a paint in it
// that could not be deleted) is still ours when it holds nothing Build doesn't write.
bool Ours(const std::string& d) {
    if (_strnicmp(d.c_str(), kPrefix, strlen(kPrefix))) return false;
    const std::string dir = g_bikes + "\\" + d, own = d + ".";
    if (Exists(dir + "\\" + kMarker)) return true;
    if (!IsDir(dir)) return false;
    for (const std::string& f : List(dir, true)) if (_stricmp(f.c_str(), "paints")) return false;
    for (const std::string& f : List(dir, false))
        if (_strnicmp(f.c_str(), "250xf.", 6) && _strnicmp(f.c_str(), own.c_str(), own.size())) return false;
    return true;
}

uintptr_t BikeEntry(int i) {
    const int count = *(const int*)(g_base + mxb::RVA_BIKE_COUNT);
    const uintptr_t arr = *(const uintptr_t*)(g_base + mxb::RVA_BIKE_LIST);
    return arr && i >= 0 && i < count ? arr + (uintptr_t)i * mxb::BIKE_STRIDE : 0;
}

int BikeIndexOf(const char* folder) {
    for (int i = 0, n = *(const int*)(g_base + mxb::RVA_BIKE_COUNT); i < n; ++i)
        if (!_stricmp((const char*)BikeEntry(i) + mxb::BIKE_FOLDER, folder)) return i;
    return -1;
}

// The stock bike a swap folder is for, by its name: the bike's own folder name, or words only one stock bike
// has ("YZ450F Factory", "YZ 450 26"). Empty when none or several fit.
std::string BikeFor(const std::string& folder) {
    const int i = BikeIndexOf(folder.c_str());
    if (i >= 0) return (const char*)BikeEntry(i) + mxb::BIKE_FOLDER;
    const auto plain = [](const std::string& t) {
        std::string o;
        for (const char c : t) if (isalnum((uint8_t)c)) o += (char)tolower((uint8_t)c);
        return o;
    };
    for (size_t end = folder.size(); end != std::string::npos && end; end = folder.find_last_of(" _-", end - 1)) {
        const std::string want = plain(folder.substr(0, end));
        if (want.size() < 5 || want.find_first_of("0123456789") == std::string::npos) break;
        std::string hit;
        int hits = 0;
        for (int b = 0, n = *(const int*)(g_base + mxb::RVA_BIKE_COUNT); b < n; ++b) {
            const std::string name = (const char*)BikeEntry(b) + mxb::BIKE_FOLDER;
            if (name.find("OEM_") != std::string::npos && plain(name).find(want) != std::string::npos) hit = name, ++hits;
        }
        if (hits) return hits == 1 ? hit : "";
    }
    return "";
}

void Prepare(const std::string& save, const std::string& gameDir, const std::string& iniPath) {
    // The mods folder the game uses: global.ini can move it out of the save folder.
    const std::string mods = (const char*)(g_base + mxb::RVA_RELOAD_MODS);
    g_bikes = (mods.empty() ? save + "mods\\" : mods) + "bikes";
    const std::string& bikes = g_bikes;
    const std::string swaps = save + "My Bike Swap";

    char section[8192] = {0};
    GetPrivateProfileSectionA("swaps", section, sizeof(section), iniPath.c_str());
    std::vector<Swap> want;
    const auto listed = [&](const std::string& t, bool bike) {
        for (const auto& w : want) if (!_stricmp((bike ? w.bike : w.folder).c_str(), t.c_str())) return true;
        return false;
    };
    // Installed: a loose folder over a bike the game has as a .pkz.
    const auto installed = [&](const std::string& bike) {
        return !Ours(bike) && Exists(bikes + "\\" + bike + ".pkz") && BikeIndexOf(bike.c_str()) >= 0 && HasModel(bikes + "\\" + bike);
    };
    const auto add = [&](const std::string& bike, const std::string& folder, const std::string& dir, bool in) {
        const std::string src = in ? dir : ModelDir(dir);
        if (BikeIndexOf(bike.c_str()) < 0) Log("%s: no bike has that folder name, that line does nothing", bike.c_str());
        else if (src.empty()) Log("%s: no model.edf in %s", bike.c_str(), dir.c_str());   // mods\bikes may have one
        else want.push_back({bike, folder, "", src, in, in || installed(bike), {}, Locked(src), {}});
    };
    for (const char* line = section; *line; line += strlen(line) + 1) {
        const std::string text = Trim(line);
        const size_t eq = text.find('=');
        if (eq == std::string::npos || text[0] == ';' || text[0] == '#') continue;
        std::string bike = Trim(text.substr(0, eq)), folder = Trim(text.substr(eq + 1));
        if (bike.empty() || folder.empty()) continue;
        if (BikeIndexOf(bike.c_str()) < 0 && !BikeFor(bike).empty()) bike = BikeFor(bike);   // "KTM 450 SX-F 2023"
        // The folder in My Bike Swap, or a full path to it.
        add(bike, folder, folder.size() > 2 && folder[1] == ':' ? folder : swaps + "\\" + folder, false);
    }
    for (const std::string& folder : List(swaps, true)) {
        if (listed(folder, false)) continue;
        const std::string bike = BikeFor(folder);
        if (bike.empty()) Log("'%s': no single bike fits that name, rename the folder to the bike's or add a line", folder.c_str());
        else if (listed(bike, true)) Log("'%s': %s already has a swap", folder.c_str(), bike.c_str());
        else add(bike, folder, swaps + "\\" + folder, false);
    }
    for (const std::string& folder : List(bikes, true)) {
        if (!installed(folder)) continue;
        if (listed(folder, true)) Log("%s: the swap in My Bike Swap is used, not the one in mods\\bikes", folder.c_str());
        else add(folder, folder, bikes + "\\" + folder, true);
    }

    mz_zip_archive pkz{};
    bool open = false;
    for (Swap& w : want) {
        const std::string& bike = w.bike;
        if (!open && !(open = mz_zip_reader_init_file(&pkz, (gameDir + "bikes.pkz").c_str(), 0))) {
            Log("cannot read %sbikes.pkz: off", gameDir.c_str());
            return;
        }
        uint32_t h = 2166136261u;   // FNV-1a: the same bike always gets the same folder
        for (const char c : bike) h = (h ^ (uint8_t)tolower((uint8_t)c)) * 16777619u;
        char name[32];
        sprintf_s(name, "%s%08x", kPrefix, h);
        const std::string dir = bikes + "\\" + name;
        if (Ours(name)) Remove(dir);
        w.stands = Stands(w.src);
        if (IsDir(dir)) {
            Log("%s: %s exists and is not ours, that bike stays stock", bike.c_str(), dir.c_str());
            continue;
        }
        if (!Build(pkz, dir, name, w, w.paints)) {
            Log("%s: could not build %s (error %lu), that bike stays stock", bike.c_str(), dir.c_str(), GetLastError());
            Remove(dir);
            continue;
        }
        w.entry = name;
        Log("%s: swap found in %s%s, ready as %s", bike.c_str(), w.src.c_str(), w.locked.empty() ? "" : " (locked file)", name);
        MakeShadows(w, dir);
        SoundSet(w);
        g_swaps.push_back(w);
    }
    if (open) mz_zip_reader_end(&pkz);
}

// The paints table row of that bike's paint with this name, or 0.
uintptr_t PaintRow(int bike, const char* name) {
    const uintptr_t tab = *(const uintptr_t*)(g_base + mxb::RVA_PAINT_TABLE);
    for (int i = 0, n = *(const int*)(g_base + mxb::RVA_PAINT_COUNT); tab && i < n; ++i) {
        const uintptr_t row = tab + (uintptr_t)i * mxb::PAINT_STRIDE;
        if (*(const int*)(row + mxb::PAINT_BIKE) == bike && !_stricmp((const char*)row + mxb::PAINT_NAME, name)) return row;
    }
    return 0;
}

// Replays the boot's own bike scan (bikes, series, bike paints), for entries made after it ran.
void Rescan() {
    for (const uintptr_t rva : {mxb::RVA_BIKES_LOADER, (uintptr_t)0x3FA0}) ((void(__fastcall*)())(g_base + rva))();
    *(int*)(g_base + mxb::RVA_PAINT_COUNT) = *(int*)(g_base + mxb::RVA_PAINT_CAP) = 0;
    *(uintptr_t*)(g_base + mxb::RVA_PAINT_TABLE) = 0;
    const auto paints = (void(__fastcall*)(const char*))(g_base + mxb::RVA_PAINTS_LOADER);
    paints((const char*)(g_base + mxb::RVA_RELOAD_STR));
    if (*(const char*)(g_base + mxb::RVA_RELOAD_MODS)) paints((const char*)(g_base + mxb::RVA_RELOAD_MODS));
}

// Lists the swap's paints in the real bike's picker, so the player picks one like any other paint. The
// table is the game's own heap block: it grows through the game's realloc, as its loader does.
void AddPaints() {
    static const uint8_t site[] = {0x69,0xD2,0x8C,0x01,0x00,0x00,0x48,0x8B,0xCE,0xE8};   // rows * 0x18C; call realloc
    void* (__fastcall* grow)(void*, int) = nullptr;
    const uint8_t* loader = (const uint8_t*)(g_base + mxb::RVA_PAINTS_LOADER);
    for (int i = 0; i < 0x600 && !grow; ++i)
        if (!memcmp(loader + i, site, sizeof(site)))
            grow = (decltype(grow))(loader + i + sizeof(site) + 4 + *(const int*)(loader + i + sizeof(site)));
    if (!grow) return Log("the paint list is not beta21f/21g's: not extended");
    uintptr_t& tab = *(uintptr_t*)(g_base + mxb::RVA_PAINT_TABLE);
    int& count = *(int*)(g_base + mxb::RVA_PAINT_COUNT);
    int& cap = *(int*)(g_base + mxb::RVA_PAINT_CAP);
    for (const Swap& s : g_swaps) {
        const int bike = BikeIndexOf(s.bike.c_str()), entry = BikeIndexOf(s.entry.c_str());
        if (bike < 0 || entry < 0) continue;
        // An installed swap's paints are listed under the real bike already: its entry gets them all, the .pkz's
        // too, so the paint picked is the paint drawn. An old-style swap's go the other way, marked.
        const int from = s.installed ? bike : entry, to = s.installed ? entry : bike;
        int added = 0;
        for (int i = 0, n = count; i < n; ++i) {
            char row[mxb::PAINT_STRIDE];
            memcpy(row, (const void*)(tab + (uintptr_t)i * mxb::PAINT_STRIDE), sizeof(row));
            if (*(const int*)row != from || PaintRow(to, row + mxb::PAINT_NAME)) continue;
            *(int*)row = to;
            if (!s.installed) {
                char* label = row + mxb::PAINT_LABEL;   // what the picker shows and matches a click by
                label[mxb::PAINT_LABEL_LEN - 8] = 0;
                strcat_s(label, mxb::PAINT_LABEL_LEN, " (swap)");
            }
            if (count >= cap) {
                void* grown = grow((void*)tab, (count + 64) * mxb::PAINT_STRIDE);
                if (!grown) return;
                tab = (uintptr_t)grown;
                cap = count + 64;
            }
            memcpy((void*)(tab + (uintptr_t)count * mxb::PAINT_STRIDE), row, sizeof(row));
            ++count, ++added;
        }
        if (added) Log("%s: %d paints %s", s.bike.c_str(), added, s.installed ? "shared with your swap" : "of the swap added to its paint list");
    }
}

using Open_t = int(__fastcall*)(int*, const char*);
using Fopen_t = void*(__cdecl*)(const char*, const char*);
using Fclose_t = int(__cdecl*)(void*);
Open_t g_open;
Fopen_t g_fopen;
Fclose_t g_fclose;
volatile LONG g_fileLogs;

// path's part under <mods>\bikes\<folder>\, or null. The game mixes / and \, and cases.
const char* Under(const char* path, const std::string& folder) {
    const auto eat = [&](const std::string& want) {
        for (const char w : want) {
            const char c = *path++;
            if (c == '/' || c == '\\' ? w != '/' && w != '\\' : tolower((uint8_t)c) != tolower((uint8_t)w)) return false;
        }
        return true;
    };
    return eat(g_bikes) && eat("\\") && eat(folder) && eat("\\") ? path : nullptr;
}

// A bike's look, not its sound or physics: what of a swap only its owner gets. Paints are files in a subfolder.
// Sound is not hidden: that folder is also where a sound mod goes (sfx.cfg, .scl, .wav), and hidden, every rider
// on the bike got the .pkz's stock sound, the swap too (1.0.3-1.0.6).
bool Hidden(const char* rel) {
    if (strpbrk(rel, "/\\")) return false;
    const char* dot = strrchr(rel, '.');
    if (!dot) return false;
    for (const char* e : {".edf", ".hrc", ".tga", ".dds", ".bmp", ".png", ".jpg", ".shd"}) if (!_stricmp(dot, e)) return true;
    return !_stricmp(rel, "gfx.cfg");
}

// The swap whose entry the game is loading or building right now, on the thread doing it. A file read there
// can name the real bike's folder: a KTM's gfx.cfg names chassis.hrc, which only its .pkz has, and that .hrc names
// bikes\<bike>\model.edf. The swap's own file wins there, as it does for a folder in mods\bikes; without this the
// .pkz's stock model was drawn (1.0.3) or nothing at all (1.0.2).
const Swap* volatile g_own;
volatile DWORD g_ownThread;
volatile LONG g_ownLogs;

struct OwnScope {
    const Swap* prev;
    DWORD prevThread;
    explicit OwnScope(const Swap* s) : prev(g_own), prevThread(g_ownThread) {
        g_ownThread = GetCurrentThreadId(), g_own = s;   // a stock bike's build, inside or not, reads stock
    }
    ~OwnScope() { g_own = prev, g_ownThread = prevThread; }
};

const Swap* SwapOfEntry(int idx) {
    const uintptr_t e = BikeEntry(idx);
    if (!e) return nullptr;
    for (const Swap& s : g_swaps) if (!_stricmp(s.entry.c_str(), (const char*)e + mxb::BIKE_FOLDER)) return &s;
    return nullptr;
}

// The swap's own file read in place of a shadow mesh it lacks, or null.
const char* Stand(const Swap& s, const char* rel) {
    for (const auto& st : s.stands) if (!_stricmp(rel, st.first.c_str())) return st.second.c_str();
    return nullptr;
}

// Where a file of the swap's entry really is: beside its model, its own shadow standing in for one it lacks.
std::string Source(const Swap& s, const char* rel) {
    const char* stand = Stand(s, rel);
    return s.src + "\\" + (stand ? stand : rel);
}

// The swap whose own bike reads the .pkz's stock sound right now, on the thread doing it: the real bike's folder
// holds a sound mod that would be silent (kStockSound), so its loose sound files are skipped.
const Swap* volatile g_pkz;
volatile DWORD g_pkzThread;

struct PkzScope {
    const Swap* prev;
    DWORD prevThread;
    explicit PkzScope(const Swap* s) : prev(g_pkz), prevThread(g_pkzThread) { g_pkzThread = GetCurrentThreadId(), g_pkz = s; }
    ~PkzScope() { g_pkz = prev, g_pkzThread = prevThread; }
};

// The game's only way to a loose file: every reader ends at this jump to the CRT's fopen, the mxbsecure
// plugin's hook being behind it.
void* __cdecl HkFopen(const char* path, const char* mode) {
    if (path && mode && *mode == 'r' && g_pkz && g_pkzThread == GetCurrentThreadId())
        if (const char* rel = Under(path, g_pkz->bike); rel && IsSound(rel)) return nullptr;   // the .pkz's then
    if (path && mode && *mode == 'r' && g_own && g_ownThread == GetCurrentThreadId()) {
        const Swap& s = *g_own;
        const char* rel = Under(path, s.bike);
        const char* name = rel ? (std::max)(strrchr(rel, '\\'), strrchr(rel, '/')) : nullptr;
        if (rel && _strnicmp(rel, "paints", 6) && Hidden(name ? name + 1 : rel)) {   // a swap's subfolders too
            if (s.installed && !Stand(s, rel)) return g_fopen(path, mode);   // the folder is the swap: not hidden from its owner
            const std::string own = Source(s, rel);
            if (Exists(own) || Exists(own + ".mxbsecure")) {
                if (InterlockedIncrement(&g_ownLogs) < 40) Log("your bike: read %s (named as the real bike's)", own.c_str());
                return g_fopen(own.c_str(), mode);
            }
        }
    }
    if (path && mode && *mode == 'r')
        for (const Swap& s : g_swaps) {
            if (const char* rel = s.hide ? Under(path, s.bike) : nullptr; rel && Hidden(rel)) {
                if (EndsWith(rel, ".edf") && InterlockedIncrement(&g_fileLogs) < 80)
                    Log("stock: the game asked for %s\\%s and gets the .pkz's", s.bike.c_str(), rel);
                return nullptr;
            }
            if (const char* rel = Under(path, s.entry)) {
                if (IsSound(rel) && s.sound != kOwnSound)   // HkOpen sends these to the real bike's folder
                    return s.sound == kStockSound ? nullptr : g_fopen((g_bikes + "\\" + s.bike + "\\" + rel).c_str(), mode);
                if (void* f = g_fopen(path, mode)) return f;
                const std::string own = Source(s, rel);
                void* f = g_fopen(own.c_str(), mode);
                if (f && EndsWith(rel, ".edf") && InterlockedIncrement(&g_fileLogs) < 80) Log("your bike: read %s", own.c_str());
                return f;
            }
        }
    return g_fopen(path, mode);
}

// The game's file open: the loose file, else the bike's .pkz. What neither the entry nor the swap has comes from
// the real bike, as for any folder over a .pkz. The sound follows SoundSet: unless it is the swap's own,
// every sound file comes from the real bike, loose or the .pkz's as the game reads it, or the .pkz's only.
int __fastcall HkOpen(int* out, const char* path) {
    if (path)
        for (const Swap& s : g_swaps)
            if (const char* rel = Under(path, s.entry)) {
                if (IsSound(rel) && s.sound != kOwnSound) {
                    PkzScope pkz(s.sound == kStockSound ? &s : nullptr);
                    return g_open(out, (g_bikes + "\\" + s.bike + "\\" + rel).c_str());
                }
                const std::string own = Source(s, rel);
                if (Exists(path) || Exists(own) || Exists(own + ".mxbsecure")) break;
                return g_open(out, (g_bikes + "\\" + s.bike + "\\" + rel).c_str());
            }
    return g_open(out, path);
}

// A locked swap opens only for the account it was made for, through the mxbsecure plugin.
bool Opens(const Swap& s) {
    for (const std::string& f : s.locked) {
        void* h = g_fopen((s.src + "\\" + f).c_str(), "rb");
        if (!h) return false;
        g_fclose(h);
    }
    return true;
}

using GfxLoad_t = int(__fastcall*)(int, int);
GfxLoad_t g_gfxLoad;

// The game loads a bike's gfx templates once, from its folder; for one of our entries that is the swap.
int __fastcall HkGfxLoad(int idx, int mode) {
    OwnScope own(SwapOfEntry(idx));
    return g_gfxLoad(idx, mode);
}

// SEH only: a bad block or table leaves the game's own index. paint: the picked paint's name when the
// call takes one; it stays if the swap has that paint, else it becomes the swap's first.
int Remap(void* block, int bikeIdx, int hook, const char** paint = nullptr) {
    static const char* const kHook[] = {"copy", "build", "deferred", "paint"};
    __try {
        const uintptr_t first = g_base + mxb::RVA_VEHICLES + mxb::VEH_GFX, delta = (uintptr_t)block - first;
        const bool menu = (uintptr_t)block == g_base + mxb::RVA_MENU_GFX;   // always the player's own pick
        if (!menu && ((uintptr_t)block < first || delta % mxb::VEHICLE_STRIDE || delta / mxb::VEHICLE_STRIDE >= mxb::VEHICLE_MAX))
            return bikeIdx;
        const int slot = menu ? mxb::VEHICLE_MAX : (int)(delta / mxb::VEHICLE_STRIDE);
        const char* bike = menu ? (const char*)BikeEntry(bikeIdx) + mxb::BIKE_FOLDER
            : (const char*)(g_base + mxb::RVA_VEHICLES + (uintptr_t)slot * mxb::VEHICLE_STRIDE + mxb::VEH_BIKE);
        if (!bike) return bikeIdx;
        int result = bikeIdx;
        if (menu || *(const int*)(g_base + mxb::RVA_OWN_VEHICLE) - 1 == slot) {
            for (const Swap& s : g_swaps) {
                if (_stricmp(s.bike.c_str(), bike)) continue;
                const int idx = BikeIndexOf(s.entry.c_str());
                const uintptr_t entry = BikeEntry(idx);
                if (!entry || !Opens(s)) continue;
                // The track's templates. The menu's builder reads the entry's files itself.
                if (!menu && !*(const int*)(entry + mxb::BIKE_GFX_STATE)) HkGfxLoad(idx, 0);
                if (!menu && !*(const int*)(entry + mxb::BIKE_GFX_STATE)) continue;
                result = idx;
                if (paint && !s.paints.empty() && (!*paint || !PaintRow(idx, *paint))) *paint = s.paints[0].c_str();
            }
        }
        if (!InterlockedExchange(&g_logged[hook][slot], 1))
            Log("%s %s %d bike '%.40s': index %d -> %d%s, paint '%.40s'", menu ? "menu" : "track", kHook[hook], slot, bike, bikeIdx, result,
                result != bikeIdx ? " (your swap)" : "", paint && *paint ? *paint : "");
        return result;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return bikeIdx;
    }
}

using Copy_t = int64_t(__fastcall*)(void*, int, int, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t);
using Build_t = int64_t(__fastcall*)(void*, int, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t);
using Deferred_t = int64_t(__fastcall*)(void*, int, int, void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
using Paint_t = int64_t(__fastcall*)(void*, int, const char*, int*);
Copy_t g_copy;
Build_t g_build;
Deferred_t g_deferred;
Paint_t g_paint;

int64_t __fastcall HkCopy(void* b, int bike, int tyre, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                          uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11) {
    const int idx = Remap(b, bike, 0);
    OwnScope own(idx != bike ? SwapOfEntry(idx) : nullptr);
    return g_copy(b, idx, tyre, a3, a4, a5, a6, a7, a8, a9, a10, a11);
}
int64_t __fastcall HkBuild(void* b, int bike, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                           uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12,
                           uint64_t a13, uint64_t a14, uint64_t a15, uint64_t a16, uint64_t a17, uint64_t a18) {
    const int idx = Remap(b, bike, 1, (const char**)&a2);
    OwnScope own(idx != bike ? SwapOfEntry(idx) : nullptr);
    return g_build(b, idx, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17, a18);
}
int64_t __fastcall HkDeferred(void* b, int bike, int a2, void* a3, uint64_t a4, uint64_t a5, uint64_t a6,
                              uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12,
                              uint64_t a13, uint64_t a14, uint64_t a15, uint64_t a16, uint64_t a17, uint64_t a18,
                              uint64_t a19, uint64_t a20) {
    const int idx = Remap(b, bike, 2, (const char**)&a3);
    OwnScope own(idx != bike ? SwapOfEntry(idx) : nullptr);
    return g_deferred(b, idx, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17,
                      a18, a19, a20);
}
int64_t __fastcall HkPaint(void* b, int bike, const char* paint, int* out) {
    const int idx = Remap(b, bike, 3, &paint);
    OwnScope own(idx != bike ? SwapOfEntry(idx) : nullptr);
    return g_paint(b, idx, paint, out);
}

// Prologues as beta21f/21g ship them. Another build, or another plugin already hooked in here
// (its jump replaces the bytes), fails the check and the game is left alone.
bool Install() {
    static const uint8_t copy[] = {0x4C,0x89,0x4C,0x24,0x20,0x53,0x55,0x56,0x41,0x55,0x41,0x57,0x48,0x83,0xEC,0x60,
        0x49,0x63,0xD8,0x4C,0x63,0xFA,0x33,0xD2,0x41,0xB8,0x74,0x4C,0x00,0x00,0x48,0x8B,0xE9};
    static const uint8_t build[] = {0x4C,0x8B,0xDC,0x55,0x48,0x81,0xEC,0x90,0x03,0x00,0x00};
    static const uint8_t deferred[] = {0x48,0x89,0x5C,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57};
    static const uint8_t paint[] = {0x40,0x55,0x56,0x41,0x54,0x41,0x55,0x41,0x56,0x48,0x81,0xEC,0x90,0x03,0x00,0x00};
    static const uint8_t open[] = {0x40,0x53,0x41,0x54,0x41,0x55,0x41,0x56,0x48,0x81,0xEC,0x28,0x04,0x00,0x00};
    static const uint8_t call[] = {0xE8};
    static const uint8_t load[] = {0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57};
    const bool hooked = *(const uint8_t*)(g_base + mxb::RVA_VFS_OPEN) == 0xE9;
    const struct { uintptr_t rva; const uint8_t* bytes; size_t n; void* detour; void** orig; } site[] = {
        {mxb::RVA_BIKE_TEMPLATE_COPY, copy, sizeof(copy), (void*)&HkCopy, (void**)&g_copy},
        {mxb::RVA_BIKE_BUILD, build, sizeof(build), (void*)&HkBuild, (void**)&g_build},
        {mxb::RVA_BIKE_BUILD_DEFERRED, deferred, sizeof(deferred), (void*)&HkDeferred, (void**)&g_deferred},
        {mxb::RVA_BIKE_PAINT_LOOKUP, paint, sizeof(paint), (void*)&HkPaint, (void**)&g_paint},
        {mxb::RVA_BIKE_GFX_LOAD, load, sizeof(load), (void*)&HkGfxLoad, (void**)&g_gfxLoad},
        // FrostMod guards this one too: its 5-byte jump may be there first, and the hook goes in front of it.
        {mxb::RVA_VFS_OPEN + (hooked ? 5 : 0), open + (hooked ? 5 : 0), sizeof(open) - (hooked ? 5 : 0), nullptr, nullptr},
        {mxb::RVA_VFS_OPEN + mxb::VFS_OPEN_FOPEN, call, 1, nullptr, nullptr},
        {mxb::RVA_VFS_OPEN + mxb::VFS_OPEN_FCLOSE, call, 1, nullptr, nullptr},
    };
    for (const auto& s : site)
        if (memcmp((const void*)(g_base + s.rva), s.bytes, s.n)) {
            Log("the game code at 0x%zx is not the beta21f/21g bike builder (another game build, or another plugin "
                "hooks it): off, swaps show as without this plugin", (size_t)s.rva);
            return false;
        }
    // The jumps to the CRT that vfs_open calls. The jump is hooked, not the import slot behind it: that one
    // belongs to the mxbsecure plugin.
    const auto target = [](uintptr_t rva) { const uint8_t* c = (const uint8_t*)(g_base + rva); return (uint8_t*)c + 5 + *(const int*)(c + 1); };
    uint8_t* const fopenJmp = target(mxb::RVA_VFS_OPEN + mxb::VFS_OPEN_FOPEN);
    g_fclose = (Fclose_t)target(mxb::RVA_VFS_OPEN + mxb::VFS_OPEN_FCLOSE);
    if (fopenJmp[0] != 0xE9 && (fopenJmp[0] != 0xFF || fopenJmp[1] != 0x25)) {
        Log("the game's fopen is not where beta21f/21g has it: off, swaps show as without this plugin");
        return false;
    }
    if (MH_Initialize() != MH_OK) return false;
    const struct { void *at, *detour, **orig; } file[] = {{fopenJmp, (void*)&HkFopen, (void**)&g_fopen},
        {(void*)(g_base + mxb::RVA_VFS_OPEN), (void*)&HkOpen, (void**)&g_open}};
    for (const auto& f : file)
        if (MH_CreateHook(f.at, f.detour, f.orig) != MH_OK || MH_EnableHook(f.at) != MH_OK) {
            MH_DisableHook(MH_ALL_HOOKS);
            Log("could not hook the game's file open: off, swaps show as without this plugin");
            return false;
        }
    for (const auto& s : site)
        if (s.detour && (MH_CreateHook((void*)(g_base + s.rva), s.detour, s.orig) != MH_OK ||
                         MH_EnableHook((void*)(g_base + s.rva)) != MH_OK)) {
            MH_DisableHook(MH_ALL_HOOKS);
            Log("could not hook 0x%zx: off, swaps show as without this plugin", (size_t)s.rva);
            return false;
        }
    return true;
}

// The account the game itself is signed into, through its own steam_api64.dll (flat API, SteamUser019).
// 0 when the game runs without Steam.
uint64_t SteamId() {
    const HMODULE s = GetModuleHandleA("steam_api64.dll");
    if (!s) return 0;
    const auto client = (void* (*)())GetProcAddress(s, "SteamClient");
    const auto user = (int (*)())GetProcAddress(s, "SteamAPI_GetHSteamUser");
    const auto pipe = (int (*)())GetProcAddress(s, "SteamAPI_GetHSteamPipe");
    const auto getUser = (void* (*)(void*, int, int, const char*))GetProcAddress(s, "SteamAPI_ISteamClient_GetISteamUser");
    const auto getId = (uint64_t (*)(void*))GetProcAddress(s, "SteamAPI_ISteamUser_GetSteamID");
    if (!client || !user || !pipe || !getUser || !getId) return 0;
    void* c = client();
    void* u = c ? getUser(c, user(), pipe(), "SteamUser019") : nullptr;
    return u ? getId(u) : 0;
}

bool Licensed(const std::string& path) {
    std::string file;
    if (FILE* f = _fsopen(path.c_str(), "rb", _SH_DENYNO)) {
        char b[512];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) file.append(b, n);
        fclose(f);
    } else {
        Log("no mybikeswap.lic beside the plugin: off");
        return false;
    }
    const uint64_t id = SteamId();
    if (!id) {
        Log("Steam is not signed in: off");
        return false;
    }
    Log("Steam account %llu", (unsigned long long)id);
    if (const char* why = mybikeswap::LicenceProblem(file, kLicenceKey, id)) {
        Log("%s: off", why);
        return false;
    }
    Log("licensed to this Steam account");
    return true;
}

}  // namespace

extern "C" {
__declspec(dllexport) char* GetModID() { return (char*)GAME_MXB.plugin_id; }
__declspec(dllexport) int GetModDataVersion() { return GAME_MXB.plugin_data_version; }
__declspec(dllexport) int GetInterfaceVersion() { return kPluginInterfaceVersion; }

__declspec(dllexport) int Startup(char* savePath) {
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)&Startup,
                       &self);   // pinned: the hooks point into this module
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(self, p, MAX_PATH);
    std::string dir = p, game(MAX_PATH, '\0');
    dir.resize(dir.find_last_of('\\') + 1);
    game.resize(GetModuleFileNameA(nullptr, &game[0], MAX_PATH));
    game.resize(game.find_last_of('\\') + 1);
    std::string save = savePath ? savePath : "";
    if (!save.empty() && save.back() != '\\') save += '\\';
    g_log = _fsopen((dir + "mybikeswap.log").c_str(), "w", _SH_DENYWR);
    g_base = (uintptr_t)GetModuleHandleA(nullptr);
    Log("My Bike Swap " MYBIKESWAP_VERSION ", %d bikes listed so far", *(const int*)(g_base + mxb::RVA_BIKE_COUNT));
    if (!Licensed(dir + "mybikeswap.lic")) return 0;
    Prepare(save, game, dir + "mybikeswap.ini");
    if (g_swaps.empty()) Log("no swap found in %s", g_bikes.c_str());
    else if (Install()) {
        bool fresh = false;   // a bike or a paint the boot scan didn't see
        for (const Swap& s : g_swaps) {
            const int entry = BikeIndexOf(s.entry.c_str());
            fresh |= entry < 0;
            for (const std::string& p : s.paints) fresh |= p.size() < 0x20 && !PaintRow(entry, p.c_str());
        }
        if (fresh) {
            Rescan();
            Log("bike list read again: %d bikes", *(const int*)(g_base + mxb::RVA_BIKE_COUNT));
        }
        AddPaints();
        for (const Swap& s : g_swaps) if (!Opens(s)) Log("%s: the locked swap does not open for this account, it stays stock", s.bike.c_str());
        Log("on: your own bike draws its swap, everyone else sees stock");
    }
    return 0;
}
__declspec(dllexport) void Shutdown() {
    MH_DisableHook(MH_ALL_HOOKS);
    for (const std::string& d : g_bikes.empty() ? std::vector<std::string>() : List(g_bikes, true)) {
        bool wanted = false;
        for (const Swap& s : g_swaps) wanted |= !_stricmp(s.entry.c_str(), d.c_str());
        if (!wanted && Ours(d)) Remove(g_bikes + "\\" + d), Log("removed %s: its swap is gone", d.c_str());
    }
    if (g_log) fclose(g_log), g_log = nullptr;
}
__declspec(dllexport) void EventInit(void*, int) {
    if (g_copy) AddPaints();   // a mod reload (FrostMod) rebuilds the list without them
    for (const Swap& s : g_swaps)
        Log("%s: '%s' is %s", s.bike.c_str(), s.folder.c_str(),
            BikeIndexOf(s.entry.c_str()) >= 0 ? "in the bike list" : "not in the bike list: it stays stock");
}
__declspec(dllexport) void EventDeinit() {}
__declspec(dllexport) void RunInit(void*, int) {}
__declspec(dllexport) void RunDeinit() {}
__declspec(dllexport) void RunStart() {}
__declspec(dllexport) void RunStop() {}
__declspec(dllexport) void RunLap(void*, int) {}
__declspec(dllexport) void RunSplit(void*, int) {}
__declspec(dllexport) void RunTelemetry(void*, int, float, float) {}
}
