#pragma once

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cwchar>
#endif

namespace frostmod::nvthread {

struct Cfg { int mode = 1; };

inline bool ParseCfgLine(const char* line, Cfg& cfg) {
    if (!line) return false;
    while (*line == ' ' || *line == '\t') ++line;
    if (std::strncmp(line, "nvthreadopt", 11) != 0) return false;
    line += 11;
    while (*line == ' ' || *line == '\t') ++line;
    if (*line++ != '=') return false;
    while (*line == ' ' || *line == '\t') ++line;
    if ((*line == '0' || *line == '1') &&
        (line[1] == 0 || line[1] == '\r' || line[1] == '\n' || line[1] == ' ' || line[1] == '\t'))
        cfg.mode = *line - '0';
    return true; // it is our key; an invalid value deliberately leaves the old value alone
}

inline void WriteCfg(FILE* f, const Cfg& cfg) {
    if (f) std::fprintf(f, "nvthreadopt=%d\n", cfg.mode == 0 ? 0 : 1);
}

enum class StateKind { None, ChangedAbsent, ChangedValue, Created };
struct State { StateKind kind = StateKind::None; unsigned previous = 0; };
struct Current { bool application = false; bool setting = false; unsigned value = 0; };
enum class Action { None, SkipMissingOriginal, SetOnRememberAbsent, SetOnRememberValue, SetOnPreserve, CreateOn,
                    RestoreValue, RestoreAuto, DeleteCreated };

// Pure policy used by the live NVAPI half and by tests. `state` is what FrostMod recorded
// on the earlier enable, not an inference from the current driver profile.
inline Action Decide(int mode, Current cur, State state) {
    if (mode != 0) {
        if (!cur.application)
            return state.kind == StateKind::ChangedAbsent || state.kind == StateKind::ChangedValue
                       ? Action::SkipMissingOriginal : Action::CreateOn;
        if (cur.setting && cur.value == 1) return Action::None;
        if (state.kind != StateKind::None) return Action::SetOnPreserve;
        return cur.setting ? Action::SetOnRememberValue : Action::SetOnRememberAbsent;
    }
    if (state.kind == StateKind::Created) return Action::DeleteCreated;
    if (state.kind == StateKind::ChangedValue) return Action::RestoreValue;
    if (state.kind == StateKind::ChangedAbsent) return Action::RestoreAuto;
    return Action::None;
}

enum class Result { Unchanged, Changed, Skipped, Error };
using LogFn = void (*)(const char*, ...);

#ifdef _WIN32
namespace detail {
using U32 = unsigned int;
using Handle = void*;
using Query = void* (__cdecl*)(U32);
struct UString { wchar_t s[2048]; };
struct Profile { U32 version; UString name; U32 gpu, predefined, applications, settings; };
struct App { U32 version, predefined; UString app, friendly, launcher; };
struct Setting {
    U32 version; UString name; U32 id, type, location, currentPredefined, predefinedValid;
    unsigned char predefinedValue[4100], currentValue[4100];
};
inline constexpr U32 kThreadControl = 0x20C1221E;
inline U32 Version(size_t n) { return static_cast<U32>(n) | (1u << 16); }
template<class T> inline T Fn(Query q, U32 id) { return reinterpret_cast<T>(q(id)); }

inline State ReadState(const char* path) {
    State s;
    FILE* f = nullptr;
    if (!path || fopen_s(&f, path, "r") || !f) return s;
    char word[32] = {}; unsigned v = 0;
#ifdef _MSC_VER
    const int n = fscanf_s(f, "%31s %u", word, static_cast<unsigned>(sizeof(word)), &v);
#else
    const int n = std::fscanf(f, "%31s %u", word, &v);
#endif
    std::fclose(f);
    if (!std::strcmp(word, "created")) s.kind = StateKind::Created;
    else if (!std::strcmp(word, "absent")) s.kind = StateKind::ChangedAbsent;
    else if (!std::strcmp(word, "value") && n == 2) s.kind = StateKind::ChangedValue, s.previous = v;
    return s;
}
inline bool WriteState(const char* path, State s) {
    FILE* f = nullptr;
    if (!path || fopen_s(&f, path, "w") || !f) return false;
    if (s.kind == StateKind::Created) std::fputs("created\n", f);
    else if (s.kind == StateKind::ChangedAbsent) std::fputs("absent\n", f);
    else std::fprintf(f, "value %u\n", s.previous);
    return std::fclose(f) == 0;
}
inline const char* ValueName(bool present, U32 v) {
    if (!present || v == 0) return "auto";
    if (v == 1) return "on";
    if (v == 2) return "off";
    return "custom";
}
} // namespace detail

inline Result Apply(const Cfg& cfg, const char* exeName, const char* statePath, LogFn log) {
    using namespace detail;
    if (!log) return Result::Error;
    HMODULE dll = LoadLibraryW(L"nvapi64.dll");
    if (!dll) { log("[nvthread] nvapi64.dll not present - skipped"); return Result::Skipped; }
    Query q = nullptr;
    const FARPROC queryProc = GetProcAddress(dll, "nvapi_QueryInterface");
    static_assert(sizeof(q) == sizeof(queryProc));
    std::memcpy(&q, &queryProc, sizeof(q));
    if (!q) { log("[nvthread] nvapi_QueryInterface missing - skipped"); FreeLibrary(dll); return Result::Skipped; }

    auto init = Fn<int(__cdecl*)()>(q, 0x0150E828);
    auto createSession = Fn<int(__cdecl*)(Handle*)>(q, 0x0694D52E);
    auto load = Fn<int(__cdecl*)(Handle)>(q, 0x375DBD6B);
    auto save = Fn<int(__cdecl*)(Handle)>(q, 0xFCBC7E14);
    auto destroy = Fn<int(__cdecl*)(Handle)>(q, 0xDAD9CFF8);
    auto findApp = Fn<int(__cdecl*)(Handle,const wchar_t*,Handle*,App*)>(q, 0xEEE566B2);
    auto createProfile = Fn<int(__cdecl*)(Handle,Profile*,Handle*)>(q, 0xCC176068);
    auto createApp = Fn<int(__cdecl*)(Handle,Handle,App*)>(q, 0x4347A9DE);
    auto setSetting = Fn<int(__cdecl*)(Handle,Handle,Setting*)>(q, 0x577DD202);
    auto getSetting = Fn<int(__cdecl*)(Handle,Handle,U32,Setting*)>(q, 0x73BF8338);
    auto findProfile = Fn<int(__cdecl*)(Handle,const wchar_t*,Handle*)>(q, 0x7E4A9A0B);
    auto deleteProfile = Fn<int(__cdecl*)(Handle,Handle)>(q, 0x17093206);
    if (!init || !createSession || !load || !save || !destroy || !findApp || !createProfile ||
        !createApp || !setSetting || !getSetting || !findProfile || !deleteProfile) {
        log("[nvthread] this NVIDIA driver is missing a required DRS API - skipped");
        FreeLibrary(dll); return Result::Skipped;
    }
    Handle session = nullptr;
    if (init() != 0 || createSession(&session) != 0 || !session) {
        log("[nvthread] could not initialize NVIDIA DRS - skipped"); FreeLibrary(dll); return Result::Error;
    }
    Result result = Result::Error;
    if (load(session) != 0) {
        log("[nvthread] could not load NVIDIA profiles - skipped");
        destroy(session); FreeLibrary(dll); return Result::Error;
    }

    wchar_t exe[512] = {};
    if (!exeName || !MultiByteToWideChar(CP_UTF8, 0, exeName, -1, exe, 512)) {
        log("[nvthread] executable name is invalid - skipped");
        destroy(session); FreeLibrary(dll); return Result::Error;
    }
    Handle profile = nullptr;
    App app{}; app.version = Version(sizeof(app));
    const bool found = findApp(session, exe, &profile, &app) == 0 && profile;
    Setting old{}; old.version = Version(sizeof(old));
    const bool hasSetting = found && getSetting(session, profile, kThreadControl, &old) == 0;
    const U32 oldValue = hasSetting ? *reinterpret_cast<U32*>(old.currentValue) : 0;
    const State state = ReadState(statePath);
    const Action action = Decide(cfg.mode, {found, hasSetting, oldValue}, state);
    if (action == Action::SkipMissingOriginal) {
        log("[nvthread] original profile for %s is gone - leaving driver settings alone", exeName);
        result = Result::Skipped; goto done;
    }
    if (action == Action::None) {
        log(cfg.mode ? "[nvthread] on already for %s - no change" : "[nvthread] off and no FrostMod change is recorded - no change", exeName);
        result = Result::Unchanged; goto done;
    }

    if (action == Action::CreateOn) {
        wchar_t profileName[2048] = L"FrostMod - ";
        wcsncat_s(profileName, exe, _TRUNCATE);
        if (findProfile(session, profileName, &profile) == 0) {
            log("[nvthread] profile name '%ls' already exists but does not contain %s - skipped", profileName, exeName);
            result = Result::Skipped; goto done;
        }
        Profile p{}; p.version = Version(sizeof(p)); wcscpy_s(p.name.s, profileName);
        if (createProfile(session, &p, &profile) != 0) { log("[nvthread] could not create the per-exe profile"); goto done; }
        App a{}; a.version = Version(sizeof(a)); wcscpy_s(a.app.s, exe);
        if (createApp(session, profile, &a) != 0) { log("[nvthread] could not add %s to its new profile", exeName); goto done; }
        if (!WriteState(statePath, {StateKind::Created, 0})) { log("[nvthread] could not record reversible state - no driver change made"); goto done; }
    } else if (action == Action::SetOnRememberAbsent || action == Action::SetOnRememberValue) {
        State remember{action == Action::SetOnRememberAbsent ? StateKind::ChangedAbsent : StateKind::ChangedValue, oldValue};
        if (!WriteState(statePath, remember)) { log("[nvthread] could not record reversible state - no driver change made"); goto done; }
    } else if (action == Action::DeleteCreated) {
        wchar_t profileName[2048] = L"FrostMod - "; wcsncat_s(profileName, exe, _TRUNCATE);
        if (findProfile(session, profileName, &profile) == 0 && deleteProfile(session, profile) != 0) {
            log("[nvthread] could not delete FrostMod's profile"); goto done;
        }
        if (save(session) != 0) { log("[nvthread] could not save the restored profiles"); goto done; }
        DeleteFileA(statePath); log("[nvthread] off: removed FrostMod profile for %s - takes effect next start", exeName);
        result = Result::Changed; goto done;
    } else {
        if (!found) { log("[nvthread] original profile for %s is gone - leaving driver settings alone", exeName); result = Result::Skipped; goto done; }
    }

    {
        Setting setting{}; setting.version = Version(sizeof(setting)); setting.id = kThreadControl; setting.type = 0;
        U32 value = 1;
        if (action == Action::RestoreValue) value = state.previous;
        else if (action == Action::RestoreAuto) value = 0;
        *reinterpret_cast<U32*>(setting.currentValue) = value;
        if (setSetting(session, profile, &setting) != 0 || save(session) != 0) {
            if (cfg.mode) DeleteFileA(statePath);
            log("[nvthread] could not save OGL_THREAD_CONTROL for %s", exeName); goto done;
        }
        if (cfg.mode) log("[nvthread] set on for %s (was %s) - takes effect next start", exeName, ValueName(hasSetting, oldValue));
        else { DeleteFileA(statePath); log("[nvthread] off: restored %s for %s - takes effect next start", ValueName(true, value), exeName); }
        result = Result::Changed;
    }
done:
    destroy(session);
    FreeLibrary(dll);
    return result;
}
#else
inline Result Apply(const Cfg&, const char*, const char*, LogFn log) {
    if (log) log("[nvthread] NVIDIA DRS is only available on Windows - skipped");
    return Result::Skipped;
}
#endif

} // namespace frostmod::nvthread
