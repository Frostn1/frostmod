#include "animate_menu.h"

#include <GL/gl.h>
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_win32.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace animate_menu {

std::atomic<bool> open{false};
ImFont* title = nullptr;
ImFont* heading = nullptr;

namespace {

ImFont* g_small = nullptr;      // names under tiles
ImFont* g_cardHead = nullptr;   // a notice, read from across the room
ImFont* g_cardText = nullptr;
HWND g_window = nullptr;
HHOOK g_hook = nullptr;
bool g_imgui = false, g_keyWas = false;
int g_cursorAdjust = 0;
float g_scale = 1;
constexpr float kLine = 1.33f;   // Segoe UI's line height: ImGui sizes a font by its line, the sizes here are the letters'

using BindFn = void(APIENTRY*)(GLenum, GLuint);
BindFn p_bindFramebuffer = nullptr, p_bindBuffer = nullptr;

// Brand spectrum (spectra-brand/proto): red, orange, yellow, green, cyan, blue, violet.
ImU32 Spectrum(float t, float alpha) {
    static const int stops[][3] = {{255, 45, 85}, {255, 149, 0}, {255, 230, 0}, {52, 224, 122}, {34, 200, 255}, {91, 91, 255}, {192, 60, 255}};
    t = std::clamp(t, 0.0f, 1.0f) * 6;
    const int i = (std::min)((int)t, 5);
    const float f = t - i;
    auto mix = [&](int c) { return (int)(stops[i][c] + (stops[i + 1][c] - stops[i][c]) * f); };
    return IM_COL32(mix(0), mix(1), mix(2), (int)(255 * alpha * ImGui::GetStyle().Alpha));
}

// Recolours the vertices added since `first`: by x across [x0, x1], or by angle around `centre` when x1 <= x0.
void Paint(ImDrawList* dl, int first, float x0, float x1, float alpha, ImVec2 centre = ImVec2()) {
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float t = x1 > x0 ? (v.pos.x - x0) / (x1 - x0) : std::fabs(std::atan2(v.pos.y - centre.y, v.pos.x - centre.x)) / 3.14159265f;
        v.col = Spectrum(t, alpha * ((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f);
    }
}

// Round toggle in the checkbox's square: an empty ring when off, lit spectrum when on.
void Dot(bool on) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin();
    const float s = ImGui::GetFrameHeight(), r = s * 0.36f, alpha = ImGui::GetStyle().Alpha;
    const ImVec2 c(a.x + s * 0.5f, a.y + s * 0.5f);
    if (!on) { dl->AddCircle(c, r, IM_COL32(255, 255, 255, (int)((ImGui::IsItemHovered() ? 110 : 60) * alpha)), 0, 1.5f); return; }
    for (int i = 3; i >= 1; --i) dl->AddCircleFilled(c, r + r * 0.25f * i, IM_COL32(255, 255, 255, (int)(14 / i * alpha)));
    const int first = dl->VtxBuffer.Size;
    dl->AddCircleFilled(c, r, IM_COL32(255, 255, 255, 255));
    Paint(dl, first, 0, 0, 1, c);
    const float k = r * 0.5f;
    const ImVec2 tick[] = {{c.x - k, c.y}, {c.x - k * 0.25f, c.y + k * 0.75f}, {c.x + k, c.y - k * 0.7f}};
    dl->AddPolyline(tick, 3, IM_COL32(12, 12, 20, (int)(255 * alpha)), 0, 2.0f);
}

void Style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 18; s.ChildRounding = 12; s.PopupRounding = 12; s.FrameRounding = 100; s.GrabRounding = 100; s.ScrollbarRounding = 100;
    s.WindowBorderSize = 0; s.ChildBorderSize = 0; s.FrameBorderSize = 1; s.PopupBorderSize = 1;
    s.ItemSpacing = ImVec2(10, 8); s.FramePadding = ImVec2(10, 6); s.WindowPadding = ImVec2(14, 12);
    s.Colors[ImGuiCol_WindowBg] = ImVec4(0.031f, 0.031f, 0.055f, 0.86f);
    s.Colors[ImGuiCol_PopupBg] = ImVec4(0.055f, 0.055f, 0.094f, 0.97f);
    s.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.09f);
    s.Colors[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    s.Colors[ImGuiCol_Text] = ImVec4(0.94f, 0.945f, 0.97f, 1);
    s.Colors[ImGuiCol_TextDisabled] = ImVec4(0.56f, 0.58f, 0.67f, 1);
    s.Colors[ImGuiCol_FrameBg] = ImVec4(1, 1, 1, 0.035f);
    s.Colors[ImGuiCol_FrameBgHovered] = ImVec4(1, 1, 1, 0.06f);
    s.Colors[ImGuiCol_FrameBgActive] = ImVec4(1, 1, 1, 0.08f);
    s.Colors[ImGuiCol_Button] = ImVec4(1, 1, 1, 0.035f);
    s.Colors[ImGuiCol_ButtonHovered] = ImVec4(1, 1, 1, 0.07f);
    s.Colors[ImGuiCol_ButtonActive] = ImVec4(1, 1, 1, 0.11f);
    s.Colors[ImGuiCol_CheckMark] = ImVec4(1, 1, 1, 1);
    s.Colors[ImGuiCol_Header] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.06f);
    s.Colors[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.09f);
    s.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    s.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
    s.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.2f);
    s.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.28f);
    s.Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.13f, 0.78f, 1, 0.35f);
}

