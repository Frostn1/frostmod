// spectra_hub.h - copied from Frostn1/spectra src/spectra_menu/hub.h (keep in step): lets another plugin (Animate, Tellus, Game integration) put its menu in Spectra's F11 window as a tab,
// so there is one window and one key. Copy this header into that plugin.
//
//   auto add = (SpectraMenuAddTabFn)GetProcAddress(GetModuleHandleA("spectra_menu.dlo"), "SpectraMenuAddTab");
//   if (add && add(IMGUI_VERSION_NUM, "Animate", &DrawAnimateTab)) { /* don't open a panel of your own */ }
//
// The callback runs on the render thread inside the tab's area, with Spectra's ImGui context. Build against the same
// Dear ImGui release (third_party/imgui) and start the callback with
//   ImGui::SetAllocatorFunctions(host->alloc, host->free, host->alloc_user);
//   ImGui::SetCurrentContext((ImGuiContext*)host->context);
#pragma once
#include <cstddef>

struct SpectraMenuHost {
    void* context;                          // ImGuiContext*
    void* (*alloc)(size_t size, void* user);
    void (*free)(void* ptr, void* user);
    void* alloc_user;
    float scale;                            // UI scale (window height / 1080)
};

using SpectraMenuDrawTab = void (*)(const SpectraMenuHost* host);
// Returns 0 when the ImGui version differs (keep your own panel then) or the name is taken.
using SpectraMenuAddTabFn = int (*)(int imgui_version, const char* name, SpectraMenuDrawTab draw);
