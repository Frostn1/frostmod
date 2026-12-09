// animate.dlo's in-game menu, drawn over the game from the wglSwapBuffers hook. Input is handled the way
// the Spectra menu does it (Frostn1/spectra, src/spectra_menu/); the look is Animate's own. What the menu
// holds is animate.cpp's (Panel there).
#pragma once

#include <windows.h>
#include <imgui.h>

#include <atomic>

namespace animate_menu {

constexpr int kKey = VK_HOME;   // free in the game's controls and clear of F7/F8/F9/F11 and the keys other mods take

extern std::atomic<bool> open;
extern ImFont* keyFont;   // keycaps and notes

// Once a frame on the render thread, before the real swap: the first call sets ImGui up on the game's window.
void Frame(HDC dc, void (*panel)(int width, int height, float scale));
void Shutdown();
void Close();

constexpr ImU32 kGreen = IM_COL32(52, 224, 122, 255);   // the rev-bar green: what is on, the face in use

bool Keycap(const char* id, const char* label, float height);   // a drawn key; true when clicked
bool Switch(const char* id, bool* v);                           // a pill toggle, green when on

}  // namespace animate_menu
