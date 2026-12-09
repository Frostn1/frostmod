// ============================================================================
//  frostserver - server-side companion for FrostMod.
//
//  Loaded as a PiBoSo plugin (frostserver.dlo) INTO the MX Bikes *dedicated
//  server*. It does two things:
//
//    1. Learns the track the server is currently running - via the sanctioned
//       RaceEvent() plugin callback (no memory RE; the game hands us the name).
//    2. Runs a tiny read-only HTTP API so a client (FrostMod) can ask
//       "what map are you running, and where do I download it?" and get back a
//       mxb-mods.com page link the admin configured. FrostMod then hands that
//       link to the MXB App, which downloads + live-reloads the track - so a
//       player can grab a server's map without leaving the game.
//
//  The map -> link table lives in frostserver.yaml (written with docs on first
//  run, next to the plugin). The HTTP contract is documented in
//  docs/FROSTSERVER.md and is what the client + MXB App consume.
//
//  This same source also builds a standalone frostserver.exe (FROSTSERVER_EXE)
//  that serves the API without a game attached - handy for testing the client /
//  MXB App flow on a dev box. Set the "current" track for testing with
//  --track "Track Name".
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <string>
#include <vector>
#include <utility>
#include <unordered_map>
#include <deque>
#include <chrono>
#include <mutex>
#include <thread>
#include <atomic>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cctype>
#include <unordered_map>
#include <cstdlib>
#include <ctime>

#ifndef FROSTSERVER_EXE
#include <intrin.h>     // _ReturnAddress: which call site reached our writer_init detour
#include "MinHook.h"
#include "hookutil.h"
#include "offsets.h"
#endif

#include "fairsend.h"   // the promotion rule, and the game's candidate-list layout
#include "inputguards.h" // world-data fragments that fit their buffer; a packet rate per address
#include "ridercheck.h" // is a rider's position sample one a bike could have ridden to
#include "serverrejoin.h"  // a rider who leaves is taken off everybody's screen
#include "sessionguards.h" // the host-side crash at +0x7A860 (riderinfo), shared with FrostMod
#include "setupguard.h"    // beta21f: "Cheat - Bike Setup" on every joiner
#include "serverconfig.h"   // when an admin's frostserver.yaml may be rewritten
#include "servermsg.h"  // the announcement model + feed JSON, shared with FrostMod
#include "httpmux.h"    // the HTTP front: non-blocking, per-connection deadlines
#include "announceauth.h" // the announce token: minimum length, constant-time, backoff
#include "physprofile.h"  // the physics profile handshake, shared with FrostMod
#include "wetgrip.h"      // the wet track a profile with wetgrip declares to every rider
#include "version.h"

#pragma comment(lib, "ws2_32.lib")   // harmless duplicate of the CMake link
#pragma comment(lib, "bcrypt.lib")

namespace {

// ---------------------------------------------------------------------------
// paths + logging (frostserver.log / frostserver.yaml next to the module)
// ---------------------------------------------------------------------------
std::mutex g_logMutex;
char       g_logPath[MAX_PATH]    = {0};
char       g_configPath[MAX_PATH] = {0};
char       g_protPath[MAX_PATH]   = {0};   // frostserver-protection.json: lifetime totals
HMODULE    g_selfModule           = nullptr;   // set in DllMain (DLL build)
int        g_gamePort             = 0;   // as dinput8.dll: the server's -dedicated port

// Fill 'out' with the folder (trailing '\') that this binary lives in.
void ModuleDir(char* out, size_t n) {
    char p[MAX_PATH] = {0};
    // g_selfModule for the plugin DLL; NULL => the .exe itself (standalone build)
    if (GetModuleFileNameA(g_selfModule, p, sizeof(p))) {
        if (char* slash = strrchr(p, '\\')) *(slash + 1) = 0;
        strncpy_s(out, n, p, _TRUNCATE);
    } else {
        out[0] = 0;
    }
}

void InitPaths() {
    char dir[MAX_PATH];
    ModuleDir(dir, sizeof(dir));
    if (dir[0]) {
#ifdef FROSTSERVER_SHIM
        // As dinput8.dll the log keeps the setup fix's name, rewritten each start (mxb-agent and
        // MSM read its "[setup]" line). Several servers can run from one folder, one dinput8.dll,
        // so the log and the counters are per game port; frostserver.yaml is shared.
        _snprintf_s(g_logPath,    sizeof(g_logPath),    _TRUNCATE, "%ssetupfix-%d.log", dir, g_gamePort);
        DeleteFileA(g_logPath);
        _snprintf_s(g_protPath,   sizeof(g_protPath),   _TRUNCATE, "%sfrostserver-protection-%d.json", dir, g_gamePort);
#else
        _snprintf_s(g_logPath,    sizeof(g_logPath),    _TRUNCATE, "%sfrostserver.log",  dir);
        _snprintf_s(g_protPath,   sizeof(g_protPath),   _TRUNCATE, "%sfrostserver-protection.json", dir);
#endif
        _snprintf_s(g_configPath, sizeof(g_configPath), _TRUNCATE, "%sfrostserver.yaml", dir);
    } else {
        char t[MAX_PATH];
        if (GetTempPathA(sizeof(t), t)) {
            _snprintf_s(g_logPath,    sizeof(g_logPath),    _TRUNCATE, "%sfrostserver.log",  t);
            _snprintf_s(g_configPath, sizeof(g_configPath), _TRUNCATE, "%sfrostserver.yaml", t);
        }
    }
}

void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);

    std::lock_guard<std::mutex> lk(g_logMutex);
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
#ifdef FROSTSERVER_EXE
    printf("%s\n", buf);
#endif
    if (g_logPath[0]) {
        if (FILE* f; fopen_s(&f, g_logPath, "a") == 0 && f) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, buf);
            fclose(f);
        }
    }
}

// ---------------------------------------------------------------------------
// small string helpers (kept local so frostserver is self-contained)
// ---------------------------------------------------------------------------
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
// strip one pair of surrounding quotes, if present
std::string unquote(std::string v) {
    if (v.size() >= 2 && (v.front() == '\'' || v.front() == '"') && v.back() == v.front())
        v = v.substr(1, v.size() - 2);
    return v;
}
// drop a trailing " # ..." comment (URLs contain no spaces, so this is safe)
std::string stripComment(const std::string& v) {
    for (size_t i = 1; i < v.size(); ++i)
        if (v[i] == '#' && (v[i-1] == ' ' || v[i-1] == '\t')) return trim(v.substr(0, i));
    return v;
}
bool ieq(const std::string& a, const std::string& b) {
    return a.size() == b.size() && _strnicmp(a.c_str(), b.c_str(), a.size()) == 0;
}
// JSON-escape a string value (quotes, backslashes, control chars).
std::string jsonEscape(const std::string& s) {
    std::string o; o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (c < 0x20) { char b[8]; _snprintf_s(b, sizeof(b), _TRUNCATE, "\\u%04x", c); o += b; }
                else o += (char)c;
        }
    }
    return o;
}

// ---------------------------------------------------------------------------
// config: port, server name, and the map-name -> mxb-mods link table
// ---------------------------------------------------------------------------
// One announcement an admin configured. `every` is the repeat interval in seconds; 0 means
// the line goes out once, when the server starts.
struct Announce {
    std::string      text;
    uint32_t         rgb     = 0xFFFFFFu;
    servermsg::Style style   = servermsg::Style::None;
    float            seconds = servermsg::kDefaultSeconds;
    int              every   = 0;
};

struct Config {
    // The API: `http: false` leaves it off. It listens on `api_bind` ("host" or "host:port"),
    // loopback unless the admin opens it. Its port is the one in api_bind, used exactly; else
    // `port`; else the server's own game port as dinput8.dll (one per server, even from one
    // folder) or 54210 as the plugin. Without a pinned port a taken one moves to the next free.
    bool        http = true;
    int         port = 0;
    std::string apiHost = "127.0.0.1";
    int         apiPort = 0;
    std::string name;                                       // friendly server name (optional)
    std::vector<std::pair<std::string, std::string>> maps;  // {track name, link} in file order
    // Keep a starved rider in the packet so he does not go invisible on other people's
    // screens. See fairsend.h. On by default, because the bug it fixes is silent and the
    // cost of the fix is one tick of delay for a rider who has ticks to spare.
    bool        fairSend      = true;
    int         fairSendTicks = fairsend::kPromoteAtTicks;
    // Remove a leaving rider's entity the way the game's own removal job does, so nobody keeps
    // a frozen copy of them and a rejoin does not make two. See serverrejoin.h.
    bool        rejoinFix     = true;
    // The crash guards FrostMod has that also apply to a server (the host's connection
    // handler, +0x7A860). See sessionguards.h, riderinfo.
    bool        crashGuards   = true;
    // beta21f bans every joiner for "Cheat - Bike Setup". See setupguard.h.
    bool        setupGuard    = true;
    // What a rider's impossible position sample costs them. See ridercheck.h.
    ridercheck::Mode riderCheck = ridercheck::Mode::LogOnly;
    // The physics profile this server declares in /frostserver/info, for FrostMod to apply the
    // same physics patch set on every rider here. Empty: stock physics, nothing declared.
    std::string physics;
    // Refuse a joining rider whose FrostMod has not proven that profile (physprofile.h).
    bool        requirePhysics = false;
    // How wet the track is and how much water the ruts hold, 0..1 each, for a profile that lists
    // wetgrip. Every rider's FrostMod rides exactly this and proves it did.
    wetgrip::Weather weather;
    // Styled announcements. These do not travel as chat - FrostMod fetches them and draws
    // them itself, so a rider without it is unaffected and still sees ordinary server chat.
    std::vector<Announce> announce;              // timed lines from this file
    std::string           announceToken;         // bearer token for POST; empty = endpoint off
    bool                  announceSession = false;  // a line when the track changes
};
std::mutex g_cfgMutex;
Config     g_cfg;

