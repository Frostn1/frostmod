// What the Game Integration download (gi.dlo) has to carry, read from the sources: every crash
// guard the guards-only plugin installs, none of them left to MXBFix, and a release that really
// attaches the file under its own name.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>

#ifndef FROSTMOD_ROOT
#define FROSTMOD_ROOT "."
#endif

static int g_failures = 0;
static void Check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
}

static std::string Read(const std::string& rel) {
    std::ifstream f(std::string(FROSTMOD_ROOT) + "/" + rel, std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Check(!s.empty(), "could not read " + rel);
    return s;
}

int main() {
    const std::string full = Read("src/frostmod.cpp");
    const std::string fixes = Read("src/fixes.cpp");

    // Every guards::Install...() of the guards-only plugin, in gi.dlo too. The physics reset goes
    // in through frostmod.cpp's own sim-step hook, which nantrap shares.
    std::set<std::string> guards;
    const std::regex call("guards::(Install[A-Za-z0-9]+)\\(\\)");
    for (std::sregex_iterator it(fixes.begin(), fixes.end(), call), end; it != end; ++it)
        guards.insert((*it)[1]);
    Check(guards.size() >= 8, "found the guards-only plugin's installers");
    for (const auto& g : guards) {
        const std::string want = g == "InstallNanRecoverHook" ? "guards::NanRecoverInstall(" : "guards::" + g + "()";
        Check(full.find(want) != std::string::npos, "gi.dlo never calls " + want);
    }

    // MXBFix's fixes are off on any game build but the one they were written for, so gi.dlo never
    // stands aside for it.
    Check(full.find("mxbfix") == std::string::npos, "frostmod.cpp looks at MXBFix: a crash could be left to it");

    // The release: the zip is built from the signed file, and both uploads carry it.
    const std::string wf = Read(".github/workflows/release-build.yml");
    Check(wf.find("DestinationPath dist/GameIntegration.zip") != std::string::npos, "no step makes GameIntegration.zip");
    const size_t attach = wf.find("gh release upload $env:RELEASE_TAG"), mirror = wf.find("$assets = ");
    Check(attach != std::string::npos && mirror != std::string::npos && attach < mirror, "the two upload lists moved");
    if (attach != std::string::npos && mirror != std::string::npos && attach < mirror) {
        const std::string a = wf.substr(attach, wf.find("--clobber", attach) - attach);
        const std::string m = wf.substr(mirror, wf.find("ForEach-Object", mirror) - mirror);
        for (const char* f : {"gi.dlo", "GameIntegration.zip"}) {
            Check(a.find(f) != std::string::npos, std::string("the release does not attach ") + f);
            Check(m.find(f) != std::string::npos, std::string("the mirror does not get ") + f);
        }
    }

    // Its README calls it Game Integration and nothing else.
    const size_t pack = wf.find("Package GameIntegration.zip"), next = wf.find("- name:", pack + 1);
    if (pack != std::string::npos && next != std::string::npos) {
        const std::string step = wf.substr(pack, next - pack);
        const size_t r = step.find("$readme = @("), e = step.find("Set-Content", r);
        Check(r != std::string::npos && e != std::string::npos, "the zip has no README");
        if (r != std::string::npos && e != std::string::npos)
            Check(step.substr(r, e - r).find("FrostMod") == std::string::npos, "the README uses another name");
    }

    if (g_failures) { std::printf("gi_release: %d check(s) failed\n", g_failures); return 1; }
    std::printf("gi_release: all checks passed (%zu guard installers)\n", guards.size());
    return 0;
}
