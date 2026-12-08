#include "../src/nvthread.h"
#include <cstdio>

static int failures;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

int main() {
    using namespace frostmod::nvthread;
    Cfg c;
    CHECK(c.mode == 1);
    CHECK(ParseCfgLine("nvthreadopt=0\n", c) && c.mode == 0);
    CHECK(ParseCfgLine("  nvthreadopt = 1\r\n", c) && c.mode == 1);
    CHECK(ParseCfgLine("nvthreadopt=2", c) && c.mode == 1);
    CHECK(ParseCfgLine("nvthreadopt=junk", c) && c.mode == 1);
    CHECK(!ParseCfgLine("threadopt=0", c));
    CHECK(!ParseCfgLine(nullptr, c));

    CHECK(Decide(1, {}, {}) == Action::CreateOn);
    CHECK(Decide(1, {true, true, 1}, {}) == Action::None);
    CHECK(Decide(1, {true, false, 0}, {}) == Action::SetOnRememberAbsent);
    CHECK(Decide(1, {true, true, 0}, {}) == Action::SetOnRememberValue);
    CHECK(Decide(1, {true, true, 2}, {}) == Action::SetOnRememberValue);
    CHECK(Decide(1, {true, true, 2}, {StateKind::ChangedValue, 0}) == Action::SetOnPreserve);
    CHECK(Decide(1, {true, false, 0}, {StateKind::ChangedAbsent, 0}) == Action::SetOnPreserve);
    CHECK(Decide(1, {}, {StateKind::ChangedValue, 0}) == Action::SkipMissingOriginal);
    CHECK(Decide(0, {}, {}) == Action::None);
    CHECK(Decide(0, {}, {StateKind::Created, 0}) == Action::DeleteCreated);
    CHECK(Decide(0, {true, true, 1}, {StateKind::ChangedAbsent, 0}) == Action::RestoreAuto);
    CHECK(Decide(0, {true, true, 1}, {StateKind::ChangedValue, 2}) == Action::RestoreValue);
    std::printf("nvthread: %s\n", failures ? "FAILED" : "all tests passed");
    return failures ? 1 : 0;
}
