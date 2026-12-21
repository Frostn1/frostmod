// mybikeswap.dlo - My Bike Swap: a modelswap drawn on one rider's bike only. Every other bike stays
// stock, nothing is sent to anyone, and physics never changes. Your own swap goes on your bike; riders.txt
// gives other riders theirs.
//
// A swap is installed like any other: mods\bikes\<bike>\ with model.edf (or a locked model.edf.mxbsecure)
// beside the bike's own <bike>.pkz. The game alone would draw it on every rider on that bike. Here:
//   - the game's file opens are hooked, and that folder's look and sound files are hidden, so the game falls
//     back to the .pkz: the real bike is stock for everyone (Hidden);
//   - each swap gets a bike-list entry mods\bikes\MyBikeSwap_<hash>: the game's own 250xf base files from
//     bikes.pkz, nothing else. Any file it lacks is read from the swap's folder, then from the real bike's
//     .pkz, which is what the game does with the folder itself (HkOpen, HkFopen);
//   - while the game builds the own rider's bike gfx, on track or in the main menu, the hooks hand it that
//     entry's index instead of the real bike's. Files read during that build that name the real bike's folder
//     (a stock .hrc names bikes\<bike>\model.edf) come from the swap when it has them (OwnScope). The vehicle record's bike folder (+0x30), which physics
//     and the server read, is never written. A shadow mesh the game asks for by a name the swap lacks is the
//     swap's own low model, not the real bike's (Stands).
// A locked file opens through the mxbsecure plugin's own hook; when it doesn't open (another account's
// file) the bike stays stock (Opens).
// 1.0.2 and older read swaps from <save>\My Bike Swap\ (the model may sit one or two folders down), named for the bike or mapped in mybikeswap.ini
// ([swaps] <bike> = <folder>). Those still work and win over mods\bikes.
// mods\My Bike Swap\riders.txt lists other riders: GUID, model, shadow (src/mybikeswap_riders.h). Each gets an
// entry the same way. The game keeps every rider's GUID in its roster (each client sends its own when it joins,
// the server passes it on), so a bike is matched to its line by GUID (GuidOf). A saved replay holds names only:
// the listed riders' names seen live are kept in names.txt beside the list. A broadcaster's files are locked to
// the broadcaster's account, so they open on that PC only and need the mxbsecure plugin, which looks in mods.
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
#include <map>
#include <mutex>
#include <thread>
#include <share.h>
#include <string>
#include <utility>
#include <vector>

#include "MinHook.h"
#include "miniz.h"
#include "mybikeswap_licence.h"
#include "mybikeswap_riders.h"
#include "mybikeswap_view.h"
#include "pluginsdk.h"
#include <psapi.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#include "offsets.h"

namespace {

// The Frost Models store's licence signing key (LICENCE_SIGNING_KEY on the platform).
constexpr uint8_t kLicenceKey[32] = {0xad, 0x4d, 0x04, 0x77, 0xf7, 0xab, 0x5e, 0x95, 0x84, 0x09, 0x9d,
                                     0x72, 0xbe, 0xfd, 0xf6, 0x5d, 0xf7, 0x33, 0x61, 0x18, 0x0b, 0x8c,
                                     0x12, 0x54, 0x3d, 0xb9, 0x89, 0xc5, 0x63, 0x69, 0x14, 0x7d};

constexpr const char* kPrefix = "MyBikeSwap_";
constexpr const char* kMarker = "mybikeswap.txt";
constexpr const char* kBase = "bikes/250xf/";   // stock base files: every install has bikes.pkz
constexpr int kViewSlots = 4;                    // other riders' swaps by view key at once

// src: the swap's own folder. installed: it is in mods\bikes. hide: mods\bikes\<bike> has loose files to hide.
// locked: its locked files, full paths as the game opens them. guid, model, shadow: a line of riders.txt; its
// bike is empty until that rider is seen on one, unless the model's folder is named for a bike.
struct Swap {
    std::string bike, folder, entry, src;
    bool installed, hide;
    std::vector<std::string> paints, locked;
    std::string guid, model, shadow;
    int opens = -1;      // its locked files open on this account: -1 not asked yet
    bool late = false;   // its bike was found after the game loaded it
    int view = -1;       // a view-key slot (another rider's swap for a while): its index, guid "-" while free
    // Shadow meshes the game asks for that the swap doesn't ship, and its own file read in their place (Stands).
    std::vector<std::pair<std::string, std::string>> stands = {};
};

uintptr_t g_base;
FILE* g_log;
std::vector<Swap> g_swaps;
std::string g_bikes;    // <mods>\bikes
std::string g_riders;   // <mods>\My Bike Swap
std::string g_me;       // this account's GUID
std::map<std::string, std::string> g_names;   // listed riders' names -> GUID, as last seen live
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

// Only the shallow shape Build makes, so a folder of ours never takes anything else with it.
void Remove(const std::string& dir) {
    for (const std::string& f : List(dir + "\\paints", false)) DeleteFileA((dir + "\\paints\\" + f).c_str());
    RemoveDirectoryA((dir + "\\paints").c_str());
    for (const std::string& f : List(dir, false)) DeleteFileA((dir + "\\" + f).c_str());
    RemoveDirectoryA(dir.c_str());
}

bool LinkOrCopy(const std::string& from, const std::string& to) {
    return CreateHardLinkA(to.c_str(), from.c_str(), nullptr) || CopyFileA(from.c_str(), to.c_str(), FALSE);
}

bool WriteText(const std::string& path, const std::string& text) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") || !f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    return fclose(f) == 0 && ok;
}

std::string ReadText(const std::string& path) {
    std::string out;
    if (FILE* f = _fsopen(path.c_str(), "rb", _SH_DENYNO)) {
        char b[4096];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) out.append(b, n);
        fclose(f);
    }
    return out;
}

bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool EndsWith(const std::string& s, const char* end) {
    const size_t n = strlen(end);
    return s.size() >= n && !_stricmp(s.c_str() + s.size() - n, end);
}

// The locked files of a swap folder, as the game opens them.
std::vector<std::string> Locked(const std::string& dir) {
    std::vector<std::string> out;
    for (const std::string& f : List(dir, false)) if (EndsWith(f, ".edf.mxbsecure")) out.push_back(dir + "\\" + f.substr(0, f.size() - 10));
    return out;
}