void Fonts(float scale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    const float px = 17 * kLine * scale;
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2212, 0x2212, 0};
    io.FontDefault = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", px, nullptr, ranges);
    heading = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", px, nullptr, ranges);
    title = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 22 * kLine * scale, nullptr, ranges);
    if (!io.FontDefault) io.FontDefault = io.Fonts->AddFontDefault();
    if (!heading) heading = io.FontDefault;
    if (!title) title = heading;
    g_small = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 14 * kLine * scale, nullptr, ranges);
    g_cardHead = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 20 * kLine * scale, nullptr, ranges);
    g_cardText = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 20 * kLine * scale, nullptr, ranges);
    if (!g_small) g_small = io.FontDefault;
    if (!g_cardHead) g_cardHead = title;
    if (!g_cardText) g_cardText = io.FontDefault;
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

bool InputMessage(UINT msg) {
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_INPUT;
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
            if (InputMessage(msg)) m->message = WM_NULL;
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

void Draw(int width, int height, Drawn panel, Drawn notice) {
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
    if (panel) panel(width, height, g_scale);
    if (notice) notice(width, height, g_scale);
    glBindTexture(GL_TEXTURE_2D, (GLuint)texture);   // the panel's preview uploads bind theirs
    ImGui::Render(); ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glPopClientAttrib();
    if (p_bindBuffer) p_bindBuffer(kUnpackBuffer, (GLuint)unpackBuffer);
    if (p_bindFramebuffer) p_bindFramebuffer(kDrawFramebuffer, (GLuint)fbo);
}

}  // namespace

void Frame(HDC dc, Drawn panel, Drawn notice) {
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
    if (open || notice) Draw(width, height, open ? panel : nullptr, notice);
}

void Shutdown() {
    if (g_hook) UnhookWindowsHookEx(g_hook), g_hook = nullptr;
    if (open) Cursor(false);
}

void Glass() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos(), size = ImGui::GetWindowSize(), b(a.x + size.x, a.y + size.y);
    const float r = ImGui::GetStyle().WindowRounding;
    dl->PushClipRectFullScreen();
    int first = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 255), r);
    for (int i = first; i < dl->VtxBuffer.Size; ++i)
        dl->VtxBuffer[i].col = IM_COL32(255, 255, 255, (int)(9 - 7 * (std::min)(1.0f, (dl->VtxBuffer[i].pos.y - a.y) / size.y * 2.5f)));
    first = dl->VtxBuffer.Size;
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 255), r, 0, 1.2f);
    Paint(dl, first, 0, 0, 0.7f, ImVec2((a.x + b.x) * 0.5f, a.y + size.y * 0.35f));
    dl->PopClipRect();
}

