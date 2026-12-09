#pragma once
// The menu's layout (the menu key, F8 by default): a row of pills, one per tab, over the rows of
// the open tab. Both renderers place from here (the GL path in the game's menus, Draw() on track)
// and Tick's mouse hit-test reads the same boxes, so a click lands where the pill is drawn.
// Units: design pixels of a 1080-high screen, top-left origin, before the overlay size.
// Pure, so CI runs it (tests/menutabs_test.cpp).

namespace frostmod::menutabs {

struct Box {
    float x0, y0, x1, y1;
    bool Has(float x, float y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
};

constexpr int kTabs = 3;
inline const char* const kTabNames[kTabs] = {"Mods", "Bike", "Overlay"};

constexpr int   kMaxRows = 6;     // the fullest tab; the panel ends under the open tab's last row
constexpr float kFont = 15;       // the one text size, in design pixels
constexpr float kX = 16, kY = 16, kW = 440, kPad = 16;
constexpr float kHeadH = 24, kPillH = 30, kPillGap = 8, kSepGap = 12, kRowH = 34, kFootH = 26;

constexpr float kPillTop = kY + kPad + kHeadH + 8;
constexpr float kRowsTop = kPillTop + kPillH + kSepGap + 6;
inline float FootTop(int rows) { return kRowsTop + rows * kRowH + 6; }

inline Box Panel(int rows) { return {kX, kY, kX + kW, FootTop(rows) + kFootH + kPad - 6}; }
inline Box Header() { return {kX + kPad, kY + kPad, kX + kW - kPad, kY + kPad + kHeadH}; }
inline float SepY() { return kPillTop + kPillH + kSepGap; }

inline Box Pill(int i) {
    const float w = (kW - 2 * kPad - (kTabs - 1) * kPillGap) / kTabs;
    const float x0 = kX + kPad + i * (w + kPillGap);
    return {x0, kPillTop, x0 + w, kPillTop + kPillH};
}

inline Box Row(int r) {
    const float y0 = kRowsTop + r * kRowH;
    return {kX + kPad - 8, y0, kX + kW - kPad + 8, y0 + kRowH};
}

inline Box Footer(int rows) { return {kX + kPad, FootTop(rows), kX + kW - kPad, FootTop(rows) + kFootH}; }

// The pill under (x, y), or -1.
inline int PillAt(float x, float y) {
    for (int i = 0; i < kTabs; ++i)
        if (Pill(i).Has(x, y)) return i;
    return -1;
}

// The row under (x, y) when the open tab has `rows` rows, or -1.
inline int RowAt(float x, float y, int rows) {
    for (int r = 0; r < rows && r < kMaxRows; ++r)
        if (Row(r).Has(x, y)) return r;
    return -1;
}

}  // namespace frostmod::menutabs
