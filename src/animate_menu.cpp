#include "animate_menu.h"

#include <GL/gl.h>
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_win32.h>

#include <algorithm>
#include <cmath>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace animate_menu {

std::atomic<bool> open{false};
ImFont* keyFont = nullptr;

namespace {

HWND g_window = nullptr;
HHOOK g_hook = nullptr;
bool g_imgui = false, g_keyWas = false;
int g_cursorAdjust = 0;
float g_scale = 1;

using BindFn = void(APIENTRY*)(GLenum, GLuint);
BindFn p_bindFramebuffer = nullptr, p_bindBuffer = nullptr;

// Animate's own look (the /animate page): near-black glass, off-white ink, the rev-bar green for what is on.
void Style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 14; s.FrameRounding = 6; s.WindowBorderSize = 1; s.FrameBorderSize = 0;
    s.ItemSpacing = ImVec2(10, 6); s.FramePadding = ImVec2(6, 4); s.WindowPadding = ImVec2(16, 12);
    s.Colors[ImGuiCol_WindowBg] = ImVec4(0.024f, 0.024f, 0.027f, 0.88f);
    s.Colors[ImGuiCol_PopupBg] = ImVec4(0.024f, 0.024f, 0.027f, 0.95f);
    s.Colors[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.08f);
    s.Colors[ImGuiCol_Text] = ImVec4(0.953f, 0.953f, 0.945f, 1);
    s.Colors[ImGuiCol_TextDisabled] = ImVec4(0.64f, 0.64f, 0.63f, 1);
}

void Fonts(float scale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    const float px = 17 * scale;
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2212, 0x2212, 0};
    io.FontDefault = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", px, nullptr, ranges);
    keyFont = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 26 * scale, nullptr, ranges);
    if (!io.FontDefault) io.FontDefault = io.Fonts->AddFontDefault();
    if (!keyFont) keyFont = io.FontDefault;
    if (g_imgui) ImGui_ImplOpenGL3_DestroyFontsTexture();   // NewFrame re-uploads it inside Draw
    g_scale = scale;
}

void Cursor(bool show) {
    if (show && !g_cursorAdjust) {
        do { ++g_cursorAdjust; } while (ShowCursor(TRUE) < 0);
    } else if (!show) {
        while (g_cursorAdjust-- > 0) ShowCursor(FALSE);
        g_cursorAdjust = 0;
    }
}

void Toggle() {
    open = !open;
    Cursor(open);
}

// Kept from the game while the menu is open. Function keys go on: they open the other products' menus (Spectra's
// F11), which are hooked the same way and would never see them. A click off the strip goes on to those menus too.
bool Swallow(UINT msg, WPARAM wp) {
    if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) return ImGui::GetIO().WantCaptureMouse;
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) return !(wp >= VK_F1 && wp <= VK_F24);
    return msg == WM_INPUT;
}

// A message hook, not a window subclass: FrostMod subclasses the same window for its screen and
// restores its own original on the way out, which would drop a subclass of ours. Input reaches
// the game as posted messages, so nulling them here keeps them from the ride.
LRESULT CALLBACK MessageHook(int code, WPARAM remove, LPARAM lp) {
    MSG* m = reinterpret_cast<MSG*>(lp);
    if (code == HC_ACTION && remove == PM_REMOVE && m->hwnd == g_window) {
        const UINT msg = m->message;
        const WPARAM wp = m->wParam;
        if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && (int)wp == kKey && !(m->lParam & (1LL << 30)) && !g_keyWas) g_keyWas = true, Toggle();
        if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && (int)wp == kKey) g_keyWas = false;
        if (open) {
            ImGui_ImplWin32_WndProcHandler(m->hwnd, msg, wp, m->lParam);
            if (Swallow(msg, wp)) m->message = WM_NULL;
        }
    }
    return CallNextHookEx(nullptr, code, remove, lp);
}

void Init(HWND hwnd, int height) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    Style();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplOpenGL3_Init("#version 130");
    g_imgui = true;
    Fonts(std::clamp(height / 1080.0f, 0.9f, 2.0f));
    g_hook = SetWindowsHookExW(WH_GETMESSAGE, &MessageHook, nullptr, GetWindowThreadProcessId(hwnd, nullptr));
    p_bindFramebuffer = reinterpret_cast<BindFn>(wglGetProcAddress("glBindFramebuffer"));
    if (!p_bindFramebuffer) p_bindFramebuffer = reinterpret_cast<BindFn>(wglGetProcAddress("glBindFramebufferEXT"));
    p_bindBuffer = reinterpret_cast<BindFn>(wglGetProcAddress("glBindBuffer"));
}

