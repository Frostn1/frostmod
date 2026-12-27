// The game integration as a mod on its own: gi.dlo dropped into the game's plugins folder, with
// no MXB App and no injector.
//
// The binary is frostmod.dll under another name, the way frostmod_session.dlo is (session.h), so the
// mode is decided from the file name at load. MXB App keeps installing frostmod.dll as
// plugins\frostmod.dlo with frostmod.dir beside it, exactly as before; none of its names change.
//
// Pure, so tests/standalone_test.cpp can pin the rules without a game.
#pragma once

#include <string.h>

#include <string>

namespace frostmod::standalone {

constexpr char kPluginFileName[]      = "gi.dlo";
constexpr char kSettingsFileName[]    = "gi.ini";
constexpr char kFolderName[]          = "gi";   // plugins\gi\: the log, filter rules and data
constexpr char kLogFileName[]         = "gi.log";
constexpr char kFilterFileName[]      = "serverfilter.yaml";  // the server filter's rules
constexpr char kAppPluginFileName[]   = "frostmod.dlo";       // what MXB App installs
constexpr char kAppPointerFileName[]  = "frostmod.dir";       // and what it writes beside it
constexpr char kAppSettingsFileName[] = "frostmod_radar.cfg"; // the settings file the app edits

enum class Mode {
    App,         // frostmod.dll / frostmod.dlo, or gi.dlo pointed at MXB App's folder: as before
    Standalone,  // gi.dlo on its own
    StandDown,   // gi.dlo next to the app's frostmod.dlo: the app's copy runs, this one does nothing
};

// `name` is this module's file name; `beside(file)` says whether `file` is in the same folder.
// Beside the app's own copy, gi.dlo always gives way, whichever of the two the game loads
// first: that copy is the one the app keeps up to date.
template <class Beside>
Mode Decide(const char* name, Beside beside) {
    if (_stricmp(name, kPluginFileName) != 0) return Mode::App;
    if (beside(kAppPluginFileName)) return Mode::StandDown;
    return beside(kAppPointerFileName) ? Mode::App : Mode::Standalone;
}

// The settings file this copy writes, and the one it reads while that does not exist yet: the
// other mode's, so a rider who moves from the download to MXB App keeps their settings, and a
// rider who had frostmod.dlo hand-installed keeps theirs in gi.dlo. Both folders end in '\'.
struct SettingsFiles { std::string write, fallback; };
inline SettingsFiles Settings(bool standalone, const std::string& pluginDir, const std::string& baseDir) {
    if (standalone) return {pluginDir + kSettingsFileName, pluginDir + kAppSettingsFileName};
    return {baseDir + kAppSettingsFileName, pluginDir + kSettingsFileName};
}

}  // namespace frostmod::standalone
