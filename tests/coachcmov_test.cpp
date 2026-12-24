// Windows only: the built mxbcoach.dlo holds no float read through a pointer that a cmov took
// from a stack slot.
//
// Release MSVC (14.50, the windows-latest toolset, Rich build 36815) compiled
// coachgear::PhaseAt's `(std::max)(0.0f, (std::min)(1.0f, frac))` inside GearSample as
// `cmova rax, [rsp+68h]` / `mulss xmm0, [rax]`: it picks the address of the clamped value from
// a slot it never wrote an address to (an AirTracker{} temporary shares it). Every release from
// v0.53.0 to v0.65.0 had it, and it was mxbcoach.dlo+0x28F80 / +0x2B800 in crash reports. The
// source is legal C++, so only the machine code shows it: this test reads that.
//
// A cmov from the stack is normal for std::string (heap or inline buffer, then integer stores),
// so only a following SSE scalar load through the picked register counts.

#include <cstdio>
#include <regex>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: coachcmov_test <dumpbin.exe> <mxbcoach.dll>\n");
        return 2;
    }
    const std::string cmd = "\"\"" + std::string(argv[1]) + "\" /nologo /disasm \"" + argv[2] + "\"\"";
    FILE* p = _popen(cmd.c_str(), "r");
    if (!p) {
        std::printf("FAIL: can't run %s\n", cmd.c_str());
        return 1;
    }
    static const std::regex cmov(R"(cmov\w*\s+(r\w+),qword ptr \[rsp\+)");
    std::string prev_reg, prev_line;
    char        buf[512];
    long        lines = 0;
    int         hits  = 0;
    while (std::fgets(buf, sizeof(buf), p)) {
        ++lines;
        const std::string line = buf;
        if (!prev_reg.empty() && line.find("ss ") != std::string::npos &&
            line.find("dword ptr [" + prev_reg + "]") != std::string::npos) {
            std::printf("FAIL: float read through a cmov'd stack slot:\n%s%s", prev_line.c_str(), line.c_str());
            ++hits;
        }
        std::smatch m;
        prev_reg  = std::regex_search(line, m, cmov) ? m[1].str() : std::string();
        prev_line = line;
    }
    _pclose(p);
    if (lines < 1000) {
        std::printf("FAIL: dumpbin gave %ld lines, not a disassembly\n", lines);
        return 1;
    }
    if (!hits) std::printf("coachcmov: %ld lines, no float read through a cmov'd stack slot\n", lines);
    return hits ? 1 : 0;
}