const char* kDefaultConfig =
    "# frostserver v1\n"
    "# FrostServer - expose this dedicated server's current map + its mxb-mods.com\n"
    "# download link so FrostMod clients can one-click download it (then live-reload,\n"
    "# no game restart). Read-only HTTP API; see docs/FROSTSERVER.md.\n"
    "\n"
    "http: true           # false: no HTTP API at all\n"
    "api_bind: '127.0.0.1' # who can reach the API: this PC only. '0.0.0.0' opens it to\n"
    "                     # players (FrostMod's announcements and map links need that);\n"
    "                     # '0.0.0.0:54210' also pins the port\n"
    "# port: 54210        # the API's TCP port. Unset: the server's own game port (54210 as\n"
    "                     # the plugin); a taken port moves to the next free one\n"
    "name: ''             # optional friendly server name reported in /frostserver/info\n"
    "\n"
    "# On a full gate this server cannot fit every rider into one update packet, so it\n"
    "# sends the riders nearest each player first and drops the rest. The riders furthest\n"
    "# away get dropped over and over, and after about a third of a second their game\n"
    "# stops drawing them. They stay solid and can still land on somebody who cannot see\n"
    "# them. fair_send gives a rider who is close to vanishing a slot in the next packet,\n"
    "# ahead of somebody nearer who has updates to spare. No extra packets are sent.\n"
    "fair_send: true      # set false to leave the server exactly as PiBoSo ships it\n"
    "fair_send_ticks: 9   # act this many 30ms ticks into a rider's silence (their game\n"
    "                     # gives up at 10, so 9 leaves one tick of margin)\n"
    "\n"
    "# When a rider leaves, the game tells everyone to drop them from the rider list but\n"
    "# not from the track, so a frozen copy stays where they left and a rejoin makes two.\n"
    "# rejoin_fix removes the leaving rider's bike the way the game's own removal does.\n"
    "rejoin_fix: true     # set false to leave departures exactly as PiBoSo ships them\n"
    "crash_guards: true   # FrostMod's server-side crash fixes (a join the game cannot\n"
    "                     # find crashed the host at +0x7A860)\n"
    "setup_guard: true    # beta21f bans every joiner for \"Cheat - Bike Setup\"; this lets\n"
    "                     # a valid setup through and still bans a real setup cheat\n"
    "\n"
    "# Every position a rider's game reports is checked: a position that is not a number,\n"
    "# a step no bike could ride (over 65 m/s, or 25 m/s up or down) and a clock running\n"
    "# ahead of this server's are faults, logged as [ridercheck] lines in the log. A reset\n"
    "# to the track or a grid placement is one fault. kick removes a rider after 10 faults\n"
    "# in 10 seconds; read the log from a few real races before turning it on.\n"
    "rider_check: log-only   # off | log-only | kick\n"
    "\n"
    "physics: ''          # physics profile every rider's FrostMod applies here, e.g.\n"
    "                     # 'aequa-0'; empty = stock physics, nothing asked of anyone\n"
    "require_physics: false  # true: a rider whose FrostMod has not proven that profile is\n"
    "                     # refused when they join. false: they ride on stock\n"
    "                     # physics and GET /frostserver/physics lists them as not applied\n"
    "wet: 0               # with physics 'aequa-wet-0': how wet the track is, 0 dry .. 1 soaked\n"
    "puddles: 0           # and how much water stands in the ruts, 0 none .. 1 full\n"
    "\n"
    "# For each track this server runs, the mxb-mods.com page to download it.\n"
    "# The KEY must be the track name EXACTLY as FrostServer logs it - watch\n"
    "# frostserver.log for a line like:  [race] current track: '<name>'\n"
    "# and copy that name here. Quote names that contain spaces or ':'.\n"
    "maps:\n"
    "  # 'Red Bud 2024': https://mxb-mods.com/red-bud-2024/\n"
    "  # 'Some MX Track': https://mxb-mods.com/some-mx-track/\n"
    "\n"
    "# Styled announcements. The game paints every server chat line the same colour and\n"
    "# nothing changes that, so these are not sent as chat: FrostServer publishes them and\n"
    "# FrostMod draws them in its own overlay, in the colour you pick. Riders who do not run\n"
    "# FrostMod see nothing extra and lose nothing - use ordinary server chat for anything\n"
    "# everybody must read.\n"
    "#\n"
    "#   text     what to say. :flag: :warn: :star: :clock: :trophy: :check: :cross:\n"
    "#            :bolt: :skull: :heart: draw a small icon in the message's colour.\n"
    "#   color    RRGGBB hex. Default white.\n"
    "#   style    none | pulse | fade | rainbow. Default none.\n"
    "#   seconds  how long it stays on screen, 1-30. Default 8.\n"
    "#   every    repeat every N seconds. Omit to say it once, when the server starts.\n"
    "announce:\n"
    "  # - text: ':flag: Welcome - clean racing, no cutting'\n"
    "  #   color: FF3B00\n"
    "  #   style: pulse\n"
    "  #   seconds: 8\n"
    "  #   every: 300\n"
    "\n"
    "announce_session: false   # also say a line whenever the track changes\n"
    "announce_token: ''        # a password of 24+ characters allows live announcements:\n"
    "                          #   POST /frostserver/announce  with header\n"
    "                          #   Authorization: Bearer <this>  and a JSON body\n"
    "                          #   {\"text\":\"...\",\"color\":\"FF3B00\",\"style\":\"pulse\"}\n"
    "                          # Left empty the endpoint is off and returns 404.\n";

// Write defaults if missing, or if its first line names an older config version (backing up the
// old file). A file the admin saved with a BOM or a header of their own is read as it is.
void ensureConfig() {
    if (!g_configPath[0]) return;
    if (FILE* f; fopen_s(&f, g_configPath, "r") == 0 && f) {
        char first[128] = {0};
        const bool got = fgets(first, sizeof(first), f) != nullptr;
        fclose(f);
        if (!got || !serverconfig::NeedsRewrite(first)) return;
        std::string bak = std::string(g_configPath) + ".bak";
        DeleteFileA(bak.c_str());
        MoveFileA(g_configPath, bak.c_str());
        Log("[config] out of date -> backed up old to %s, rewriting defaults", bak.c_str());
    }
    if (FILE* f; fopen_s(&f, g_configPath, "w") == 0 && f) {
        fputs(kDefaultConfig, f);
        fclose(f);
        Log("[config] wrote default config: %s", g_configPath);
    }
}

// Parse one "maps:" entry line into {name, link}. Handles a quoted key (so the
// name may contain ':') and an unquoted key (split on the first ':').
bool parseMapEntry(const std::string& s, std::string& name, std::string& link) {
    if (s.empty()) return false;
    if (s.front() == '\'' || s.front() == '"') {
        char q = s.front();
        size_t end = s.find(q, 1);
        if (end == std::string::npos) return false;
        name = s.substr(1, end - 1);
        size_t colon = s.find(':', end + 1);
        if (colon == std::string::npos) return false;
        link = trim(s.substr(colon + 1));
    } else {
        size_t colon = s.find(':');
        if (colon == std::string::npos) return false;
        name = trim(s.substr(0, colon));
        link = trim(s.substr(colon + 1));
    }
    name = unquote(name);
    link = unquote(stripComment(link));
    return !name.empty() && !link.empty();
}

void LoadConfig() {
    Config c;
    FILE* f = nullptr;
    if (fopen_s(&f, g_configPath, "r") != 0 || !f) {
        Log("[config] could not open %s; using defaults (no maps).", g_configPath);
        std::lock_guard<std::mutex> lk(g_cfgMutex);
        g_cfg = std::move(c);
        return;
    }
    bool inMaps = false, inAnnounce = false;
    char line[2048];
    for (bool firstLine = true; fgets(line, sizeof(line), f); firstLine = false) {
        const std::string raw = firstLine ? serverconfig::StripBom(line) : std::string(line);
        bool indented = (raw[0] == ' ' || raw[0] == '\t');
        std::string s = trim(raw);
        if (s.empty() || s[0] == '#') continue;

        if (indented && inMaps) {
            std::string name, link;
            if (parseMapEntry(s, name, link)) c.maps.emplace_back(name, link);
            else Log("[config] skipped unparseable maps entry: %s", s.c_str());
            continue;
        }

        // announce entries: "- text: ..." opens one, the indented keys under it fill it in.
        if (indented && inAnnounce) {
            std::string e = s;
            if (e[0] == '-') { e = trim(e.substr(1)); c.announce.emplace_back(); }
            if (c.announce.empty()) {
                Log("[config] announce key before any '- text:' entry, ignored: %s", s.c_str());
                continue;
            }
            size_t colon = e.find(':');
            if (colon == std::string::npos) { Log("[config] ignoring announce line: %s", s.c_str()); continue; }
            // Split on the FIRST colon only, so ':flag: hi' survives as a value unquoted.
            std::string k = lower(trim(e.substr(0, colon)));
            std::string v = trim(e.substr(colon + 1));
            Announce& a = c.announce.back();
            if      (k == "text")    a.text = unquote(stripComment(v));
            else if (k == "style")   a.style = servermsg::StyleFromName(lower(unquote(stripComment(v))));
            else if (k == "seconds") a.seconds = servermsg::ClampSeconds((float)atof(stripComment(v).c_str()));
            else if (k == "every")   { int n = atoi(stripComment(v).c_str()); a.every = n > 0 ? n : 0; }
            else if (k == "color" || k == "colour") {
                uint32_t rgb = 0;
                if (servermsg::ParseHexRgb(unquote(stripComment(v)), rgb)) a.rgb = rgb;
                else Log("[config] announce color must be RRGGBB hex, keeping white: %s", v.c_str());
            }
            else Log("[config] ignoring unknown announce key: %s", k.c_str());
            continue;
        }

        // top-level key: value
        size_t colon = s.find(':');
        if (colon == std::string::npos) { Log("[config] ignoring line: %s", s.c_str()); continue; }
        std::string key = lower(trim(s.substr(0, colon)));
        std::string val = trim(s.substr(colon + 1));
        inMaps = false; inAnnounce = false;
        if      (key == "maps") inMaps = true;
        else if (key == "announce") inAnnounce = true;
        else if (key == "announce_token") c.announceToken = unquote(stripComment(val));
        else if (key == "announce_session") { std::string v = lower(stripComment(val)); c.announceSession = (v == "true" || v == "1" || v == "yes"); }
        else if (key == "port") { int p = atoi(stripComment(val).c_str()); if (p > 0 && p < 65536) c.port = p; }
        else if (key == "name") c.name = unquote(stripComment(val));
        else if (key == "http") { std::string v = lower(stripComment(val)); c.http = !(v == "false" || v == "0" || v == "no"); }
        else if (key == "api_bind") {
            const std::string v = unquote(stripComment(val));
            const size_t colon = v.find(':');
            const int p = colon == std::string::npos ? 0 : atoi(v.c_str() + colon + 1);
            in_addr a{};
            if (inet_pton(AF_INET, v.substr(0, colon).c_str(), &a) == 1 && (colon == std::string::npos || (p > 0 && p < 65536))) {
                c.apiHost = v.substr(0, colon);
                c.apiPort = p;
            } else Log("[config] api_bind must be an IPv4 address with an optional :port, keeping %s: %s",
                       c.apiHost.c_str(), v.c_str());
        }
        else if (key == "physics") c.physics = unquote(stripComment(val));
        else if (key == "wet") c.weather.wet = std::clamp(atof(stripComment(val).c_str()), 0.0, 1.0);
        else if (key == "puddles") c.weather.puddles = std::clamp(atof(stripComment(val).c_str()), 0.0, 1.0);
        else if (key == "require_physics") { std::string v = lower(stripComment(val)); c.requirePhysics = (v == "true" || v == "1" || v == "yes"); }
        else if (key == "rejoin_fix") { std::string v = lower(stripComment(val)); c.rejoinFix = !(v == "false" || v == "0" || v == "no"); }
        else if (key == "setup_guard") { std::string v = lower(stripComment(val)); c.setupGuard = !(v == "false" || v == "0" || v == "no"); }
        else if (key == "crash_guards") { std::string v = lower(stripComment(val)); c.crashGuards = !(v == "false" || v == "0" || v == "no"); }
        else if (key == "rider_check") {
            if (!ridercheck::ParseMode(lower(unquote(stripComment(val))), &c.riderCheck))
                Log("[config] rider_check must be off, log-only or kick, keeping %s",
                    ridercheck::ModeName(c.riderCheck));
        }
        else if (key == "fair_send") { std::string v = lower(stripComment(val)); c.fairSend = !(v == "false" || v == "0" || v == "no"); }
        else if (key == "fair_send_ticks") {
            // Clamped, not trusted. Above the cliff the promotion would arrive too late to
            // help, and at zero every rider is "starving" and the order stops meaning anything.
            int t = atoi(stripComment(val).c_str());
            if (t >= 1 && t < fairsend::kCliffTicks) c.fairSendTicks = t;
            else Log("[config] fair_send_ticks must be 1..%d, keeping %d",
                     fairsend::kCliffTicks - 1, c.fairSendTicks);
        }
        else Log("[config] ignoring unknown key: %s", key.c_str());
    }
    fclose(f);

    if (!c.announceToken.empty() && !announceauth::TokenUsable(c.announceToken)) {
        Log("[config] announce_token is %zu characters; it needs at least %zu. Live "
            "announcements stay OFF until it is longer.", c.announceToken.size(),
            announceauth::kMinToken);
        c.announceToken.clear();
    }

    // An entry with no text would publish an empty line; drop it here rather than on every tick.
    for (size_t i = c.announce.size(); i-- > 0; )
        if (c.announce[i].text.empty()) {
            Log("[config] dropped an announce entry with no text");
            c.announce.erase(c.announce.begin() + (long)i);
        }

    if (!c.physics.empty() && !physprofile::Find(c.physics)) {
        Log("[config] physics '%s' is not a profile this FrostServer knows; declaring none, riders "
            "run stock physics", c.physics.c_str());
        c.physics.clear();
    }
    if (!c.physics.empty() && (!c.http || c.apiHost.compare(0, 4, "127.") == 0))
        Log("[config] physics '%s' is declared but riders cannot reach the API (http: %s, api_bind: %s), "
            "so no FrostMod can learn or prove it%s. Set api_bind: '0.0.0.0'.", c.physics.c_str(),
            c.http ? "true" : "false", c.apiHost.c_str(),
            c.requirePhysics ? " and require_physics refuses every rider" : "");

    Log("[config] loaded: http=%d api_bind=%s port=%d name='%s' maps=%zu announce=%zu session=%d push=%s",
        (int)c.http, c.apiHost.c_str(), c.apiPort ? c.apiPort : c.port, c.name.c_str(), c.maps.size(), c.announce.size(), (int)c.announceSession,
        c.announceToken.empty() ? "off" : "on");
    Log("[config] fixes: setup_guard=%d rejoin_fix=%d crash_guards=%d fair_send=%d (ticks %d) "
        "rider_check=%s physics='%s' require_physics=%d",
        (int)c.setupGuard, (int)c.rejoinFix, (int)c.crashGuards, (int)c.fairSend, c.fairSendTicks,
        ridercheck::ModeName(c.riderCheck), c.physics.c_str(), (int)c.requirePhysics);
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    g_cfg = std::move(c);
}