bool HasModel(const std::string& dir) {
    for (const std::string& f : List(dir, false)) if (EndsWith(f, ".edf") || EndsWith(f, ".edf.mxbsecure")) return true;
    return false;
}

// The swap's own shadow meshes, for the files the game's shadow blocks name and the swap lacks. A bike's gfx.cfg
// casts the shadow from a low model (shadow { file = model_shadow.edf }, 250xf_s.edf) and its ground shadow from
// another (ambientshadow); a swap often ships its own under another name (<name>_s.edf, <name>_as.edf). Without
// this the lacking name is read from the real bike's .pkz and the swap casts the stock bike's shadow. The names
// are its gfx.cfg's, or the stock bikes' model_shadow.edf when it has none and the .pkz's gfx.cfg is used.
std::vector<std::pair<std::string, std::string>> Stands(const std::string& dir) {
    const auto has = [&](const std::string& f) { return Exists(dir + "\\" + f) || Exists(dir + "\\" + f + ".mxbsecure"); };
    std::string low, ground;   // the swap's own: shadow, ambient shadow
    for (const std::string& f : List(dir, false)) {
        const std::string n = EndsWith(f, ".mxbsecure") ? f.substr(0, f.size() - 10) : f;
        if (low.empty() && (EndsWith(n, "_s.edf") || EndsWith(n, "_shadow.edf"))) low = n;
        if (ground.empty() && EndsWith(n, "_as.edf")) ground = n;
    }
    std::vector<std::pair<std::string, std::string>> out;
    const auto stand = [&](const std::string& name, const std::string& own) {
        if (own.empty() || name.empty() || name.find_first_of("\\/:") != std::string::npos || has(name)) return;
        for (const auto& o : out) if (!_stricmp(o.first.c_str(), name.c_str())) return;
        out.push_back({name, own});
    };
    FILE* f = nullptr;
    if (fopen_s(&f, (dir + "\\gfx.cfg").c_str(), "rb") || !f) {
        stand("model_shadow.edf", low);
        return out;
    }
    std::string prev, block;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) {
        std::string line = Trim(buf);
        if (line.size() > 1 && line.back() == '{') prev = Trim(line.substr(0, line.size() - 1)), line = "{";
        if (line == "{") block = prev;
        else if (line == "}") block.clear();
        else if (const size_t eq = line.find('='); eq != std::string::npos && !_stricmp(Trim(line.substr(0, eq)).c_str(), "file")) {
            const std::string v = Trim(line.substr(eq + 1));
            if (!_stricmp(block.c_str(), "shadow")) stand(v, low);
            else if (!_stricmp(block.c_str(), "ambientshadow")) stand(v, ground);
        }
        if (!line.empty()) prev = line;
    }
    fclose(f);
    return out;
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

    // A list line is a model and a shadow. The .pkz's own .hrc files would load the .pkz's model, so the parts of
    // the listed one are named here as every swap names them, unless its folder has its own.
    if (!s.guid.empty())
        for (const char* part : {"chassis", "steer", "fsusp", "rsusp"}) {
            const std::string file = std::string("\\") + part + ".hrc", node = *part == 'c' ? "" : std::string("\tname = ") + part + "\r\n";
            if (!Exists(s.src + file) && !WriteText(dir + file, "level0\r\n{\r\n\tscene = model.edf\r\n" + node + "\tswitch = 0\r\n}\r\n")) return false;
        }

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

