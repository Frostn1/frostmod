#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace fixesguard {

enum class StandDownReason {
    None,
    FullPluginFile,
    FullPluginMutex,
    FullPluginModule,
};

struct StandDownDecision {
    bool install;
    StandDownReason reason;
    const char* message;
};

// The plugins that carry every guard already: MXB App's copy of FrostMod, and the game
// integration on its own (src/standalone.h). Both load after frostmod_fixes.dlo can have
// started, so finding the file is what keeps two copies of a guard off the same function.
inline constexpr std::array<const char*, 2> kFullPluginFiles{{"frostmod.dlo", "gi.dlo"}};

constexpr StandDownDecision DecideDoubleLoad(bool full_plugin_file_exists,
                                              bool frostmod_mutex_exists,
                                              bool frostmod_module_loaded) {
    if (full_plugin_file_exists)
        return {false, StandDownReason::FullPluginFile,
                "full FrostMod is installed (plugins\\frostmod.dlo or plugins\\gi.dlo); it "
                "already has every guard, so FrostMod Fixes stays off. Remove one of them."};
    if (frostmod_mutex_exists)
        return {false, StandDownReason::FullPluginMutex,
                "full FrostMod is already active in this process; it already has every "
                "guard, so FrostMod Fixes stays off. Remove one of them."};
    if (frostmod_module_loaded)
        return {false, StandDownReason::FullPluginModule,
                "a frostmod.dll/frostmod.dlo/gi.dlo module is loaded; it already has every guard, "
                "so FrostMod Fixes stays off. Remove one of them."};
    return {true, StandDownReason::None, ""};
}

enum class Guard {
    Map,
    Terrain,
    Ghs,
    Trainer,
};

struct Overlap {
    Guard guard;
    const char* guard_name;
    const char* mxbfix_key;
};

// The shock guard is not here: MXBFix has a suspension-nan-guard in its source but does not
// run it (0.1.8 lists six fixes and that one isn't among them), so leaving the crash to it
// would leave the crash to nobody.
inline constexpr std::array<Overlap, 4> kOverlaps{{
    {Guard::Map,     "mapguard",     "gate-vertex-pointer"},
    {Guard::Terrain, "terrainguard", "ground-nan-guard"},
    {Guard::Ghs,     "ghsguard",     "trainer-cleanup-reset"},
    {Guard::Trainer, "trainerguard", "trainer-series-lookup"},
}};

constexpr const Overlap* FindOverlap(Guard guard) {
    for (const auto& overlap : kOverlaps)
        if (overlap.guard == guard) return &overlap;
    return nullptr;
}

// The game build MXBFix's code fixes are written for: beta21e, by the exe's TimeDateStamp. On
// any other build each of them checks the stamp and installs nothing (MXBFix 0.1.8, the newest
// when this was written).
inline constexpr uint32_t kMxbfixGameBuild = 0x6A21833D;

constexpr bool MxbfixRunsOn(uint32_t game_build) { return game_build == kMxbfixGameBuild; }

// Leave a crash to MXBFix only when MXBFix is really fixing it: it is installed, its fix is on
// (a missing [fixes] key is on) and it was written for this game build. If a later MXBFix covers
// a newer build both fixes run, which is safe: they patch different bytes, and each side checks
// the bytes it expects before it writes.
constexpr bool UseFrostModGuard(Guard guard, bool mxbfix_present, int mxbfix_ini_value,
                                uint32_t game_build) {
    return !FindOverlap(guard) || !mxbfix_present || mxbfix_ini_value == 0 ||
           !MxbfixRunsOn(game_build);
}

}  // namespace fixesguard