void Draw(int width, int height, void (*panel)(int, int, float)) {
    constexpr GLenum kDrawFramebuffer = 0x8CA9, kDrawFramebufferBinding = 0x8CA6;
    constexpr GLenum kUnpackBuffer = 0x88EC, kUnpackBufferBinding = 0x88EF;
    // With show_HUD=0 the game starts no 2D pass, so Spectra may apply its post effects in its own SwapBuffers
    // hook, and if that hook runs after this one it paints haze and bloom over the panel. Reset the projection
    // the way the game's HUD does, so Spectra runs its pass here, before the menu draws.
    GLint matrixMode = GL_MODELVIEW;
    glGetIntegerv(GL_MATRIX_MODE, &matrixMode);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(matrixMode);
    // The GL3 backend draws with its own program, VAO and buffers and restores what it touches, so the game's
    // fixed-function leftovers can't reach it. It doesn't cover the draw framebuffer or the unpack state the
    // font atlas and the previews are uploaded with.
    GLint fbo = 0, unpackBuffer = 0, texture = 0;
    if (p_bindFramebuffer) { glGetIntegerv(kDrawFramebufferBinding, &fbo); p_bindFramebuffer(kDrawFramebuffer, 0); }
    if (p_bindBuffer) { glGetIntegerv(kUnpackBufferBinding, &unpackBuffer); p_bindBuffer(kUnpackBuffer, 0); }
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &texture);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0); glPixelStorei(GL_UNPACK_SWAP_BYTES, 0);
    ImGui_ImplOpenGL3_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
    panel(width, height, g_scale);
    glBindTexture(GL_TEXTURE_2D, (GLuint)texture);   // the panel's preview uploads bind theirs
    ImGui::Render(); ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glPopClientAttrib();
    if (p_bindBuffer) p_bindBuffer(kUnpackBuffer, (GLuint)unpackBuffer);
    if (p_bindFramebuffer) p_bindFramebuffer(kDrawFramebuffer, (GLuint)fbo);
}

}  // namespace

void Frame(HDC dc, void (*panel)(int, int, float)) {
    HWND hwnd = WindowFromDC(dc);
    RECT rc{};
    if (!hwnd || !GetClientRect(hwnd, &rc)) return;
    g_window = hwnd;
    const int width = rc.right - rc.left, height = rc.bottom - rc.top;
    if (!g_imgui) Init(hwnd, height);
    const float scale = std::clamp(height / 1080.0f, 0.9f, 2.0f);
    if (std::abs(scale / g_scale - 1) > 0.1f) Fonts(scale);
    // The key's state as well as its message: a key pressed while another plugin's hook ate the message still toggles.
    const bool down = (GetAsyncKeyState(kKey) & 0x8000) != 0;
    if (down && !g_keyWas && GetForegroundWindow() == hwnd) Toggle();
    g_keyWas = down;
    if (open) Draw(width, height, panel);
}

void Close() {
    if (open) Toggle();
}

void Shutdown() {
    if (g_hook) UnhookWindowsHookEx(g_hook), g_hook = nullptr;
    if (open) Cursor(false);
}


bool Keycap(const char* id, const char* label, ImVec2 size, int arrow, bool faint) {
    ImGui::PushFont(faint ? ImGui::GetIO().FontDefault : keyFont);
    const ImVec2 text = ImGui::CalcTextSize(label);
    size.x = (std::max)(size.x, text.x + size.y * 0.5f);
    const bool pressed = ImGui::InvisibleButton(id, size);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const bool hot = ImGui::IsItemHovered();
    const float r = (std::min)(size.y * 0.16f, 10 * size.y / 64), lip = (std::max)(2.0f, size.y * 0.05f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // A tile with a darker edge along its bottom: the key's side, under its top.
    dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, faint ? 90 : 200), r);
    dl->AddRectFilled(a, ImVec2(b.x, b.y - lip), IM_COL32(255, 255, 255, faint ? 10 : hot ? 34 : 20), r);
    dl->AddRect(a, ImVec2(b.x, b.y - lip), IM_COL32(255, 255, 255, faint ? 26 : 46), r);
    const ImU32 ink = IM_COL32(243, 243, 241, faint ? 110 : 255);
    const float faceH = b.y - lip - a.y, glyphY = a.y + faceH * (arrow ? 0.4f : 0.5f);
    dl->AddText(ImVec2((a.x + b.x - text.x) * 0.5f, glyphY - text.y * 0.5f), ink, label);
    if (arrow) {   // which way it steps, under the glyph
        const float cx = (a.x + b.x) * 0.5f, cy = a.y + faceH * 0.78f, w = faceH * 0.07f;
        dl->AddTriangleFilled(ImVec2(cx + arrow * w, cy), ImVec2(cx - arrow * w, cy - w), ImVec2(cx - arrow * w, cy + w),
                              IM_COL32(243, 243, 241, 150));
    }
    ImGui::PopFont();
    return pressed;
}

bool Chip(const char* label, bool* on) {
    const ImVec2 text = ImGui::CalcTextSize(label), pad = ImGui::GetStyle().FramePadding;
    const ImVec2 size(text.x + pad.x * 4, text.y + pad.y * 2);
    const bool pressed = ImGui::InvisibleButton(label, size);
    if (pressed) *on = !*on;
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const float r = size.y * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (*on) dl->AddRectFilled(a, b, kGreen, r);
    else dl->AddRect(a, b, IM_COL32(255, 255, 255, ImGui::IsItemHovered() ? 110 : 60), r);
    dl->AddText(ImVec2(a.x + pad.x * 2, a.y + pad.y), *on ? IM_COL32(8, 8, 10, 255) : IM_COL32(243, 243, 241, 170), label);
    return pressed;
}

}  // namespace animate_menu
