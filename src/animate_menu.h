// animate.dlo's in-game menu: the Spectra menu's look and input handling (Frostn1/spectra,
// src/spectra_menu/), drawn over the game from the wglSwapBuffers hook. What the panel holds is
// animate.cpp's (Panel there).
#pragma once

#include <windows.h>
#include <imgui.h>

#include <atomic>

namespace animate_menu {

constexpr int kKey = VK_HOME;   // free in the game's controls and clear of F7/F8/F9/F11 and the keys other mods take

extern std::atomic<bool> open;
extern ImFont* title;
extern ImFont* heading;

// Once a frame on the render thread, before the real swap: the first call sets ImGui up on the game's
// window. `panel` while the menu is open; `notice`, when there is one, with or without it.
using Drawn = void (*)(int width, int height, float scale);
void Frame(HDC dc, Drawn panel, Drawn notice);
void Shutdown();

// The pieces of the Spectra panel's look.
void Glass();                                       // the window's dark glass and spectrum rim
void LitRim(ImVec2 a, ImVec2 b, float rounding);    // a selected item's glass and spectrum rim
bool Switch(const char* id, bool* v);               // the round toggle
float ButtonWidth(const char* text, float scale);
bool Button(const char* text, bool main, float scale);   // a pill; the main one is white
void SmallName(const char* text, ImVec2 at, float width, bool lit, float scale);   // centred under a tile, cut with "..."
void Card(int width, float scale, const char* head, const char* text, bool bad);   // a notice, top right

}  // namespace animate_menu