void LitRim(ImVec2 a, ImVec2 b, float rounding) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float alpha = ImGui::GetStyle().Alpha;
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, (int)(24 * alpha)), rounding);
    const int first = dl->VtxBuffer.Size;
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 255), rounding, 0, 1.0f);
    Paint(dl, first, a.x, b.x, 0.9f);
}

float ButtonWidth(const char* text, float scale) { return ImGui::CalcTextSize(text).x + 32 * scale; }

bool Button(const char* text, bool main, float scale) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(16 * scale, 6 * scale));
    ImGui::PushStyleColor(ImGuiCol_Button, main ? IM_COL32(240, 241, 247, 255) : IM_COL32(255, 255, 255, 18));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, main ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 32));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, main ? IM_COL32(214, 216, 226, 255) : IM_COL32(255, 255, 255, 44));
    ImGui::PushStyleColor(ImGuiCol_Text, main ? IM_COL32(12, 12, 20, 255) : IM_COL32(240, 241, 247, 255));
    const bool pressed = ImGui::Button(text);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    return pressed;
}

void SmallName(const char* text, ImVec2 at, float width, bool lit, float scale) {
    const float px = 14 * kLine * scale;
    auto w = [&](const std::string& s) { return g_small->CalcTextSizeA(px, FLT_MAX, 0, s.c_str()).x; };
    std::string s = text;
    if (w(s) > width) {
        while (!s.empty() && w(s + "...") > width) s.pop_back();
        s += "...";
    }
    ImGui::GetWindowDrawList()->AddText(g_small, px, ImVec2(at.x + (width - w(s)) * 0.5f, at.y),
                                        lit ? IM_COL32(240, 241, 247, 255) : IM_COL32(143, 148, 171, 255), s.c_str());
}

void Card(int width, float scale, const char* head, const char* text, bool bad) {
    const float w = 520 * scale;
    ImGui::SetNextWindowPos(ImVec2(width - 48 * scale, 48 * scale), 0, ImVec2(1, 0));
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, FLT_MAX));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(23 * scale, 19 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.031f, 0.031f, 0.055f, 0.9f));
    ImGui::Begin("##animate_notice", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
                 ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos(), size = ImGui::GetWindowSize(), b(a.x + size.x, a.y + size.y);
    const int first = dl->VtxBuffer.Size;
    dl->AddRect(a, b, bad ? IM_COL32(255, 90, 90, 178) : IM_COL32(255, 255, 255, 255), ImGui::GetStyle().WindowRounding, 0, 1.2f);
    if (!bad) Paint(dl, first, 0, 0, 0.7f, ImVec2((a.x + b.x) * 0.5f, a.y + size.y * 0.35f));
    ImGui::PushFont(g_cardHead);
    ImGui::TextUnformatted(head);
    ImGui::PopFont();
    ImGui::PushFont(g_cardText);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(165, 169, 187, 255));
    ImGui::PushTextWrapPos(383 * scale);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

bool Switch(const char* id, bool* v) {
    ImGui::PushStyleColor(ImGuiCol_FrameBg, 0); ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, 0); ImGui::PushStyleColor(ImGuiCol_FrameBgActive, 0);
    ImGui::PushStyleColor(ImGuiCol_CheckMark, 0); ImGui::PushStyleColor(ImGuiCol_Border, 0);
    const bool changed = ImGui::Checkbox(id, v);
    ImGui::PopStyleColor(5);
    Dot(*v);
    return changed;
}

}  // namespace animate_menu