bool Ours(const std::string& d) {
    return !_strnicmp(d.c_str(), kPrefix, strlen(kPrefix)) &&
           GetFileAttributesA((g_bikes + "\\" + d + "\\" + kMarker).c_str()) != INVALID_FILE_ATTRIBUTES;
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
        else want.push_back({bike, folder, "", src, in, in || installed(bike), {}, Locked(src), "", "", ""});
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
    g_riders = bikes.substr(0, bikes.size() - 5) + "My Bike Swap";
    std::vector<std::string> bad;
    for (const mybikeswap::Rider& r : mybikeswap::ParseRiders(ReadText(g_riders + "\\riders.txt"), g_riders, bad)) {
        const std::string src = r.model.substr(0, r.model.find_last_of('\\')), folder = src.substr(src.find_last_of('\\') + 1);
        Swap w{BikeFor(folder), folder, "", src, false, false, {}, {}, r.guid, r.model, r.shadow};
        bool ok = true;
        for (const bool shadow : {false, true}) {
            const std::string& f = shadow ? r.shadow : r.model;
            const bool locked = shadow ? r.shadowLocked : r.modelLocked;
            if (f.empty()) continue;
            if (!Exists(locked ? f + ".mxbsecure" : f)) Log("%s: there is no %s%s, that rider stays stock", r.guid.c_str(), f.c_str(), locked ? ".mxbsecure" : ""), ok = false;
            if (locked) w.locked.push_back(f);
        }
        if (ok) want.push_back(w);
    }
    for (const std::string& b : bad) Log("%s: left out", b.c_str());
    // View-key slots: entries ready for other riders' swaps that arrive while riding with them (ViewLoop). Their files
    // are only ever in memory, under these paths.
    if (GetPrivateProfileIntA("view", "off", 0, iniPath.c_str()) == 0)
        for (int k = 0; k < kViewSlots; ++k) {
            const std::string src = g_riders + "\\view\\" + std::to_string(k);
            Swap w{"", "view " + std::to_string(k), "", src, false, false, {}, {src + "\\model.edf", src + "\\model_shadow.edf"}, "-",
                   src + "\\model.edf", src + "\\model_shadow.edf"};
            w.view = k;
            want.push_back(w);
        }

    mz_zip_archive pkz{};
    bool open = false;
    for (Swap& w : want) {
        const std::string& bike = w.view >= 0 ? w.folder : w.guid.empty() ? w.bike : w.guid;
        if (!open && !(open = mz_zip_reader_init_file(&pkz, (gameDir + "bikes.pkz").c_str(), 0))) {
            Log("cannot read %sbikes.pkz: off", gameDir.c_str());
            return;
        }
        uint32_t h = 2166136261u;   // FNV-1a: the same bike, or the same line, always gets the same folder
        for (const char c : w.guid.empty() ? bike : w.guid + w.model) h = (h ^ (uint8_t)tolower((uint8_t)c)) * 16777619u;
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
        g_swaps.push_back(w);
        Log("%s: swap found in %s%s, ready as %s", bike.c_str(), w.src.c_str(), w.locked.empty() ? "" : " (locked file)", name);
        for (const auto& st : w.stands) Log("%s: its shadow %s is the swap's %s", bike.c_str(), st.first.c_str(), st.second.c_str());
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

bool HasRiders() {
    for (const Swap& s : g_swaps) if (!s.guid.empty()) return true;
    return false;
}

// Lists a rider's own paint of the real bike under that rider's entry too, so the paint they ride with is drawn.
void RiderPaint(int bike, int entry, const char* name) {
    int& count = *(int*)(g_base + mxb::RVA_PAINT_COUNT);
    const uintptr_t row = PaintRow(bike, name);
    if (!row || PaintRow(entry, name) || count >= *(const int*)(g_base + mxb::RVA_PAINT_CAP)) return;
    const uintptr_t to = *(const uintptr_t*)(g_base + mxb::RVA_PAINT_TABLE) + (uintptr_t)count * mxb::PAINT_STRIDE;
    memcpy((void*)to, (const void*)row, mxb::PAINT_STRIDE);
    *(int*)(to + mxb::PAINT_BIKE) = entry;
    ++count;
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
    // Room for the paints listed riders pick (RiderPaint): a build under way never sees the table move.
    if (HasRiders() && cap < count + 1024) {
        void* grown = grow((void*)tab, (count + 1024) * mxb::PAINT_STRIDE);
        if (!grown) return;
        tab = (uintptr_t)grown;
        cap = count + 1024;
    }
    for (const Swap& s : g_swaps) {
        const int bike = BikeIndexOf(s.bike.c_str()), entry = BikeIndexOf(s.entry.c_str());
        if (!s.guid.empty() || bike < 0 || entry < 0) continue;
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

// A bike's look and sound, not its physics: what of a swap only its owner gets. Paints are files in a subfolder.
bool Hidden(const char* rel) {
    if (strpbrk(rel, "/\\")) return false;
    const char* dot = strrchr(rel, '.');
    if (!dot) return false;
    for (const char* e : {".edf", ".hrc", ".tga", ".dds", ".bmp", ".png", ".jpg", ".shd", ".wav", ".scl"}) if (!_stricmp(dot, e)) return true;
    return !_stricmp(rel, "gfx.cfg") || !_stricmp(rel, "sfx.cfg");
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

// Where a file of the swap's entry really is: the two a list line names, else beside the model, its own shadow
// standing in for one it lacks.
std::string Source(const Swap& s, const char* rel) {
    if (!s.guid.empty() && !_stricmp(rel, "model.edf")) return s.model;
    if (!s.shadow.empty() && (!_stricmp(rel, "model_shadow.edf") || !_stricmp(rel, "model_s.edf"))) return s.shadow;
    const char* stand = Stand(s, rel);
    return s.src + "\\" + (stand ? stand : rel);
}

// The game's only way to a loose file: every reader ends at this jump to the CRT's fopen, the mxbsecure
// plugin's hook being behind it.
void* __cdecl HkFopen(const char* path, const char* mode) {
    if (path && mode && *mode == 'r' && g_own && g_ownThread == GetCurrentThreadId()) {
        const Swap& s = *g_own;
        const char* rel = Under(path, s.bike);
        const char* name = rel ? (std::max)(strrchr(rel, '\\'), strrchr(rel, '/')) : nullptr;
        if (rel && _strnicmp(rel, "paints", 6) && Hidden(name ? name + 1 : rel)) {   // a swap's subfolders too
            if (s.installed && !Stand(s, rel)) return g_fopen(path, mode);   // the folder is the swap: not hidden from its owner
            const std::string own = Source(s, rel);   // a list line's model and shadow are where it names them
            if (Exists(own) || Exists(own + ".mxbsecure")) {
                if (InterlockedIncrement(&g_ownLogs) < 40)
                    Log("%s: read %s (named as the real bike's)", s.guid.empty() ? "your bike" : s.guid.c_str(), own.c_str());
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
                if (void* f = g_fopen(path, mode)) return f;
                void* f = g_fopen(Source(s, rel).c_str(), mode);
                if (f && EndsWith(rel, ".edf") && InterlockedIncrement(&g_fileLogs) < 80)
                    Log("%s: read %s", s.guid.empty() ? "your bike" : s.guid.c_str(), Source(s, rel).c_str());
                return f;
            }
        }
    return g_fopen(path, mode);
}

// The game's file open: the loose file, else the bike's .pkz. What neither the entry nor the swap has comes from
// the real bike, as for any folder over a .pkz.
int __fastcall HkOpen(int* out, const char* path) {
    if (path)
        for (const Swap& s : g_swaps)
            if (const char* rel = Under(path, s.entry)) {
                const std::string own = Source(s, rel);
                if (s.bike.empty() || Exists(path) || Exists(own) || Exists(own + ".mxbsecure") || (s.view >= 0 && own == s.model) ||
                    (s.view >= 0 && own == s.shadow)) break;
                return g_open(out, (g_bikes + "\\" + s.bike + "\\" + rel).c_str());
            }
    return g_open(out, path);
}

// A locked swap opens only for the account it was made for, through the mxbsecure plugin. Asked once: opening
// decrypts the whole file, about a second for a big model.
bool Opens(Swap& s) {
    if (s.opens < 0) {
        s.opens = 1;
        for (const std::string& f : s.locked) {
            void* h = g_fopen(f.c_str(), "rb");
            if (!h) { s.opens = 0; break; }
            g_fclose(h);
        }
    }
    return s.opens;
}

// The rider in a roster slot: the identity block that rider's own game sent. False when the slot is free.
bool RosterSlot(int k, int* id, std::string* guid, std::string* name) {
    const uintptr_t slot = g_base + mxb::RVA_ROSTER + (uintptr_t)k * mxb::ROSTER_STRIDE;
    if (*(const int*)slot < 1) return false;
    char hex[19];
    for (int b = 0; b < 9; ++b) sprintf_s(hex + 2 * b, 3, "%02X", *(const uint8_t*)(slot + mxb::ROSTER_GUID + 8 - b));
    *id = *(const int*)(slot + mxb::ROSTER_ID);
    *guid = hex;
    name->assign((const char*)slot + mxb::ROSTER_NAME, strnlen((const char*)slot + mxb::ROSTER_NAME, 32));
    return true;
}

using GfxLoad_t = int(__fastcall*)(int, int);
GfxLoad_t g_gfxLoad;

// The game loads a bike's gfx templates once, from its folder; for one of our entries that is the swap.
int __fastcall HkGfxLoad(int idx, int mode) {
    OwnScope own(SwapOfEntry(idx));
    return g_gfxLoad(idx, mode);
}

// Keeps the listed riders' names for the replays, which hold no GUID.
void NoteNames() {
    int id;
    std::string guid, name, all;
    bool fresh = false;
    for (int k = 0; k < mxb::ROSTER_MAX; ++k) {
        if (!RosterSlot(k, &id, &guid, &name)) continue;
        for (const Swap& s : g_swaps) if (s.guid == guid && g_names[name] != guid) g_names[name] = guid, fresh = true;
    }
    if (!fresh) return;
    for (const auto& n : g_names) if (!n.second.empty()) all += n.second + " " + n.first + "\r\n";
    WriteText(g_riders + "\\names.txt", all);
}

// The GUID of the rider a vehicle record is drawn for, or "". Live: vehicle -> the load request that made it ->
// the roster slot of that connection. A replay has neither: vehicle -> the replay's own rider list -> the GUID that
// name had when it was seen live.
std::string GuidOf(int vehicle, bool replay) {
    int id;
    std::string guid, name;
    if (replay) {
        const int k = *(const int*)(g_base + mxb::RVA_VEHICLES + (uintptr_t)vehicle * mxb::VEHICLE_STRIDE + mxb::VEH_REPLAY_SLOT);
        if (k < 0 || k >= mxb::REPLAY_RIDER_MAX) return "";
        const char* n = (const char*)(g_base + mxb::RVA_REPLAY_RIDERS + (uintptr_t)k * mxb::REPLAY_RIDER_STRIDE + mxb::REPLAY_RIDER_NAME);
        const auto it = g_names.find(std::string(n, strnlen(n, 32)));
        return it == g_names.end() ? "" : it->second;
    }
    for (int i = 0; i < mxb::LOAD_REQUEST_MAX; ++i) {
        const int* req = (const int*)(g_base + mxb::RVA_LOAD_REQUESTS + (uintptr_t)i * mxb::LOAD_REQUEST_STRIDE);
        if (!req[0] || req[0x30 / 4] != vehicle + 1) continue;
        for (int k = 0; k < mxb::ROSTER_MAX; ++k)
            if (RosterSlot(k, &id, &guid, &name) && id == req[1]) return guid;
    }
    return "";
}

// The swap for that rider on that bike, or null. A list line with no bike takes the first one its rider is on.
Swap* SwapFor(const std::string& guid, bool own, const char* bike, bool menu) {
    for (Swap& s : g_swaps) {
        if (s.guid.empty() || s.guid != guid) continue;
        if (s.bike.empty() && !menu) s.bike = bike, s.late = true;
        if (!_stricmp(s.bike.c_str(), bike)) return &s;
    }
    if (own) for (Swap& s : g_swaps) if (s.guid.empty() && !_stricmp(s.bike.c_str(), bike)) return &s;
    return nullptr;
}

// Apart from Remap: __try allows no C++ objects beside it.
int SwapEntry(int slot, bool menu, bool replay, const char* bike, int bikeIdx, const char** paint) {
    const bool own = menu || (!replay && *(const int*)(g_base + mxb::RVA_OWN_VEHICLE) - 1 == slot);
    const bool riders = !menu && HasRiders();
    if (riders && !replay) NoteNames();
    Swap* s = SwapFor(own ? g_me : riders ? GuidOf(slot, replay) : "", own, bike, menu);
    if (!s) return bikeIdx;
    const int idx = BikeIndexOf(s->entry.c_str());
    const uintptr_t entry = BikeEntry(idx);
    if (!entry || !Opens(*s)) return bikeIdx;
    // The game loads every entry with the track. One whose bike wasn't known then is loaded again, now that it is.
    if (s->late) {
        s->late = false;
        *(int*)(entry + mxb::BIKE_GFX_STATE) = *(int*)(entry + mxb::BIKE_COCKPIT_STATE) = 0;
    }
    // The track's templates. The menu's builder reads the entry's files itself.
    if (!menu && !*(const int*)(entry + mxb::BIKE_GFX_STATE)) HkGfxLoad(idx, 0);
    if (!menu && !*(const int*)(entry + mxb::BIKE_GFX_STATE)) return bikeIdx;
    if (paint && *paint && !s->guid.empty()) RiderPaint(bikeIdx, idx, *paint);
    if (paint && !s->paints.empty() && (!*paint || !PaintRow(idx, *paint))) *paint = s->paints[0].c_str();
    return idx;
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
        const bool replay = !*bike;   // the replay's builder (0xBB510) leaves the record's bike name empty
        if (replay && BikeEntry(bikeIdx)) bike = (const char*)BikeEntry(bikeIdx) + mxb::BIKE_FOLDER;
        const int result = SwapEntry(slot, menu, replay, bike, bikeIdx, paint);
        if (!InterlockedExchange(&g_logged[hook][slot], 1))
            Log("%s %s %d bike '%.40s': index %d -> %d%s, paint '%.40s'", menu ? "menu" : replay ? "replay" : "track", kHook[hook], slot, bike, bikeIdx, result,
                result != bikeIdx ? " (swap)" : "", paint && *paint ? *paint : "");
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
    // Past 10 loaded bikes the game draws the rest as low-detail stand-ins. A grid of swaps is one bike each.
    if (HasRiders()) {
        static const uint8_t cap[] = {0x83, 0xFA, 0x0A, 0x7D};   // cmp edx, 10; jge
        uint8_t* at = nullptr;
        for (uint8_t *c = (uint8_t*)(g_base + mxb::RVA_BIKE_GFX_LOAD), *end = c + 0x100; c < end && !at; ++c)
            if (*c == 0xE8)
                for (uint8_t *l = c + 5 + *(const int*)(c + 1), *t = l; (uintptr_t)l > g_base && (uintptr_t)l < g_base + 0x100000 && t < l + 0x80 && !at; ++t)
                    if (!memcmp(t, cap, sizeof(cap))) at = t + 2;
        DWORD was;
        if (at && VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &was)) *at = 0x7F, VirtualProtect(at, 1, was, &was);
        else Log("the 10 bike limit is not where beta21f/21g has it: later riders may show low-detail bikes");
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

// ---- view keys: other riders' swaps while you ride with them ----------------------------------------------
// ViewLoop (its own thread) reports the server, track and rider list every 30 s and gets a view key for each listed
// rider who shares a swap (src/mybikeswap_view.h). Their locked files are fetched into memory and handed to the
// mxbsecure plugin with the key (mxbsecure_view_open): it keeps them in memory under a view slot's paths and opens
// them only until the key's expiry. The game thread (ViewTick, from Draw) puts the rider's GUID on the slot, which
// makes the slot that rider's swap, and when the key runs out without a renewal takes it off and rebuilds that
// rider stock: the game's own rider re-load (CHANGEINFO), after its gfx are torn down as session end does.

using ViewOpen_t = int64_t (*)(const char*, const uint8_t*, size_t, const uint8_t*, size_t);
using ViewRenew_t = int64_t (*)(const char*, const uint8_t*, size_t);
using ViewClose_t = int64_t (*)(const char*);
ViewOpen_t g_viewOpen;
ViewRenew_t g_viewRenew;
ViewClose_t g_viewClose;

struct ViewSlot {
    std::string owner, bike;   // set by ViewLoop when its files are held
    uint64_t expires = 0;      // unix s: the earliest of its files' keys
    bool held = false;         // ViewLoop: the files are in the mxbsecure plugin
    bool applied = false;      // game thread: the slot's Swap carries the owner's GUID
};
ViewSlot g_slot[kViewSlots];
std::mutex g_viewMu;
std::string g_server, g_track;   // from EventInit, under g_viewMu
std::string g_licence;           // mybikeswap.lic, for the control plane
std::string g_api = "https://api.mxbsecure.com";
std::vector<std::string> g_rebuild;   // game thread: GUIDs whose bike is to be built again
std::string g_notice, g_noticeSub;
ULONGLONG g_noticeUntil;

uint64_t UnixNow() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10000000ull - 11644473600ull;
}

Swap* ViewSwap(int k) {
    for (Swap& s : g_swaps) if (s.view == k) return &s;
    return nullptr;
}

// The mxbsecure plugin's view exports, from whichever loaded module has them (it is mxbsecure-plugin.dlo today).
bool FindViewExports() {
    HMODULE mods[512];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) return false;
    for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 512; ++i)
        if (auto open = (ViewOpen_t)GetProcAddress(mods[i], "mxbsecure_view_open")) {
            g_viewOpen = open;
            g_viewRenew = (ViewRenew_t)GetProcAddress(mods[i], "mxbsecure_view_renew");
            g_viewClose = (ViewClose_t)GetProcAddress(mods[i], "mxbsecure_view_close");
            return g_viewRenew && g_viewClose;
        }
    return false;
}

// One request to the control plane. The HTTP status (0: not reached); the answer in *out, at most `cap` bytes.
DWORD Http(const wchar_t* verb, const std::string& path, const std::string& body, std::string* out, size_t cap) {
    URL_COMPONENTS u{sizeof(u)};
    wchar_t host[256], wpath[1024];
    const std::wstring api(g_api.begin(), g_api.end()), full = api + std::wstring(path.begin(), path.end());
    u.lpszHostName = host, u.dwHostNameLength = 256, u.lpszUrlPath = wpath, u.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(full.c_str(), 0, 0, &u)) return 0;
    DWORD status = 0;
    HINTERNET ses = WinHttpOpen(L"MyBikeSwap", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return 0;
    WinHttpSetTimeouts(ses, 5000, 5000, 30000, 120000);
    if (HINTERNET con = WinHttpConnect(ses, host, u.nPort, 0)) {
        if (HINTERNET req = WinHttpOpenRequest(con, verb, wpath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)) {
            const std::string h = "Content-Type: application/json\r\nX-MXB-Licence: " + mybikeswap::Base64(g_licence) + "\r\n";
            const std::wstring wh(h.begin(), h.end());
            if (WinHttpSendRequest(req, wh.c_str(), (DWORD)-1, (void*)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0) &&
                WinHttpReceiveResponse(req, nullptr)) {
                DWORD size = sizeof(status);
                WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
                for (DWORD got = 0;;) {
                    const size_t at = out->size();
                    if (at >= cap) { status = 0; break; }
                    out->resize(at + 65536 < cap ? at + 65536 : cap);
                    if (!WinHttpReadData(req, &(*out)[at], (DWORD)(out->size() - at), &got)) { status = 0; out->resize(at); break; }
                    out->resize(at + got);
                    if (!got) break;
                }
            }
            WinHttpCloseHandle(req);
        }
        WinHttpCloseHandle(con);
    }
    WinHttpCloseHandle(ses);
    return status;
}

std::string ViewPath(int k, bool shadow) {
    const Swap* s = ViewSwap(k);
    return s ? (shadow ? s->shadow : s->model) : "";
}

// Reads the roster from this thread: a slot the game rewrites under us reads as garbage or faults, both harmless here.
// SEH only (no C++ objects beside __try): the GUIDs as 18 hex digits each, how many.
int RosterHex(char (*out)[19]) {
    int n = 0;
    __try {
        for (int k = 0; k < mxb::ROSTER_MAX; ++k) {
            const uintptr_t slot = g_base + mxb::RVA_ROSTER + (uintptr_t)k * mxb::ROSTER_STRIDE;
            if (*(const int*)slot < 1) continue;
            for (int b = 0; b < 9; ++b) {
                const uint8_t v = *(const uint8_t*)(slot + mxb::ROSTER_GUID + 8 - b);
                out[n][2 * b] = "0123456789ABCDEF"[v >> 4], out[n][2 * b + 1] = "0123456789ABCDEF"[v & 15];
            }
            out[n++][18] = 0;
        }
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
bool RosterGuids(std::vector<std::string>* out) {
    static char hex[mxb::ROSTER_MAX][19];
    const int n = RosterHex(hex);
    for (int i = 0; i < n; ++i) out->push_back(hex[i]);
    return n >= 0;
}

// Hands one offer's files to the mxbsecure plugin, into a free slot. Each file is fetched into memory and freed as
// soon as the plugin has its copy.
void TakeOffer(const mybikeswap::ViewOffer& o, int k) {
    uint64_t expires = UINT64_MAX;
    std::vector<std::string> opened;
    for (const mybikeswap::ViewFile& f : o.files) {
        std::string blob;
        blob.reserve((size_t)f.size);
        const DWORD st = Http(L"GET", "/v1/myswap/share/file?owner=" + o.owner + "&name=" + f.name, "", &blob, 512u << 20);
        const std::string path = ViewPath(k, f.shadow);
        const int64_t r = st == 200 ? g_viewOpen(path.c_str(), (const uint8_t*)blob.data(), blob.size(), (const uint8_t*)f.key.data(), f.key.size()) : 0;
        Log("view: %s %s: fetched %zu bytes (HTTP %lu), %s", o.owner.c_str(), f.name.c_str(), blob.size(), st, r > 0 ? "opens" : "does not open");
        std::string().swap(blob);
        if (r <= 0) {
            if (f.shadow) continue;   // the stock shadow then
            for (const std::string& p : opened) g_viewClose(p.c_str());
            return;
        }
        opened.push_back(path);
        expires = (uint64_t)r < expires ? (uint64_t)r : expires;
    }
    std::lock_guard<std::mutex> lk(g_viewMu);
    g_slot[k].owner = o.owner, g_slot[k].bike = o.bike, g_slot[k].expires = expires, g_slot[k].held = true;
}

void ViewLoop() {
    Sleep(10000);
    for (;; Sleep(30000)) {
        std::string server, track;
        {
            std::lock_guard<std::mutex> lk(g_viewMu);
            server = g_server, track = g_track;
        }
        std::vector<std::string> roster;
        if (server.empty() || !RosterGuids(&roster) || roster.size() < 2) continue;
        std::string answer;
        const DWORD st = Http(L"POST", "/v1/myswap/presence", mybikeswap::PresenceBody(server, track, roster), &answer, 1u << 20);
        if (st != 200) {
            static DWORD last = 1;
            if (st != last) Log("view: the control plane answered %lu", st), last = st;
            continue;
        }
        for (const mybikeswap::ViewOffer& o : mybikeswap::ParseOffers(answer)) {
            if (o.owner == g_me) continue;
            int held = -1, spare = -1;
            {
                std::lock_guard<std::mutex> lk(g_viewMu);
                for (int k = 0; k < kViewSlots; ++k) {
                    if (g_slot[k].held && g_slot[k].owner == o.owner) held = k;
                    if (!g_slot[k].held && !g_slot[k].applied && spare < 0 && ViewSwap(k)) spare = k;
                }
            }
            if (held >= 0) {   // a renewal: the same files, a later expiry
                uint64_t expires = UINT64_MAX;
                for (const mybikeswap::ViewFile& f : o.files) {
                    const int64_t r = g_viewRenew(ViewPath(held, f.shadow).c_str(), (const uint8_t*)f.key.data(), f.key.size());
                    if (r > 0 && (uint64_t)r < expires) expires = (uint64_t)r;
                }
                std::lock_guard<std::mutex> lk(g_viewMu);
                if (expires != UINT64_MAX && g_slot[held].owner == o.owner) g_slot[held].expires = expires;
            } else if (spare >= 0) {
                TakeOffer(o, spare);
            } else {
                Log("view: %s shares a swap, but all %d view slots are in use", o.owner.c_str(), kViewSlots);
            }
        }
    }
}

void Notice(const std::string& line, const char* sub) {
    g_notice = line, g_noticeSub = sub, g_noticeUntil = 0;   // 8 s from when it is first drawn: not in the pits
}

std::string RiderName(const std::string& guid) {
    int id;
    std::string g, name;
    for (int k = 0; k < mxb::ROSTER_MAX; ++k)
        if (RosterSlot(k, &id, &g, &name) && g == guid && !name.empty()) return name;
    return guid;
}

// ---- rebuilding a rider (FrostMod's RIDER REBUILD, src/frostmod.cpp) ----
using BusFn = int64_t(__fastcall*)(uint32_t, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*,
                                   void*, void*, void*, void*);
bool g_canRebuild;

bool Prologue(uintptr_t rva, const uint8_t* bytes, size_t n) { return !memcmp((const void*)(g_base + rva), bytes, n); }

// 0x5E570's own test for skipping the builder: no change in progress and the local rider riding.
bool BuildDeferred() {
    if (*(const int*)(g_base + mxb::RVA_CHANGE_BUSY) != 0) return false;
    const int own = *(const int*)(g_base + mxb::RVA_OWN_VEHICLE);
    if (own < 1 || own > mxb::VEHICLE_MAX) return false;
    return *(const int*)(g_base + mxb::RVA_VEHICLES + (uintptr_t)(own - 1) * mxb::VEHICLE_STRIDE + mxb::VEH_RIDING) != 0;
}

// Tear the rider's gfx down as session end does (the re-load alone memsets the block and leaves the old objects
// drawn), re-load it, put back the notice line the re-load adds, and link it to its race slot again.
bool RebuildVehicle(int i) {
    __try {
        const uintptr_t v = g_base + mxb::RVA_VEHICLES + (uintptr_t)i * mxb::VEHICLE_STRIDE, blk = v + mxb::VEH_GFX;
        int conn = 0;
        for (int r = 0; r < mxb::LOAD_REQUEST_MAX && !conn; ++r) {
            const int* q = (const int*)(g_base + mxb::RVA_LOAD_REQUESTS + (uintptr_t)r * mxb::LOAD_REQUEST_STRIDE);
            if (q[0] && q[0x30 / 4] == i + 1) conn = q[1];
        }
        const BusFn bus = *(BusFn*)(g_base + mxb::RVA_CMD_BUS_PTR);
        if (!conn || !bus) return false;
        ((int64_t(__fastcall*)(void*))(g_base + mxb::RVA_VEHICLE_GFX_FREE))((void*)blk);
        if (const int stand = *(const int*)(v + mxb::VEH_HANDLE); stand > 0) {
            bus(0x5C, (void*)(intptr_t)stand, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                nullptr, nullptr, nullptr, nullptr);
            *(volatile int*)(v + mxb::VEH_HANDLE) = 0;
        }
        *(volatile int*)(blk + mxb::GFX_BUILT) = 0;
        const int count = *(const int*)(g_base + mxb::RVA_NOTICE_COUNT), wrap = *(const int*)(g_base + mxb::RVA_NOTICE_WRAP),
                  seq = *(const int*)(g_base + mxb::RVA_NOTICE_SEQ), at = count < mxb::NOTICE_MAX ? count : wrap;
        static uint8_t saved[mxb::NOTICE_STRIDE];
        const bool keep = at >= 0 && at < mxb::NOTICE_MAX;
        if (keep) memcpy(saved, (const void*)(g_base + mxb::RVA_NOTICES + (uintptr_t)at * mxb::NOTICE_STRIDE), sizeof(saved));
        const int rc = ((int(__fastcall*)(int))(g_base + mxb::RVA_RIDER_RELOAD))(conn);
        if (keep) {
            memcpy((void*)(g_base + mxb::RVA_NOTICES + (uintptr_t)at * mxb::NOTICE_STRIDE), saved, sizeof(saved));
            *(volatile int*)(g_base + mxb::RVA_NOTICE_COUNT) = count, *(volatile int*)(g_base + mxb::RVA_NOTICE_WRAP) = wrap;
            *(volatile int*)(g_base + mxb::RVA_NOTICE_SEQ) = seq;
        }
        const int raceNum = *(const int*)(v + mxb::VEH_KEY);
        for (int e = 0, n = *(const int*)(g_base + mxb::RVA_RACE_ENTRY_COUNT); rc == 0 && e < n && e < 1000; ++e) {
            const uintptr_t key = g_base + mxb::RVA_RACE_ENTRY_KEY + (uintptr_t)e * mxb::RACE_ENTRY_STRIDE;
            if (*(const int*)key != raceNum) continue;
            int payload[2] = {raceNum, *(const int*)(key + 0xC)};
            ((int64_t(__fastcall*)(int*))(g_base + mxb::RVA_RIDER_LINK))(payload);
            break;
        }
        return rc == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Game thread, every frame (Draw): slots in and out, and the rebuilds they ask for.
void ViewTick() {
    const uint64_t now = UnixNow();
    {
        std::lock_guard<std::mutex> lk(g_viewMu);
        for (int k = 0; k < kViewSlots; ++k) {
            ViewSlot& v = g_slot[k];
            Swap* s = ViewSwap(k);
            if (!s) continue;
            if (v.held && !v.applied && v.expires > now) {
                s->guid = v.owner, s->bike = v.bike, s->late = true, s->opens = -1;
                v.applied = true;
                g_rebuild.push_back(v.owner);
                Notice(RiderName(v.owner) + "'s swap is on", "Seen while you're both on this server");
                Log("view: %s's swap is on (%s, key until %llu)", v.owner.c_str(), v.bike.c_str(), (unsigned long long)v.expires);
            } else if (v.held && v.expires <= now) {
                g_viewClose(s->model.c_str()), g_viewClose(s->shadow.c_str());
                if (v.applied) {
                    g_rebuild.push_back(v.owner);
                    Notice(RiderName(v.owner) + "'s swap is locked again", "The view key ran out: back to stock");
                    Log("view: %s's key ran out, back to stock", v.owner.c_str());
                }
                s->guid = "-", s->bike.clear(), s->opens = -1;
                v = ViewSlot{};
            }
        }
    }
    static ULONGLONG next = 0;
    if (g_rebuild.empty() || !g_canRebuild || GetTickCount64() < next || BuildDeferred()) return;
    const std::string guid = g_rebuild.front();
    g_rebuild.erase(g_rebuild.begin());
    for (int i = 0; i < mxb::VEHICLE_MAX; ++i) {
        if (i == *(const int*)(g_base + mxb::RVA_OWN_VEHICLE) - 1 || !*(const int*)(g_base + mxb::RVA_VEHICLES + (uintptr_t)i * mxb::VEHICLE_STRIDE) ||
            GuidOf(i, false) != guid)
            continue;
        const bool ok = RebuildVehicle(i);
        Log("view: rebuilt %s's bike (vehicle %d): %s", guid.c_str(), i, ok ? "done" : "the game turned it down");
        next = GetTickCount64() + 2000;
    }
}

// The on-track notice, in the font this plugin registers (DrawInit).
char g_fontName[64];
struct PluginString {   // the game's SPluginString_t
    char text[100];
    float pos[2];          // 0..1 from the top left
    int font;              // 1-based, into this plugin's own fonts
    float size;
    int justify;           // 0 left
    unsigned long abgr;
};
PluginString g_strings[4];

bool Licensed(const std::string& path) {
    if (!Exists(path)) {
        Log("no mybikeswap.lic beside the plugin: off");
        return false;
    }
    const std::string file = ReadText(path);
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
    char guid[19];
    sprintf_s(guid, "FF%016llX", (unsigned long long)id);
    g_me = guid;
    g_licence = file;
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
    const std::string names = ReadText(g_riders + "\\names.txt");
    for (size_t at = 0, nl; at < names.size(); at = nl + 1) {
        nl = names.find('\n', at);
        if (nl == std::string::npos) nl = names.size();
        const std::string line = names.substr(at, nl - at);
        if (line.size() > 19) g_names[line.substr(19, line.find('\r') - 19)] = line.substr(0, 18);
    }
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
        int riders = 0;
        for (Swap& s : g_swaps) {
            if (s.view >= 0) continue;
            riders += !s.guid.empty();
            if (!Opens(s)) Log("%s: the locked swap does not open for this account, it stays stock", (s.guid.empty() ? s.bike : s.guid).c_str());
        }
        Log("on: your own bike draws its swap, %d riders from riders.txt draw theirs, everyone else is stock", riders);
        if (ViewSwap(0)) {
            char api[256] = {0};
            GetPrivateProfileStringA("view", "server", "", api, sizeof(api), (dir + "mybikeswap.ini").c_str());
            if (*api) g_api = api;
            static const uint8_t reload[] = {0x40, 0x56, 0xb8, 0x10, 0xae, 0x00, 0x00, 0xe8};
            static const uint8_t gfxFree[] = {0x40, 0x56, 0x48, 0x83, 0xec, 0x20, 0x8b, 0x91, 0x54, 0x4c, 0x00, 0x00};
            static const uint8_t link[] = {0x40, 0x56, 0x48, 0x83, 0xec, 0x30, 0x44, 0x8b, 0x0d};
            g_canRebuild = Prologue(mxb::RVA_RIDER_RELOAD, reload, sizeof(reload)) && Prologue(mxb::RVA_VEHICLE_GFX_FREE, gfxFree, sizeof(gfxFree)) &&
                           Prologue(mxb::RVA_RIDER_LINK, link, sizeof(link));
            if (!FindViewExports()) Log("view keys: no mxbsecure plugin with view keys is loaded, other riders' shared swaps stay stock");
            else {
                std::thread(ViewLoop).detach();
                Log("view keys: on (%s)%s", g_api.c_str(), g_canRebuild ? "" : ", but this game build can't rebuild a rider: a swap shows only on riders who join after its key");
            }
        }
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
__declspec(dllexport) void EventInit(void* data, int size) {
    if (g_copy) AddPaints();   // a mod reload (FrostMod) rebuilds the list without them
    if (data && size >= (int)sizeof(sdk_mxb::SPluginsBikeEvent_t)) {
        const auto* e = (const sdk_mxb::SPluginsBikeEvent_t*)data;
        std::lock_guard<std::mutex> lk(g_viewMu);
        g_server.assign(e->m_szServerName, strnlen(e->m_szServerName, sizeof(e->m_szServerName)));
        g_track.assign(e->m_szTrackID, strnlen(e->m_szTrackID, sizeof(e->m_szTrackID)));
        Log("event: server '%s', track '%s'", g_server.c_str(), g_track.c_str());
    }
    for (const Swap& s : g_swaps)
        if (s.view < 0) Log("%s: '%s' is %s", (s.guid.empty() ? s.bike : s.guid).c_str(), s.folder.c_str(),
            BikeIndexOf(s.entry.c_str()) >= 0 ? "in the bike list" : "not in the bike list: it stays stock");
}
__declspec(dllexport) void EventDeinit() {
    std::lock_guard<std::mutex> lk(g_viewMu);
    g_server.clear(), g_track.clear();   // off the server: no more reports, so no more renewals
}

// The notice needs a font of this plugin's own: the game drops strings in any other.
__declspec(dllexport) int DrawInit(int* numSprites, char** spriteName, int* numFonts, char** fontName) {
    if (numSprites) *numSprites = 0;
    if (spriteName) *spriteName = nullptr;
    if (numFonts) *numFonts = 0;
    if (fontName) *fontName = nullptr;
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&DrawInit, &self);
    HRSRC res = FindResourceA(self, MAKEINTRESOURCEA(200), MAKEINTRESOURCEA(10));
    HGLOBAL data = res ? LoadResource(self, res) : nullptr;
    const void* p = data ? LockResource(data) : nullptr;
    char dir[MAX_PATH] = {0};
    if (!p || !numFonts || !fontName || !GetModuleFileNameA(self, dir, MAX_PATH)) return -1;
    *strrchr(dir, '\\') = 0;
    strcpy_s(g_fontName, "mybikeswap.fnt");
    if (!WriteText(std::string(dir) + "\\" + g_fontName, std::string((const char*)p, SizeofResource(self, res)))) return -1;
    *numFonts = 1, *fontName = g_fontName;
    return 0;
}
__declspec(dllexport) void Draw(int, int* numQuads, void** quads, int* numStrings, void** strings) {
    if (numQuads) *numQuads = 0;
    if (quads) *quads = nullptr;
    int n = 0;
    if (g_viewOpen) ViewTick();
    if (!g_notice.empty() && !g_noticeUntil) g_noticeUntil = GetTickCount64() + 8000;
    if (!g_notice.empty() && GetTickCount64() < g_noticeUntil) {
        const std::pair<const std::string*, float> lines[] = {{&g_notice, 0.032f}, {&g_noticeSub, 0.058f}};
        for (const auto& l : lines) {
            for (const float shadow : {0.0015f, 0.0f}) {
                PluginString& t = g_strings[n++];
                strncpy_s(t.text, l.first->c_str(), _TRUNCATE);
                t.pos[0] = 0.021f + shadow, t.pos[1] = l.second + shadow * 1.6f;
                t.font = 1, t.size = l.first == &g_notice ? 0.024f : 0.019f, t.justify = 0;
                t.abgr = shadow ? 0xC0000000ul : l.first == &g_notice ? 0xFFFFFFFFul : 0xFFD4D8D8ul;
            }
        }
    }
    if (numStrings) *numStrings = n;
    if (strings) *strings = n ? g_strings : nullptr;
}
__declspec(dllexport) void RunInit(void*, int) {}
__declspec(dllexport) void RunDeinit() {}
__declspec(dllexport) void RunStart() {}
__declspec(dllexport) void RunStop() {}
__declspec(dllexport) void RunLap(void*, int) {}
__declspec(dllexport) void RunSplit(void*, int) {}
__declspec(dllexport) void RunTelemetry(void*, int, float, float) {}
// Called through a session in the pits too, where Draw is not: the game builds riders only while you aren't riding, so
// that is where a swap goes on or comes off.
__declspec(dllexport) void RaceTrackPosition(int, void*, int) {
    if (g_viewOpen) ViewTick();
}
}
