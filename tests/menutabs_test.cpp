// The menu's pill row (src/menutabs.h): the boxes Tick's mouse hit-test reads are the ones
// both renderers draw. Pure, so CI runs it.

#include "../src/menutabs.h"

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n  (%s)\n", #cond);                                   \
        }                                                                       \
    } while (0)

using namespace frostmod::menutabs;

int main() {
    // Each pill's centre picks that pill; the gap between two picks none.
    for (int i = 0; i < kTabs; ++i) {
        const Box b = Pill(i);
        CHECK(PillAt((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2) == i, "centre of pill %d", i);
        if (i + 1 < kTabs) CHECK(PillAt((b.x1 + Pill(i + 1).x0) / 2, b.y0 + 1) == -1, "gap after pill %d", i);
    }
    // The pills fill the panel's inner width, left pad to right pad, all the same width.
    CHECK(Pill(0).x0 == Panel(kMaxRows).x0 + kPad, "first pill at the left pad");
    CHECK(Pill(kTabs - 1).x1 > Panel(kMaxRows).x1 - kPad - 0.01f && Pill(kTabs - 1).x1 < Panel(kMaxRows).x1 - kPad + 0.01f,
          "last pill ends at the right pad");

    // Rows: only the open tab's rows answer, and never on the pills or below the last row.
    const Box r0 = Row(0), r2 = Row(2);
    CHECK(RowAt(r0.x0 + 40, (r0.y0 + r0.y1) / 2, 4) == 0, "first row");
    CHECK(RowAt(r2.x0 + 40, (r2.y0 + r2.y1) / 2, 4) == 2, "third row");
    CHECK(RowAt(r2.x0 + 40, (r2.y0 + r2.y1) / 2, 2) == -1, "a tab with two rows has no third");
    CHECK(RowAt(r0.x0 + 40, (Pill(0).y0 + Pill(0).y1) / 2, kMaxRows) == -1, "a pill is not a row");

    // The panel ends under the open tab's last row: no empty band on a short tab.
    for (int n = 1; n <= kMaxRows; ++n) {
        CHECK(Row(n - 1).y1 <= Footer(n).y0, "%d rows end above the footer", n);
        CHECK(Footer(n).y0 - Row(n - 1).y1 < kRowH / 2, "%d rows: the footer follows the last row", n);
        CHECK(Footer(n).y1 <= Panel(n).y1, "%d rows: footer inside the panel", n);
    }
    CHECK(Panel(4).y1 < Panel(6).y1, "a four-row tab is shorter than a six-row one");
    CHECK(Pill(0).y0 >= Header().y1, "pills under the title");

    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("menutabs: ok\n");
    return 0;
}