// A line when the track changes, if the admin asked for one. Declared here and defined
// below the ring, since that is where publishing lives.
void AnnounceSession(const std::string& track);

// Look up the mxb-mods link for a track name (case-insensitive). "" if none.
std::string LinkForTrack(const std::string& track) {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    for (const auto& m : g_cfg.maps)
        if (ieq(m.first, track)) return m.second;
    return "";
}

// ---------------------------------------------------------------------------
// current-track state (fed by RaceEvent / RaceDeinit, or --track in exe mode)
// ---------------------------------------------------------------------------
std::mutex  g_trackMutex;
bool        g_trackActive = false;
std::string g_trackName;

void SetCurrentTrack(const std::string& name) {
    std::lock_guard<std::mutex> lk(g_trackMutex);
    g_trackActive = !name.empty();
    g_trackName   = name;
}
void ClearCurrentTrack() {
    std::lock_guard<std::mutex> lk(g_trackMutex);
    g_trackActive = false;
    g_trackName.clear();
}
bool GetCurrentTrack(std::string& out) {
    std::lock_guard<std::mutex> lk(g_trackMutex);
    out = g_trackName;
    return g_trackActive;
}

// ---------------------------------------------------------------------------
// the announcement ring
//
// Everything this server has published, oldest first, each with a sequence number. A client
// asks for what is newer than the last one it saw. The ring is bounded and a client that has
// been away longer than it simply misses the difference, which is the right behaviour: an
// announcement is news, not a mailbox.
// ---------------------------------------------------------------------------
constexpr size_t kRingMax = 64;

std::mutex                     g_msgMutex;
std::deque<servermsg::Message> g_ring;
uint32_t                       g_msgSeq = 0;

// Returns the sequence given, or 0 when there was nothing to say.
uint32_t PublishMessage(const std::string& text, uint32_t rgb, servermsg::Style st, float secs) {
    servermsg::Message m;
    m.text = servermsg::Truncate(text);
    if (m.text.empty()) return 0;
    m.rgb     = rgb & 0xFFFFFFu;
    m.style   = st;
    m.seconds = servermsg::ClampSeconds(secs);

    std::lock_guard<std::mutex> lk(g_msgMutex);
    m.seq = ++g_msgSeq;
    g_ring.push_back(m);
    while (g_ring.size() > kRingMax) g_ring.pop_front();
    return m.seq;
}

void AnnounceSession(const std::string& track) {
    bool on = false;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); on = g_cfg.announceSession; }
    if (!on || track.empty()) return;
    PublishMessage(":flag: Now on " + track, 0x7FD4FFu, servermsg::Style::None, 8.0f);
}

// Seconds since this process started. The scheduler works in these rather than wall time so
// that a clock correction cannot make an announcement fire a thousand times or never again.
double NowSeconds() {
    using namespace std::chrono;
    static const steady_clock::time_point start = steady_clock::now();
    return duration<double>(steady_clock::now() - start).count();
}

// When each configured entry is next due. Touched only by the server thread.
std::vector<double> g_nextDue;

void ScheduleTick() {
    std::vector<Announce> list;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); list = g_cfg.announce; }
    // A reloaded config can change the list; start its schedule over rather than line up
    // due times against entries that may no longer be the same ones.
    if (g_nextDue.size() != list.size()) g_nextDue.assign(list.size(), 0.0);

    const double now = NowSeconds();
    for (size_t i = 0; i < list.size(); ++i) {
        if (now < g_nextDue[i]) continue;
        PublishMessage(list[i].text, list[i].rgb, list[i].style, list[i].seconds);
        // A one-shot is pushed far enough out that it cannot come round again.
        g_nextDue[i] = list[i].every > 0 ? now + (double)list[i].every : 1e18;
    }
}

// ---------------------------------------------------------------------------
// tiny HTTP/1.1 server (GET, plus one authenticated POST; one connection at a time)
// ---------------------------------------------------------------------------
std::atomic<bool> g_httpRunning{false};
// Shared between the server thread and Stop* only at shutdown; on Win64 an
// aligned pointer-sized read/write is atomic, which is all this needs.
SOCKET            g_listenSock = INVALID_SOCKET;

// ---------------------------------------------------------------------------
// protection report: what this server's fixes did, for MSM and MXB App
// (GET /frostserver/protection). Counts since start, and lifetime totals kept in
// frostserver-protection.json beside the log.
// ---------------------------------------------------------------------------
struct ProtCounters {
    std::atomic<unsigned long long> fairPromoted{0};   // riders kept drawn by fair_send
    std::atomic<unsigned long long> fairPasses{0};     // packets fair_send looked at
    std::atomic<unsigned long long> rejoinCleaned{0};  // leaving riders removed from every screen
    std::atomic<unsigned long long> riderInfo{0};      // host crashes at +0x7A860 stopped
};
ProtCounters g_prot;                     // since this server started
unsigned long long g_protBase[3] = {0, 0, 0};   // lifetime before this start: fair, rejoin, riderinfo
long long g_protStart = 0, g_protFirst = 0;
std::atomic<bool> g_fairArmed{false}, g_rejoinArmed{false}, g_guardsArmed{false};

unsigned long long JsonNumber(const std::string& j, const char* key) {
    const std::string k = std::string("\"") + key + "\":";
    const size_t at = j.find(k);
    return at == std::string::npos ? 0 : strtoull(j.c_str() + at + k.size(), nullptr, 10);
}

void LoadProtection() {
    g_protStart = (long long)time(nullptr);
    g_protFirst = g_protStart;
    if (!g_protPath[0]) return;
    FILE* f = nullptr;
    if (fopen_s(&f, g_protPath, "rb") || !f) return;
    char buf[1024] = {0};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    const std::string j(buf, n);
    g_protBase[0] = JsonNumber(j, "fairPromoted");
    g_protBase[1] = JsonNumber(j, "rejoinCleaned");
    g_protBase[2] = JsonNumber(j, "riderInfo");
    const unsigned long long first = JsonNumber(j, "since");
    if (first > 0) g_protFirst = (long long)first;
}

void SaveProtection() {
    if (!g_protPath[0]) return;
    char j[256];
    _snprintf_s(j, sizeof(j), _TRUNCATE,
                "{\"since\":%lld,\"fairPromoted\":%llu,\"rejoinCleaned\":%llu,\"riderInfo\":%llu}\n",
                g_protFirst, g_protBase[0] + g_prot.fairPromoted.load(),
                g_protBase[1] + g_prot.rejoinCleaned.load(), g_protBase[2] + g_prot.riderInfo.load());
    const std::string tmp = std::string(g_protPath) + ".tmp";
    FILE* f = nullptr;
    if (fopen_s(&f, tmp.c_str(), "wb") || !f) return;
    fputs(j, f);
    fclose(f);
    MoveFileExA(tmp.c_str(), g_protPath, MOVEFILE_REPLACE_EXISTING);
}

std::string BuildProtectionJson() {
    const unsigned long long fair = g_prot.fairPromoted.load(), rejoin = g_prot.rejoinCleaned.load(),
                             ri = g_prot.riderInfo.load();
    std::string j = "{\"frostserver\":\"" FROSTMOD_VERSION "\",";
    j += "\"startedAt\":" + std::to_string(g_protStart) + ",\"since\":" + std::to_string(g_protFirst) + ",";
    j += "\"fixes\":[";
    j += "{\"id\":\"fair-send\",\"name\":\"Distant riders kept visible\",\"on\":" +
         std::string(g_fairArmed.load() ? "true" : "false") + ",\"session\":" + std::to_string(fair) +
         ",\"total\":" + std::to_string(g_protBase[0] + fair) + ",\"unit\":\"riders kept drawn\"},";
    j += "{\"id\":\"rejoin\",\"name\":\"Riders who left removed from every screen\",\"on\":" +
         std::string(g_rejoinArmed.load() ? "true" : "false") + ",\"session\":" + std::to_string(rejoin) +
         ",\"total\":" + std::to_string(g_protBase[1] + rejoin) + ",\"unit\":\"departures cleaned up\"},";
    j += "{\"id\":\"rider-info\",\"name\":\"Host crash when someone joins (+0x7A860)\",\"on\":" +
         std::string(g_guardsArmed.load() ? "true" : "false") + ",\"session\":" + std::to_string(ri) +
         ",\"total\":" + std::to_string(g_protBase[2] + ri) + ",\"unit\":\"crashes stopped\"}";
    j += "]}";
    return j;
}

// ---------------------------------------------------------------------------
// physics profile: who proved it (physprofile.h). The HTTP thread hands out nonces and reads
// the report; the game's own thread takes the proofs and decides when a rider has loaded in.
// ---------------------------------------------------------------------------
std::mutex                           g_physMutex;
physprofile::Gate                    g_physGate;
// wetgrip::Declared for a profile that lists wetgrip, else "": sent with every challenge and
// part of every proof. Fixed at start, like the profile.
static std::string g_physWeather;
std::unordered_map<int, std::string> g_physRiders;   // client id -> address, riders let in
unsigned long long                   g_physRefused = 0;
std::atomic<bool>                    g_physArmed{false};   // the gate is in

std::string BuildPhysicsJson() {
    std::string physics; bool require;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); physics = g_cfg.physics; require = g_cfg.requirePhysics; }
    std::string j = physics.empty() ? std::string("{\"profile\":null,") : "{\"profile\":\"" + physics + "\",";
    j += std::string("\"require\":") + (require ? "true" : "false") + ",";
    j += std::string("\"gate\":") + (g_physArmed.load() ? "true" : "false") + ",";
    const uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> lk(g_physMutex);
    j += "\"refused\":" + std::to_string(g_physRefused) + ",\"riders\":[";
    bool first = true;
    for (const auto& r : g_physRiders) {
        j += std::string(first ? "" : ",") + "{\"id\":" + std::to_string(r.first) + ",\"applied\":" +
             (g_physGate.Proven(r.second, now) ? "true" : "false") + "}";
        first = false;
    }
    j += "]}";
    return j;
}

std::string BuildInfoJson() {
    std::string track;
    bool active = GetCurrentTrack(track);
    std::string serverName, physics; std::string version = FROSTMOD_VERSION;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); serverName = g_cfg.name; physics = g_cfg.physics; }

    std::string j = "{\"frostserver\":\"" + jsonEscape(version) + "\",";
    j += "\"name\":\"" + jsonEscape(serverName) + "\",";
    j += physics.empty() ? std::string("\"physics\":null,") : "\"physics\":\"" + jsonEscape(physics) + "\",";
    if (!active) {
        j += "\"currentMap\":null}";
    } else {
        std::string link = LinkForTrack(track);
        j += "\"currentMap\":{\"name\":\"" + jsonEscape(track) + "\",";
        if (link.empty()) j += "\"link\":null,\"haveLink\":false}}";
        else              j += "\"link\":\"" + jsonEscape(link) + "\",\"haveLink\":true}}";
    }
    return j;
}

std::string BuildMapsJson() {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    std::string j = "{\"maps\":[";
    for (size_t i = 0; i < g_cfg.maps.size(); ++i) {
        if (i) j += ",";
        j += "{\"name\":\"" + jsonEscape(g_cfg.maps[i].first) + "\",";
        j += "\"link\":\"" + jsonEscape(g_cfg.maps[i].second) + "\"}";
    }
    j += "]}";
    return j;
}

std::string BuildMessagesJson(uint32_t since) {
    std::vector<servermsg::Message> newer;
    uint32_t head = 0;
    {
        std::lock_guard<std::mutex> lk(g_msgMutex);
        head = g_msgSeq;
        for (const auto& m : g_ring)
            if (m.seq > since) newer.push_back(m);
    }
    return servermsg::BuildFeedJson(newer, head);
}

void SendResponse(SOCKET c, const char* status, const char* contentType, const std::string& body) {
    char header[256];
    int n = _snprintf_s(header, sizeof(header), _TRUNCATE,
        "HTTP/1.1 %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n"
        "\r\n",
        status, contentType, body.size());
    if (n > 0) send(c, header, n, 0);
    if (!body.empty()) send(c, body.c_str(), (int)body.size(), 0);
}

// Extract the request path (without query) from a raw request. "" on failure.
std::string ParsePath(const char* req, int len) {
    // "GET /path?x HTTP/1.1"
    const char* p = (const char*)memchr(req, ' ', len);
    if (!p) return "";
    ++p;
    const char* end = req + len;
    const char* q = p;
    while (q < end && *q != ' ' && *q != '?' && *q != '\r' && *q != '\n') ++q;
    return std::string(p, q - p);
}

// One query parameter of the request line, as a non-negative integer. ParsePath stops at
// '?' on purpose - the other routes take no parameters - so the query is read here instead.
uint32_t ParseQueryUInt(const std::string& req, const char* key, uint32_t def) {
    std::string line = req.substr(0, req.find('\r'));
    size_t q = line.find('?');
    if (q == std::string::npos) return def;
    size_t sp = line.find(' ', q);
    std::string query = line.substr(q + 1, sp == std::string::npos ? std::string::npos : sp - q - 1);
    const std::string needle = std::string(key) + "=";
    for (size_t k = query.find(needle); k != std::string::npos; k = query.find(needle, k + 1)) {
        if (k != 0 && query[k - 1] != '&') continue;      // "since=" not "notsince="
        const char* p = query.c_str() + k + needle.size();
        if (*p < '0' || *p > '9') return def;
        return (uint32_t)strtoul(p, nullptr, 10);
    }
    return def;
}

// The trimmed value of a header, matched case-insensitively. "" when absent.
std::string HeaderValue(const std::string& req, const char* name) {
    const std::string lower_req = lower(req);
    const std::string needle = "\r\n" + lower(name) + ":";
    size_t k = lower_req.find(needle);
    if (k == std::string::npos) return "";
    size_t start = k + needle.size();
    size_t eol = req.find('\r', start);
    if (eol == std::string::npos) return "";
    return trim(req.substr(start, eol - start));
}

// 404 while no profile is declared: there is nothing to prove.
void HandlePhysicsChallenge(SOCKET c, uint32_t peerIp) {
    std::string physics;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); physics = g_cfg.physics; }
    unsigned char random[physprofile::kNonceBytes];
    if (physics.empty()) {
        SendResponse(c, "404 Not Found", "text/plain", "not found");
    } else if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        SendResponse(c, "500 Internal Server Error", "text/plain", "no random source");
    } else {
        std::string nonce;
        { std::lock_guard<std::mutex> lk(g_physMutex); nonce = g_physGate.Challenge(peerIp, random, GetTickCount64()); }
        SendResponse(c, "200 OK", "application/json", physprofile::BuildChallenge(physics, nonce, g_physWeather));
    }
}

// A live announcement pushed over HTTP. The only write this server accepts, so everything
// about it is bounded: the body has a cap, the token must match, and the message goes
// through exactly the same clamps as a line configured in the file.
constexpr size_t kMaxBody = 4096;

// Wrong-token backoff per address. Touched only by the server thread.
announceauth::FailGate g_announceFails;

void HandleAnnounce(SOCKET c, std::string& req, uint32_t peerIp) {
    std::string token;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); token = g_cfg.announceToken; }
    if (token.empty()) {
        // Indistinguishable from a server that has no such route, which is the point.
        SendResponse(c, "404 Not Found", "text/plain", "not found");
        return;
    }
    const uint64_t now = GetTickCount64();
    if (g_announceFails.Blocked(peerIp, now)) {
        SendResponse(c, "429 Too Many Requests", "text/plain", "too many wrong tokens; wait");
        return;
    }
    const std::string got = announceauth::BearerToken(HeaderValue(req, "authorization"));
    if (!announceauth::TokenMatches(got, token)) {
        g_announceFails.Fail(peerIp, now);
        SendResponse(c, "401 Unauthorized", "text/plain", "bad or missing bearer token");
        Log("[announce] rejected a push: wrong token");
        return;
    }
    g_announceFails.Ok(peerIp);

    size_t hend = req.find("\r\n\r\n");
    if (hend == std::string::npos) {
        SendResponse(c, "400 Bad Request", "text/plain", "malformed request");
        return;
    }
    const size_t declared = (size_t)atoi(HeaderValue(req, "content-length").c_str());
    if (declared > kMaxBody) {
        SendResponse(c, "413 Payload Too Large", "text/plain", "body too large");
        return;
    }
    // httpmux only hands over a request once the declared body is all here.
    std::string body = req.substr(hend + 4, declared);

    servermsg::Message m;
    if (!servermsg::ParseMessageObject(body, m)) {
        SendResponse(c, "400 Bad Request", "application/json",
                     "{\"error\":\"expected {\\\"text\\\":\\\"...\\\"} with optional color, style, seconds\"}");
        return;
    }
    const uint32_t seq = PublishMessage(m.text, m.rgb, m.style, m.seconds);
    Log("[announce] published seq=%u style=%s color=%06X '%s'",
        seq, servermsg::StyleName(m.style), m.rgb, m.text.c_str());
    SendResponse(c, "200 OK", "application/json", "{\"seq\":" + std::to_string(seq) + "}");
}

// One complete request, already read by httpmux (which owns every recv and every deadline).
void HandleConnection(SOCKET c, std::string& req, uint32_t peerIp) {
    const char* buf = req.c_str();
    const int   len = (int)req.size();

    const bool isGet  = _strnicmp(buf, "GET ",  4) == 0;
    const bool isPost = _strnicmp(buf, "POST ", 5) == 0;
    if (!isGet && !isPost) {
        SendResponse(c, "405 Method Not Allowed", "text/plain", "method not allowed");
        return;
    }
    std::string path = ParsePath(buf, len);

    if (isPost) {
        if (path == "/frostserver/announce") HandleAnnounce(c, req, peerIp);
        else SendResponse(c, "404 Not Found", "text/plain", "not found");
        return;
    }

    if (path == "/frostserver/info")
        SendResponse(c, "200 OK", "application/json", BuildInfoJson());
    else if (path == "/frostserver/protection")
        SendResponse(c, "200 OK", "application/json", BuildProtectionJson());
    else if (path == "/frostserver/physics")
        SendResponse(c, "200 OK", "application/json", BuildPhysicsJson());
    else if (path == "/frostserver/physics/challenge")
        HandlePhysicsChallenge(c, peerIp);
    else if (path == "/frostserver/maps")
        SendResponse(c, "200 OK", "application/json", BuildMapsJson());
    else if (path == "/frostserver/messages")
        SendResponse(c, "200 OK", "application/json",
                     BuildMessagesJson(ParseQueryUInt(req, "since", 0)));
    else if (path == "/health" || path == "/frostserver/health")
        SendResponse(c, "200 OK", "text/plain", "ok");
    else
        SendResponse(c, "404 Not Found", "text/plain", "not found");
}

// Never let a bad request take down the listener. Its own function: __try cannot sit in one
// that unwinds C++ objects.
void HandleGuarded(SOCKET c, std::string& req, uint32_t peerIp) {
    __try { HandleConnection(c, req, peerIp); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("[http] request handler faulted - caught."); }
}

void HttpServerLoop(std::string host, int port, bool pinned) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        Log("[http] WSAStartup failed; API disabled.");
        return;
    }
    int got = 0;
    g_listenSock = httpmux::Listen(host.c_str(), port, pinned, &got);
    if (g_listenSock == INVALID_SOCKET) {
        Log("[http] could not listen on %s:%d (%d)%s; API disabled.", host.c_str(), port, got,
            got == WSAEADDRINUSE ? (pinned ? " - port in use, and pinned in api_bind" : " - no free port") : "");
        WSACleanup();
        return;
    }
    if (got != port) Log("[http] port %d is taken (another server in this folder?), using %d", port, got);
    port = got;

    Log("[http] listening on %s:%d  (GET /frostserver/info, /frostserver/maps, "
        "/frostserver/messages, /frostserver/physics, /health; POST /frostserver/announce)", host.c_str(), port);
    // One thread, many connections: a client that connects and goes quiet is dropped after
    // httpmux::kRequestMs and holds nobody else up meanwhile, and due announcements go out on
    // every pass whatever the clients are doing (security report A10).
    httpmux::Serve(g_listenSock, g_httpRunning,
                   [](SOCKET c, std::string& req, uint32_t ip) { HandleGuarded(c, req, ip); },
                   [] { ScheduleTick(); });
    SOCKET s = g_listenSock; g_listenSock = INVALID_SOCKET;
    if (s != INVALID_SOCKET) closesocket(s);
    WSACleanup();
    Log("[http] server stopped.");
}

void StartHttpServer() {
    if (g_httpRunning.exchange(true)) return;   // already running
    std::string host; int port; bool pinned;
    {
        std::lock_guard<std::mutex> lk(g_cfgMutex);
        if (!g_cfg.http) { g_httpRunning = false; Log("[http] off by config (http: false)"); return; }
        host = g_cfg.apiHost;
        pinned = g_cfg.apiPort != 0;
        port = pinned ? g_cfg.apiPort : servermsg::ApiPort(g_cfg.port, g_gamePort);
    }
    // Detached on purpose: we never join. Joining from DllMain/DLL_PROCESS_DETACH
    // would deadlock on the loader lock, and a joinable std::thread still alive at
    // exit calls std::terminate. Stop signals via the atomic + closing the socket.
    std::thread(HttpServerLoop, host, port, pinned).detach();
}

void StopHttpServer() {
    if (!g_httpRunning.exchange(false)) return;
    SOCKET s = g_listenSock;             // hand off, then close to unblock accept()
    g_listenSock = INVALID_SOCKET;
    if (s != INVALID_SOCKET) closesocket(s);
}

// Diagnostic: log every run of >=3 printable ASCII chars in a buffer, with its
// offset. Lets the first dedicated-server run reveal exactly where a callback's
// track/name strings sit - verifying the struct layout on THIS game build
// instead of trusting it (RaceEvent's track is expected at +0x68).
void LogAsciiRuns(const char* tag, const void* data, int size) {
    if (!data || size <= 0) return;
    const unsigned char* p = (const unsigned char*)data;
    int cap = size < 512 ? size : 512;      // guard against a bogus size
    int start = -1;
    char run[128];
    for (int i = 0; i <= cap; ++i) {
        bool printable = (i < cap) && p[i] >= 0x20 && p[i] < 0x7f;
        if (printable && start < 0) start = i;
        if (!printable && start >= 0) {
            int len = i - start;
            if (len >= 3) {
                int copy = len < (int)sizeof(run) - 1 ? len : (int)sizeof(run) - 1;
                memcpy(run, p + start, (size_t)copy); run[copy] = 0;
                Log("%s +0x%02X: '%s'", tag, start, run);
            }
            start = -1;
        }
    }
}

#ifndef FROSTSERVER_EXE

// Every fix below finds its code by beta21g's pattern (hookutil::Code), checks the bytes there
// against beta21g's and beta21f's, and goes in only on an exact match. On any other build it
// logs that and stays out.
static uintptr_t g_base = 0;

static bool ReadCode(uintptr_t rva, void* out, size_t n) {
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(g_base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(g_base + dos->e_lfanew);
    if (rva + n > nt->OptionalHeader.SizeOfImage) return false;
    __try { memcpy(out, reinterpret_cast<const void*>(g_base + rva), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool CodeIs(uintptr_t rva, const uint8_t* want, size_t n) {
    uint8_t got[64];
    return rva && n <= sizeof(got) && ReadCode(rva, got, n) && memcmp(got, want, n) == 0;
}

// The RVA of the code beta21g has at `rva` in this build, found by its pattern; 0 if it is not
// there.
static uintptr_t Located(uintptr_t rva) {
    const uintptr_t at = hookutil::Code(rva);
    return at ? at - g_base : 0;
}

static bool Hook(uintptr_t rva, void* detour, void** orig) {
    void* target = reinterpret_cast<void*>(g_base + rva);
    if (MH_CreateHook(target, detour, orig) != MH_OK) return false;
    if (MH_EnableHook(target) == MH_OK) return true;
    MH_RemoveHook(target);
    return false;
}

static bool ShouldLog(unsigned long long n) { return n <= 20 || (n & (n - 1)) == 0; }

// Whether MX Bikes' code is final and hookable. The dinput8 shim gets here before it is: SteamStub
// writes the code after the exe's imports (and so the shim) are loaded, a pattern looked for
// before then is not found for good, and the pages turn executable only after the code is
// written (beta21g: read-write for a moment), which MinHook refuses. So wait for both, up to
// 60 s. A plugin loaded by the game finds both done already.
static bool GameCodeReady() {
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, sizeof(exe));
    const char* leaf = strrchr(exe, '\\');
    leaf = leaf ? leaf + 1 : exe;
    if (_stricmp(leaf, "mxbikes.exe") != 0) {
        Log("[hooks] none applied: host is '%s', the offsets are MX Bikes'", leaf);
        return false;
    }
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    hookutil::SetLog(&Log);
    hookutil::SetGameContext(g_base, &GAME_MXB);
#ifdef FROSTSERVER_SHIM
    const uintptr_t scanner = hookutil::WaitForScanner(60000);
    const int pageWaits = 600;
#else
    // The plugin runs on the game's thread, after the code is final: never wait there.
    const uintptr_t scanner = hookutil::WaitForScanner(0);
    const int pageWaits = 0;
#endif
    MEMORY_BASIC_INFORMATION page{};
    for (int i = 0; scanner && i < pageWaits && VirtualQuery(reinterpret_cast<void*>(scanner), &page, sizeof(page)) &&
                    !(page.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
         ++i)
        Sleep(100);
    if (!scanner) { Log("[hooks] none applied: the game's code never became readable"); return false; }
    if (MH_Initialize() != MH_OK) { Log("[hooks] none applied: MinHook init failed"); return false; }
    return true;
}

// ---- rejoin: a rider who leaves is removed from every screen (serverrejoin.h) -----------
struct RejoinSites {
    const char* build;
    const uint8_t *leftBytes, *removeBytes, *walkBytes;
};
constexpr RejoinSites kRejoinSites[] = {
    {"beta21g", serverrejoin::kLeft, serverrejoin::kRemove, serverrejoin::kRemoveWalk},
    {"beta21f", serverrejoin::kLeft21f, serverrejoin::kRemove21f, serverrejoin::kRemoveWalk21f},
};

using ClientLeftFn   = int (*)(void* client, int reason, int a, int b);
using EntityRemoveFn = int (*)(int id);
static ClientLeftFn   g_clientLeftOrig = nullptr;
static EntityRemoveFn g_entityRemove   = nullptr;
static uintptr_t      g_entities       = 0;   // VA of record 0's id
static std::atomic<bool> g_rejoinRan{false};

static int RejoinClientLeft(void* client, int reason, int a, int b) {
    const int rc = g_clientLeftOrig(client, reason, a, b);
    if (!client) return rc;
    const int32_t id = *reinterpret_cast<const int32_t*>(client);
    int32_t owned[serverrejoin::kEntities];
    const int n = serverrejoin::OwnedBy(id, [](int i, int32_t* flag, int32_t* eid, int32_t* owner) {
        const uint8_t* rec = reinterpret_cast<const uint8_t*>(g_entities + (size_t)i * serverrejoin::kEntityStride);
        *flag  = *reinterpret_cast<const int32_t*>(rec - 4);
        *eid   = *reinterpret_cast<const int32_t*>(rec + serverrejoin::kIdAt);
        *owner = *reinterpret_cast<const int32_t*>(rec + serverrejoin::kOwnerAt);
        return true;
    }, owned, serverrejoin::kEntities);
    int removed = 0;
    for (int i = 0; i < n; ++i)
        if (g_entityRemove(owned[i]) == 0) ++removed;
    if (!g_rejoinRan.exchange(true))
        Log("[rejoin] ran: client %d left (reason %d), %d rider entit%s of theirs still on the track",
            id, reason, n, n == 1 ? "y" : "ies");
    if (removed) {
        const unsigned long long total = g_prot.rejoinCleaned.fetch_add((unsigned)removed) + removed;
        if (ShouldLog(total))
            Log("[rejoin] client %d left (reason %d): removed %d rider entit%s from every screen "
                "(%llu so far)", id, reason, removed, removed == 1 ? "y" : "ies", total);
        SaveProtection();
    }
    return rc;
}

static void StartRejoinFix(bool on) {
    if (!on) { Log("[rejoin] off by config; a rider who leaves stays on screen as the game ships"); return; }
    using namespace serverrejoin;
    const uintptr_t left = Located(kRvaClientLeft), remove = Located(kRvaEntityRemove), walk = Located(kRvaRemoveWalk);
    const RejoinSites* s = nullptr;
    for (const auto& c : kRejoinSites)
        if (CodeIs(left, c.leftBytes, kLeftLen) && CodeIs(remove, c.removeBytes, kRemoveLen) &&
            CodeIs(walk, c.walkBytes, kRemoveWalkLen) && DecodeTable(c.walkBytes, walk) == kRvaEntities) {
            s = &c;
            break;
        }
    if (!s) {
        Log("[rejoin] not applied: the departure code is neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    g_entities = g_base + kRvaEntities;
    g_entityRemove = reinterpret_cast<EntityRemoveFn>(g_base + remove);
    if (!Hook(left, reinterpret_cast<void*>(&RejoinClientLeft), reinterpret_cast<void**>(&g_clientLeftOrig))) {
        Log("[rejoin] not applied: could not hook +0x%llX", (unsigned long long)left);
        return;
    }
    g_rejoinArmed.store(true);
    Log("[rejoin] on (%s): a rider who leaves is removed from every client's track, not just the "
        "rider list (hook at +0x%llX)", s->build, (unsigned long long)left);
}

// ---- crash guards shared with FrostMod (sessionguards.h, riderinfo) -----------------------
struct RiderInfoSites {
    const char* build;
    const uint8_t *fnBytes, *caseBytes;
};
constexpr RiderInfoSites kRiderInfoSites[] = {
    {"beta21g", sessionguards::riderinfo::kFn, sessionguards::riderinfo::kCase},
    {"beta21f", sessionguards::riderinfo::kFn21f, sessionguards::riderinfo::kCase21f},
};

using RiderInfoFn = int (*)(int id, void* out);
static RiderInfoFn g_riderInfoOrig = nullptr;
static std::atomic<bool> g_riderInfoRan{false};

static int GuardRiderInfo(int id, void* out) {
    const int rc = g_riderInfoOrig(id, out);
    if (!g_riderInfoRan.exchange(true)) Log("[guard] ran: the game asked for rider %d's details", id);
    if (!sessionguards::riderinfo::ShouldClear(rc, out)) return rc;
    memset(out, 0, sessionguards::riderinfo::kOutBytes);
    const unsigned long long n = g_prot.riderInfo.fetch_add(1) + 1;
    if (ShouldLog(n))
        Log("[guard] rider %d asked about is not in the list; answered empty instead of the crash "
            "at mxbikes.exe+0x7A860 (%llu so far)", id, n);
    SaveProtection();
    return rc;
}

static void StartCrashGuards(bool on) {
    if (!on) { Log("[guard] crash guards off by config"); return; }
    using namespace sessionguards::riderinfo;
    const uintptr_t fn = Located(kRvaFn), jobCase = Located(kRvaCase), caller = Located(kRvaCaller);
    // The dispatcher's table must send job 0x27A to the case we check.
    uint8_t entry[4];
    const RiderInfoSites* s = nullptr;
    if (ReadCode(kRvaJumpTable + 4 * kJob, entry, sizeof(entry)) &&
        (uint32_t)sessionguards::Disp32(entry) == (uint32_t)jobCase)
        for (const auto& c : kRiderInfoSites)
            if (CodeIs(fn, c.fnBytes, kFnLen) && CodeIs(jobCase, c.caseBytes, kCaseLen) &&
                CodeIs(caller, kCaller, kCallerLen)) {
                s = &c;
                break;
            }
    if (!s) {
        Log("[guard] rider-info guard not applied: the bytes are neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    if (!Hook(fn, reinterpret_cast<void*>(&GuardRiderInfo), reinterpret_cast<void**>(&g_riderInfoOrig))) {
        Log("[guard] rider-info guard not applied: could not hook +0x%llX", (unsigned long long)fn);
        return;
    }
    g_guardsArmed.store(true);
    Log("[guard] on (%s): details asked for a rider who is not in the list come back empty (the crash at "
        "+0x%llX)", s->build, (unsigned long long)kRvaFault);
}

// ---- beta21f setup ban (setupguard.h) ----------------------------------------------------
using ValidateFn = int (*)(const uint8_t* def, const uint8_t* setup);
using SetupJobFn = int (*)(int world, const uint8_t* setup);
static ValidateFn g_validateOrig = nullptr;
static SetupJobFn g_setupJobOrig = nullptr;
static thread_local bool t_validatorRan = false;
static std::atomic<unsigned long long> g_setupPassed{0}, g_setupKept{0};
static std::atomic<bool> g_setupRan{false};

static void LogSetupFailures(const setupguard::Failure* f, size_t n, const char* verdict) {
    char line[1024];
    int at = _snprintf_s(line, sizeof(line), _TRUNCATE, "[setup] the game rejected a setup (%s):", verdict);
    for (size_t i = 0; i < n && i < 12 && at > 0 && at < (int)sizeof(line) - 80; ++i) {
        const auto& fd = setupguard::kFields[f[i].field];
        const int w = f[i].gear >= 0
            ? _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, " gear%d(+0x%X)=%d max %d",
                          f[i].gear, fd.setup + 4 * f[i].gear, f[i].value, f[i].limit)
            : _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, " %s(+0x%X)=%d max %d [def+0x%X]",
                          fd.name, fd.setup, f[i].value, f[i].limit, fd.limit);
        if (w > 0) at += w;
    }
    Log("%s", line);
}

static size_t EvaluateSafely(const uint8_t* def, const uint8_t* setup, setupguard::Failure* f, size_t cap,
                             bool* readOk) {
    __try { *readOk = true; return setupguard::Evaluate(def, setup, f, cap); }
    __except (EXCEPTION_EXECUTE_HANDLER) { *readOk = false; return 0; }
}

static int GuardValidate(const uint8_t* def, const uint8_t* setup) {
    t_validatorRan = true;
    const int rc = g_validateOrig(def, setup);
    if (rc == 0 || !def || !setup) return rc;
    setupguard::Failure f[48];
    bool readOk = false;
    size_t n = EvaluateSafely(def, setup, f, 48, &readOk);
    if (!readOk) { Log("[setup] could not read the setup or the bike; the game's ban stands"); return rc; }
    if (n > 48) n = 48;
    if (setupguard::OnlyBroken(f, n)) {
        const unsigned long long k = g_setupPassed.fetch_add(1) + 1;
        if (ShouldLog(k)) LogSetupFailures(f, n, "a beta21f mistake, let through");
        return 0;
    }
    const unsigned long long k = g_setupKept.fetch_add(1) + 1;
    if (ShouldLog(k))
        LogSetupFailures(f, n, n ? "out of range, the game's ban stands" : "no field out of range by our table");
    return rc;
}

static int GuardSetupJob(int world, const uint8_t* setup) {
    t_validatorRan = false;
    const int rc = g_setupJobOrig(world, setup);
    if (!g_setupRan.exchange(true)) Log("[setup] ran: checked a setup for world %d (game said %d)", world, rc);
    // No vehicle for this rider yet: the handle the server passes is 0 until the rider's state and
    // bike are in (re-set every tick), and then the game bans without looking at the setup. On the
    // host's own check that is never a cheat, so it is let through; a setup it does check keeps the
    // rules above.
    if (rc != 0 && !t_validatorRan && setupguard::IsHostSetup(reinterpret_cast<uintptr_t>(setup) - g_base)) {
        Log("[setup] no bike loaded yet for world %d: the game would ban this rider for Bike Setup "
            "without looking at the setup; let through", world);
        return 0;
    }
    return rc;
}

struct SetupSites {
    const char* build;
    const uint8_t* job;
};
constexpr SetupSites kSetupSites[] = {
    {"beta21g", setupguard::kSetupJob},
    {"beta21f", setupguard::kSetupJob21f},
};

static void StartSetupGuard(bool on) {
    if (!on) { Log("[setup] off by config; the beta21f setup check runs as PiBoSo ships it"); return; }
    using namespace setupguard;
    const uintptr_t validator = Located(kRvaValidator), job = Located(kRvaSetupJob);
    const SetupSites* s = nullptr;
    for (const auto& c : kSetupSites)
        if (CodeIs(validator, kValidator, kValidatorLen) && CodeIs(job, c.job, kSetupJobLen)) {
            s = &c;
            break;
        }
    if (!s) {
        Log("[setup] not applied: the setup check is neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    void* v = reinterpret_cast<void*>(g_base + validator);
    void* j = reinterpret_cast<void*>(g_base + job);
    if (MH_CreateHook(v, reinterpret_cast<void*>(&GuardValidate), reinterpret_cast<void**>(&g_validateOrig)) != MH_OK ||
        MH_CreateHook(j, reinterpret_cast<void*>(&GuardSetupJob), reinterpret_cast<void**>(&g_setupJobOrig)) != MH_OK ||
        MH_EnableHook(v) != MH_OK || MH_EnableHook(j) != MH_OK) {
        MH_DisableHook(v);
        MH_DisableHook(j);
        Log("[setup] not applied: could not hook +0x%llX / +0x%llX", (unsigned long long)validator,
            (unsigned long long)job);
        return;
    }
    Log("[setup] on (%s): a setup the game rejects is re-checked field by field; only a tyre size checked "
        "against an empty size list on this server is let through (hooks at +0x%llX, +0x%llX)",
        s->build, (unsigned long long)validator, (unsigned long long)job);
}

// ---- fair send: keeping a starved rider in the packet (fairsend.h) -----------------------
// WHERE WE STEP IN. The builder at `0x29C760` populates the candidate list, sorts it by
// distance, drops riders whose send interval has not elapsed, and only then starts writing
// the packet. The first thing it writes with is `writer_init` at `0x283590`, so a hook on
// that helper lands exactly between "the list is final" and "the packet is filled".
//
// `writer_init` is shared by every message builder in the game, so the detour checks the
// return address against the instruction after the builder's own call site. Everything else
// comes out of static memory: the candidate array is at a fixed address and each record
// already carries its own staleness.
using WriterInitFn = void* (*)(void*, void*, int);
static WriterInitFn g_writerInitOrig = nullptr;
static uintptr_t    g_builderRet     = 0;   // VA of the builder's call return in this build
static uintptr_t    g_candidates     = 0;
static int          g_fairTicks      = fairsend::kPromoteAtTicks;
static std::atomic<bool> g_fairRan{false};

static void* FairWriterInit(void* w, void* buf, int cap) {
    if ((uintptr_t)_ReturnAddress() == g_builderRet) {
        auto* recs = reinterpret_cast<fairsend::Record*>(g_candidates);
        const int n = fairsend::CountFilled(recs, (int)fairsend::kMaxRecords);
        if (!g_fairRan.exchange(true)) Log("[fairsend] ran: first rider packet, %d rider%s in it", n, n == 1 ? "" : "s");
        const int moved = fairsend::Promote(recs, n, g_fairTicks);
        g_prot.fairPasses.fetch_add(1, std::memory_order_relaxed);
        // Said once: a promotion means this server was about to drop a rider off somebody's
        // screen. This runs about thirty times a second per rider, so a line each time would
        // bury the log.
        if (moved && g_prot.fairPromoted.fetch_add((unsigned)moved, std::memory_order_relaxed) == 0)
            Log("[fairsend] this server is starving riders on a full gate; keeping them drawn from here on");
    }
    return g_writerInitOrig(w, buf, cap);
}

static void StartFairSend(bool on, int ticks) {
    if (!on) { Log("[fairsend] off by config; distant riders will vanish as the game ships"); return; }
    using namespace fairsend;
    // The three sites move together: beta21f has them 0x40 below beta21g. The shift is where this
    // build has the writer, found by its pattern.
    const uintptr_t shift = kRvaWriterInit - Located(kRvaWriterInit);
    uint8_t lea[7];
    if (!CodeIs(kRvaWriterInit - shift, kWriterInit, kWriterInitLen) ||
        !CodeIs(kRvaBuilderCallRet - shift - kCallSiteLen, kCallSite, kCallSiteLen) ||
        !ReadCode(kRvaCandidatesLea - shift, lea, sizeof(lea)) || lea[0] != 0x48 || lea[1] != 0x8d ||
        (lea[2] & 0xC7) != 0x05 || LeaTarget(lea, kRvaCandidatesLea - shift) != kRvaCandidates) {
        Log("[fairsend] not applied: the packet builder is neither beta21g's nor beta21f's. Nothing patched.");
        return;
    }
    g_builderRet = g_base + kRvaBuilderCallRet - shift;
    g_candidates = g_base + kRvaCandidates;
    g_fairTicks = ticks;
    if (!Hook(kRvaWriterInit - shift, reinterpret_cast<void*>(&FairWriterInit),
              reinterpret_cast<void**>(&g_writerInitOrig))) {
        Log("[fairsend] not applied: could not hook +0x%llX", (unsigned long long)(kRvaWriterInit - shift));
        return;
    }
    g_fairArmed.store(true);
    Log("[fairsend] on (%s): a rider silent for %d ticks goes to the front of the next packet (their game "
        "gives up at %d)", shift == 0 ? "beta21g" : shift == kBeta21fShift ? "beta21f" : "a build that moved it",
        ticks, kCliffTicks);
}

// ---- rider check: a position no bike could have ridden to (ridercheck.h) ------------------
using HubFn   = int (*)(void* client, void* reader);
using EjectFn = int (*)(int id, int reason, int detail);
struct RiderSeat {
    int32_t           id = 0;
    ridercheck::Watch watch;
    unsigned long long faults = 0;
};
static HubFn   g_hubOrig = nullptr;
static EjectFn g_eject   = nullptr;
static bool    g_riderKick = false;
static std::unordered_map<void*, RiderSeat> g_riderSeats;   // by client record; the hub runs on one thread
static std::atomic<bool> g_riderRan{false};

static int RiderCheckHub(void* client, void* reader) {
    const auto* r = static_cast<const uint8_t*>(reader);
    const int32_t len = *reinterpret_cast<const int32_t*>(r + ridercheck::kReaderLenAt);
    const int32_t pos = *reinterpret_cast<const int32_t*>(r + ridercheck::kReaderPosAt);
    ridercheck::Sample s;
    // A failed read leaves the game's reader past its end.
    if (pos >= len || !ridercheck::Parse(*reinterpret_cast<const uint8_t* const*>(r) + pos, (size_t)(len - pos), &s))
        return g_hubOrig(client, reader);
    const int32_t id = *static_cast<const int32_t*>(client);
    if (!g_riderRan.exchange(true)) Log("[ridercheck] ran: first position sample, from client %d", id);
    RiderSeat& seat = g_riderSeats[client];
    if (seat.id != id) seat = RiderSeat{id};
    const ULONGLONG now = GetTickCount64();
    const std::string fault = seat.watch.Take(s, (int32_t)(now / 30));
    if (fault.empty()) return g_hubOrig(client, reader);
    const bool kick = seat.watch.Fault(now) && g_riderKick;
    const bool kicked = kick && g_eject(id, ridercheck::kEjectKicked, 0) == 0;
    // A moved bike faults thirty times a second.
    ++seat.faults;
    if (kicked || ShouldLog(seat.faults))
        Log("[ridercheck] client %d %s%s (%llu from this rider)", id, fault.c_str(),
            kicked ? ": kicked" : kick ? ": eject refused" : "", seat.faults);
    if (kicked) {
        g_riderSeats.erase(client);
        return 0;
    }
    // A position that is not a number never reaches the game, in either mode.
    return ridercheck::Finite(s.position) ? g_hubOrig(client, reader) : 0;
}

// ---- input guards: messages checked before the game parses them (inputguards.h) -----------
using ConnlessFn = int (*)(int peer, inputguards::Reader* r);
using PeerAddrFn = uint8_t (*)(int peer, void* out);
static ConnlessFn g_connlessOrig = nullptr;
static PeerAddrFn g_peerAddr = nullptr;
static inputguards::SourceLimit g_sourceLimit;   // the connectionless handler runs on one thread
static std::atomic<unsigned long long> g_worldDropped{0}, g_sourceDropped{0};
// The hub is hooked once, for whichever of the two is on.
static std::atomic<bool> g_worldDataOn{false}, g_riderOn{false};
static bool g_hubHooked = false;

static int GuardedHub(void* client, void* reader) {
    using namespace inputguards;
    auto* r = static_cast<Reader*>(reader);
    const int64_t avail = int64_t{r->length} - r->pos;
    const uint8_t* msg = r->data + r->pos;
    int32_t type = 0;
    if (g_worldDataOn.load(std::memory_order_relaxed) && avail >= 4) memcpy(&type, msg, 4);
    if (type == kWorldDataType) {
        const void* buffers[kChannels];
        memcpy(buffers, static_cast<const uint8_t*>(client) + kClientChannels, sizeof(buffers));
        if (!WorldDataFits(msg, avail, buffers, reinterpret_cast<const uint8_t*>(g_base + kRvaChannels))) {
            int32_t head[5] = {};
            memcpy(head, msg, avail < 20 ? (size_t)avail : 20);
            r->pos = r->length;
            const unsigned long long n = ++g_worldDropped;
            if (ShouldLog(n))
                Log("[input] dropped a world-data message from client %d: channel %d, block %d, offset %d, length %d "
                    "does not fit (%llu so far)", *static_cast<const int32_t*>(client), head[1], head[2], head[3],
                    head[4], n);
            return 0;
        }
    }
    return g_riderOn.load(std::memory_order_relaxed) ? RiderCheckHub(client, reader) : g_hubOrig(client, reader);
}

static bool HookHub(uintptr_t hub) {
    if (!g_hubHooked)
        g_hubHooked = Hook(hub, reinterpret_cast<void*>(&GuardedHub), reinterpret_cast<void**>(&g_hubOrig));
    return g_hubHooked;
}

static int GuardedConnless(int peer, inputguards::Reader* r) {
    using namespace inputguards;
    uint8_t addr[kPeerAddrBytes] = {};
    if (g_peerAddr(peer, addr) == 1) {
        uint8_t key[16];
        SourceKey(addr, key);
        if (!g_sourceLimit.Allow(key, GetTickCount64())) {
            const unsigned long long n = ++g_sourceDropped;
            if (ShouldLog(n)) {
                char who[48];
                if (memcmp(key, "\0\0\0\0\0\0\0\0\0\0\xff\xff", 12) == 0)
                    _snprintf_s(who, sizeof(who), _TRUNCATE, "%u.%u.%u.%u", key[12], key[13], key[14], key[15]);
                else
                    _snprintf_s(who, sizeof(who), _TRUNCATE, "%x:%x:%x:%x:%x:%x:%x:%x", key[0] << 8 | key[1],
                                key[2] << 8 | key[3], key[4] << 8 | key[5], key[6] << 8 | key[7],
                                key[8] << 8 | key[9], key[10] << 8 | key[11], key[12] << 8 | key[13],
                                key[14] << 8 | key[15]);
                Log("[input] %s is over %d connectionless packets a second; dropped (%llu so far)", who,
                    (int)SourceLimit::kPerSecond, n);
            }
            return 0;
        }
    }
    return g_connlessOrig(peer, r);
}

static void StartRiderCheck(ridercheck::Mode mode) {
    if (mode == ridercheck::Mode::Off) { Log("[ridercheck] off by config; rider positions are not checked"); return; }
    using namespace ridercheck;
    const uintptr_t hub = Located(kRvaHub), dataCase = Located(kRvaCase), read = Located(kRvaReadI32),
                    eject = Located(kRvaEject);
    // The hub's tables must send type 0x28 to the case we check.
    uint8_t index = 0, entry[4];
    if (!CodeIs(hub, kHub, kHubLen) || !CodeIs(dataCase, kCase, kCaseLen) || !CodeIs(read, kReadI32, kReadI32Len) ||
        !CodeIs(eject, kEject, kEjectLen) || !ReadCode(kRvaCaseIndex + kClientData - 8, &index, 1) ||
        !ReadCode(kRvaCaseTable + 4 * index, entry, sizeof(entry)) ||
        (uint32_t)sessionguards::Disp32(entry) != (uint32_t)dataCase) {
        Log("[ridercheck] not applied: the rider-state handler is not beta21g's. Nothing patched.");
        return;
    }
    g_eject = reinterpret_cast<EjectFn>(g_base + eject);
    g_riderKick = mode == Mode::Kick;
    g_riderOn.store(true);
    if (!HookHub(hub)) {
        g_riderOn.store(false);
        Log("[ridercheck] not applied: could not hook +0x%llX", (unsigned long long)hub);
        return;
    }
    Log("[ridercheck] on (beta21g, %s): every rider's position is checked for a step no bike could ride and "
        "a clock ahead of this server's%s (hook at +0x%llX)", ModeName(mode),
        g_riderKick ? "; 10 faults in 10 s removes the rider" : "", (unsigned long long)hub);
}

static void StartInputGuards() {
    using namespace inputguards;
    const uintptr_t hub = Located(ridercheck::kRvaHub);
    g_worldDataOn.store(true);
    // A hooked hub starts with MinHook's jump: ridercheck checked its bytes before that.
    if ((g_hubHooked || hookutil::CodeMatches(ridercheck::kRvaHub, ridercheck::kHub, ridercheck::kHubLen)) &&
        hookutil::CodeMatches(kRvaWorldData, kWorldData, kWorldDataLen) && HookHub(hub)) {
        Log("[input] on: a world-data message is checked against its channel's buffer before the game reads it");
    } else {
        g_worldDataOn.store(false);
        Log("[input] world-data check not applied: the message handler is not beta21g's or beta21f's");
    }

    if (hookutil::CodeMatches(kRvaConnless, kConnless, kConnlessLen) &&
        hookutil::CodeMatches(kRvaPeerAddr, kPeerAddr, kPeerAddrLen)) {
        g_peerAddr = reinterpret_cast<PeerAddrFn>(g_base + Located(kRvaPeerAddr));
        if (Hook(Located(kRvaConnless), reinterpret_cast<void*>(&GuardedConnless),
                 reinterpret_cast<void**>(&g_connlessOrig))) {
            Log("[input] on: at most %d connectionless packets a second per address (bursts of %d)",
                (int)SourceLimit::kPerSecond, (int)SourceLimit::kBurst);
            return;
        }
    }
    Log("[input] rate limit not applied: the connectionless handler is not beta21g's or beta21f's");
}

// ---- physics profile: proofs off the wire, and the gate on joining (physprofile.h) ------
using RecvFromFn = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
using EventFn    = int (*)(int code, int id, int a, int b);
static RecvFromFn g_recvFromOrig = nullptr;
static EventFn    g_eventOrig    = nullptr;
static const physprofile::Profile* g_physProfile = nullptr;
static bool       g_physRequire  = false;
static std::atomic<unsigned long long> g_physProofs{0}, g_physBad{0};

// The game's receive. A proof datagram is ours: it is checked and the game is handed the next
// datagram instead, so the game never parses one.
static int WSAAPI PhysRecvFrom(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    for (;;) {
        const int n = g_recvFromOrig(s, buf, len, flags, from, fromlen);
        std::string nonce, proof;
        if (n <= 0 || !from || !physprofile::ParseAck(buf, (size_t)n, &nonce, &proof)) return n;
        bool ok, proven;
        {
            const std::string addr = physprofile::AddrKey(from);
            const uint64_t now = GetTickCount64();
            std::lock_guard<std::mutex> lk(g_physMutex);
            ok = g_physGate.Ack(addr, nonce, proof, *g_physProfile, now, g_physWeather);
            proven = g_physGate.Proven(addr, now);
        }
        // FrostMod sends each proof twice in case one is lost. The second finds its nonce used,
        // from an address that is proven, and is not a wrong one.
        if (ok) {
            if (g_physProofs.fetch_add(1) == 0)
                Log("[physics] ran: first proof of '%s' taken off the game socket", g_physProfile->name);
        } else if (!proven) {
            const unsigned long long k = g_physBad.fetch_add(1) + 1;
            if (ShouldLog(k))
                Log("[physics] a proof did not check: unknown or expired nonce, or '%s' not applied "
                    "(%llu so far)", g_physProfile->name, k);
        }
    }
}

static int PhysEvent(int code, int id, int a, int b) {
    if (code == physprofile::kEventLeft) {
        std::lock_guard<std::mutex> lk(g_physMutex);
        g_physRiders.erase(id);
    } else if (code == physprofile::kEventEntering) {
        const uint8_t* c = physprofile::ClientOf(reinterpret_cast<const uint8_t*>(g_base + physprofile::kRvaClients), id);
        const std::string addr = c ? physprofile::AddrKey(c + physprofile::kClientAddrAt) : "";
        bool proven;
        {
            std::lock_guard<std::mutex> lk(g_physMutex);
            proven = g_physGate.Proven(addr, GetTickCount64());
            if (proven || !g_physRequire) g_physRiders[id] = addr;
            else ++g_physRefused;
        }
        if (!proven && g_physRequire) {
            Log("[physics] client %d refused on joining: no proof of '%s' from their FrostMod "
                "(require_physics)", id, g_physProfile->name);
            return physprofile::kRefused;
        }
        Log("[physics] client %d joins: %s", id,
            proven ? "profile proven" : "no proof, on stock physics (require_physics is off)");
    }
    return g_eventOrig(code, id, a, b);
}

static void StartPhysics(const std::string& physics, bool require, const wetgrip::Weather& weather) {
    g_physProfile = physprofile::Find(physics);
    if (!g_physProfile) {
        Log("[physics] no profile declared; every rider runs stock physics%s",
            require ? " (require_physics has nothing to require)" : "");
        return;
    }
    if (strstr(g_physProfile->fixes, "wetgrip=")) {
        g_physWeather = wetgrip::Declared(weather);
        Log("[physics] declared track: %s", g_physWeather.c_str());
    }
    g_physRequire = require;
    void* recv = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("ws2_32.dll"), "recvfrom"));
    if (!recv || MH_CreateHook(recv, reinterpret_cast<void*>(&PhysRecvFrom), reinterpret_cast<void**>(&g_recvFromOrig)) != MH_OK ||
        MH_EnableHook(recv) != MH_OK) {
        Log("[physics] not applied: could not hook the game's receive. '%s' is declared but no proof "
            "can arrive and nobody is refused.", g_physProfile->name);
        return;
    }
    using namespace physprofile;
    const uintptr_t event = Located(kRvaEvent), lookup = Located(kRvaClientLookup);
    if (!CodeIs(event, kEvent, kEventLen) || !CodeIs(lookup, kLookup, kLookupLen) ||
        !Hook(event, reinterpret_cast<void*>(&PhysEvent), reinterpret_cast<void**>(&g_eventOrig))) {
        Log("[physics] gate not applied: the server's event code is not beta21g's. '%s' is declared "
            "and proofs are taken, but riders are not listed and nobody is refused.", g_physProfile->name);
        return;
    }
    g_physArmed.store(true);
    Log("[physics] on (beta21g): profile '%s'; a rider with no proof from their FrostMod %s (hook at +0x%llX)",
        g_physProfile->name, require ? "is refused on joining" : "rides on stock physics and is listed",
        (unsigned long long)event);
}

static void StartHooks() {
    Config c;
    { std::lock_guard<std::mutex> lk(g_cfgMutex); c = g_cfg; }
    if (!GameCodeReady()) return;
    StartSetupGuard(c.setupGuard);
    StartRejoinFix(c.rejoinFix);
    StartCrashGuards(c.crashGuards);
    StartFairSend(c.fairSend, c.fairSendTicks);
    StartRiderCheck(c.riderCheck);
    StartInputGuards();
    StartPhysics(c.physics, c.requirePhysics, c.weather);
}

#else
static void StartHooks() {}   // the standalone exe is not inside a game
#endif

void FrostServerInit() {
    InitPaths();
    Log("=============== FrostServer %s starting ===============", FROSTMOD_VERSION);
    {
        // Servers started together from one folder share frostserver.yaml: one writes it at a time.
        std::string name = "Local\\FrostServerConfig-";
        for (const char* p = g_configPath; *p; ++p) name += (*p == '\\') ? '/' : (char)tolower((unsigned char)*p);
        HANDLE m = CreateMutexA(nullptr, FALSE, name.c_str());
        if (m) WaitForSingleObject(m, 10000);
        ensureConfig();
        LoadConfig();
        if (m) { ReleaseMutex(m); CloseHandle(m); }
    }
    LoadProtection();
    StartHttpServer();
    StartHooks();
    // fair_send counts thirty times a second; its lifetime total is saved once a minute.
    std::thread([] {
        for (;;) { std::this_thread::sleep_for(std::chrono::seconds(60)); SaveProtection(); }
    }).detach();
}

} // namespace

#ifdef FROSTSERVER_SHIM
// dinput8.dll (setupfix.cpp) runs this on its own thread in a -dedicated mxbikes.exe: the stock
// dedicated server never loads plugins, so this is how all of FrostServer gets in.
void FrostServerShimMain(HMODULE self, int gamePort) {
    g_selfModule = self;
    g_gamePort = gamePort;
    FrostServerInit();
}
#elif !defined(FROSTSERVER_EXE)
// ===========================================================================
// PiBoSo plugin exports (loaded by the MX Bikes game; a dedicated server never loads them).
// Identity values must match this game build: "mxbikes", data 8, interface 9
// (same as frostmod.dll). We only use RaceEvent (current track) + RaceDeinit.
// ===========================================================================

// PiBoSo SPluginsRaceEvent_t (verbatim from mxb_example.c): the running track.
struct SPluginsRaceEvent_t {
    int   m_iType;               // session type
    char  m_szName[100];         // event name
    char  m_szTrackName[100];    // track name  <-- what we expose
    float m_fTrackLength;
};

extern "C" {

__declspec(dllexport) char* GetModID() { static char id[] = "mxbikes"; return id; }
__declspec(dllexport) int   GetModDataVersion()   { return 8; }
__declspec(dllexport) int   GetInterfaceVersion() { return 9; }

__declspec(dllexport) int Startup(char* /*_szSavePath*/) {
    FrostServerInit();
    return 3;   // telemetry rate (unused, must be valid to stay loaded)
}

__declspec(dllexport) void Shutdown() {
    Log("[plugin] Shutdown() requested by game.");
    StopHttpServer();
}

// Called when a race/session on a track begins. _pData is a SPluginsRaceEvent_t;
// the running track is m_szTrackName (+0x68), confirmed against the decompiled
// server plugin loader (resolver 0x14012A4F0; forwarder in the server module at
// 0x14028FF81; the -dedicated flag 0x565E64 gates only startup, not this path).
__declspec(dllexport) void RaceEvent(void* _pData, int _iDataSize) {
    SPluginsRaceEvent_t e = {};
    if (_pData && _iDataSize > 0) {
        int n = _iDataSize < (int)sizeof(e) ? _iDataSize : (int)sizeof(e);
        memcpy(&e, _pData, (size_t)n);
    }
    e.m_szName[sizeof(e.m_szName) - 1]           = 0;   // ensure NUL-terminated
    e.m_szTrackName[sizeof(e.m_szTrackName) - 1] = 0;
    SetCurrentTrack(e.m_szTrackName);
    AnnounceSession(e.m_szTrackName);
    Log("[race] RaceEvent size=%d type=%d  track='%s'  event='%s'",
        _iDataSize, e.m_iType, e.m_szTrackName, e.m_szName);
    LogAsciiRuns("[race.raw]", _pData, _iDataSize);   // probe: verify field layout
}

// Called when the race/session ends - no track running.
__declspec(dllexport) void RaceDeinit() {
    ClearCurrentTrack();
    Log("[race] RaceDeinit - no current track.");
}

// --- probe callbacks --------------------------------------------------------
// Implemented so the FIRST dedicated-server run tells us empirically which
// callbacks fire (proving the runtime vtable fan-out to plugins that static
// analysis couldn't isolate) and where each carries the track name. They only
// log; the authoritative track source stays RaceEvent's m_szTrackName. Once the
// log confirms the picture on a real server, these can be trimmed.
__declspec(dllexport) void EventInit(void* _pData, int _iDataSize) {
    Log("[race] EventInit size=%d", _iDataSize);
    LogAsciiRuns("[event.raw]", _pData, _iDataSize);
}
__declspec(dllexport) void EventDeinit() { Log("[race] EventDeinit"); }
__declspec(dllexport) void RaceSession(void* _pData, int _iDataSize) {
    Log("[race] RaceSession size=%d", _iDataSize);
    LogAsciiRuns("[session.raw]", _pData, _iDataSize);
}
__declspec(dllexport) void RaceAddEntry(void* _pData, int _iDataSize) {
    Log("[race] RaceAddEntry size=%d", _iDataSize);
    LogAsciiRuns("[entry.raw]", _pData, _iDataSize);
}

} // extern "C"

// Capture our own module handle so we resolve the log/config next to the .dlo.
BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_selfModule = hInst;
        DisableThreadLibraryCalls(hInst);
    }
    // No teardown in DLL_PROCESS_DETACH: at process exit the server thread is
    // already gone, and touching the loader lock / winsock here is unsafe. The
    // game's Shutdown() export is the graceful stop path.
    return TRUE;
}

#else // FROSTSERVER_EXE
// ===========================================================================
// Standalone frostserver.exe - serve the API with no game attached, for
// testing the client / MXB App flow. Optionally seed a "current" track.
//   frostserver.exe --track "Red Bud 2024"
// ===========================================================================
int main(int argc, char** argv) {
    std::string seedTrack;
    for (int i = 1; i < argc; ++i) {
        if ((_stricmp(argv[i], "--track") == 0 || _stricmp(argv[i], "-t") == 0) && i + 1 < argc)
            seedTrack = argv[++i];
    }
    FrostServerInit();
    if (!seedTrack.empty()) {
        SetCurrentTrack(seedTrack);
        Log("[exe] seeded current track: '%s'", seedTrack.c_str());
    }
    Log("[exe] running. Press Ctrl+C to stop.");
    for (;;) Sleep(1000);   // serve until killed
}
#endif
