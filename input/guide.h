#pragma once
#include "bindings.h"

namespace mcla::input {

inline std::wstring binding_name(int vk) {
    if (!vk) return L"Unbound";
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z'))
        return std::wstring(1, wchar_t(vk));
    switch (vk) {
    case VK_LBUTTON: return L"Mouse 1";
    case VK_RBUTTON: return L"Mouse 2";
    case VK_MBUTTON: return L"Mouse 3";
    case VK_XBUTTON1: return L"Mouse 4";
    case VK_XBUTTON2: return L"Mouse 5";
    case VK_LEFT: return L"Left";
    case VK_RIGHT: return L"Right";
    case VK_UP: return L"Up";
    case VK_DOWN: return L"Down";
    case VK_CONTROL: return L"Ctrl";
    case VK_SHIFT: return L"Shift";
    case VK_SPACE: return L"Space";
    case VK_TAB: return L"Tab";
    case VK_BACK: return L"Backspace";
    case VK_RETURN: return L"Enter";
    }
    wchar_t buf[64]{};
    if (auto sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX)) {
        const uint32_t code = ((sc & 255) << 16) | ((sc & 0xff00) ? (1u << 24) : 0);
        if (GetKeyNameTextW(LONG(code), buf, int(std::size(buf)))) return buf;
    }
    std::swprintf(buf, std::size(buf), L"0x%02X", vk);
    return buf;
}

struct Tip {
    const wchar_t* action;
    Action key;
    const wchar_t* xbox;
    const wchar_t* ps;
    Action second = Count;
};
inline constexpr Tip tips[] = {
    {L"Steer", LLeft, L"Left stick", L"Left stick", LRight},
    {L"Accelerate", RUp, L"RS up", L"Right stick up"},
    {L"Brake / reverse", RDown, L"RS down", L"Right stick down"},
    {L"Handbrake", R1, L"RB", L"R1"},
    {L"Nitrous", R3, L"RS click", L"R3"},
    {L"Special ability", L3, L"LS click", L"L3"},
    {L"Weight transfer", L1, L"LB", L"L1"},
    {L"Hydraulics", Down, L"D-pad down", L"D-pad down"},
    {L"Confirm / flash lights", Cross, L"A", L"Cross"},
    {L"Back", Circle, L"B", L"Circle"},
    {L"Pause", Start, L"Menu", L"Start"},
    {L"GPS map", Select, L"View", L"Select"},
    {L"HUD map", Up, L"D-pad up", L"D-pad up"},
    {L"Camera view", Triangle, L"Y", L"Triangle"},
    {L"Look left / right", L2, L"LT / RT", L"L2 / R2", R2},
    {L"Rear view", Square, L"X", L"Square"},
};

inline std::wstring label(const Config& cfg, Labels labels, const Tip& t) {
    if (labels == Labels::keyboard) {
        if (!cfg.keyboard) return L"Disabled";
        auto name = binding_name(cfg.bindings[t.key].keys[0]);
        if (t.second != Count) name += L" / " + binding_name(cfg.bindings[t.second].keys[0]);
        return name;
    }
    const bool xbox = labels == Labels::xbox;
    if (cfg.tuning.drive_with_triggers) {
        if (t.key == RUp) return xbox ? L"RT" : L"R2";
        if (t.key == RDown) return xbox ? L"LT" : L"L2";
        if (t.key == L2) return L"Right stick X";
    }
    return xbox ? t.xbox : t.ps;
}

// Owned by the render thread only. The guide reacts to keydown in our game
// window. No global hotkeys, generated textures or modifications to the HUD.
struct Guide {
    static constexpr int width = 720, height = 460;
    static constexpr wchar_t class_name[] = L"MCLA_InputGuide";
    HWND panel{};
    const Config* config{};
    Labels labels{};

    void draw(HDC dc, int w, int h) const {
        const int saved = SaveDC(dc);
        const COLORREF text = RGB(240,243,249), hint = RGB(176,187,205), accent = RGB(174,240,94);
        auto x = [&](int v) { return MulDiv(v, w, width); };
        auto y = [&](int v) { return MulDiv(v, h, height); };
        auto box = [&](int l, int t, int r, int b, COLORREF color) {
            RECT rc{x(l), y(t), x(r), y(b)};
            SetDCBrushColor(dc, color);
            FillRect(dc, &rc, (HBRUSH)GetStockObject(DC_BRUSH));
        };
        auto font = [&](int size, int weight) {
            return CreateFontW(-y(size), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH, L"Segoe UI");
        };
        HFONT large = font(28, FW_BOLD), body = font(17, FW_NORMAL),
              bold = font(17, FW_SEMIBOLD), small = font(14, FW_SEMIBOLD);
        SetBkMode(dc, TRANSPARENT);
        auto line = [&](int l, int t, int r, int b, HFONT style, COLORREF color,
                        const wchar_t* value, UINT align = DT_LEFT) {
            RECT rc{x(l), y(t), x(r), y(b)};
            SelectObject(dc, style);
            SetTextColor(dc, color);
            DrawTextW(dc, value, -1, &rc, align | DT_NOPREFIX | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        };
        box(0,0,width,height,RGB(13,19,29));
        box(0,0,width,3,accent);
        line(27,14,302,60,large,text,L"Controls");
        const wchar_t* modes[] = {L"Keyboard", L"Xbox", L"PlayStation"};
        for (int i=0; i<3; ++i) {
            int l = 333 + 121 * i;
            bool selected = i == int(labels);
            if (selected) box(l,22,l+116,55,RGB(41,62,46));
            line(l,22,l+116,55,bold,selected ? accent : hint,modes[i],DT_CENTER);
        }
        box(28,74,692,75,RGB(60,72,90));
        for (int column=0; column<2; ++column) {
            int l = 28 + 344 * column, r = l + 320;
            line(l,86,r,110,small,accent,column ? L"MENUS AND CAMERA" : L"DRIVING");
            for (int row=0; row<8; ++row) {
                const auto& tip = tips[column*8 + row];
                int top = 115 + row * 35;
                if (row % 2 == 0) box(l-5,top,r+5,top+35,RGB(22,31,46));
                line(l+4,top,l+156,top+35,body,hint,tip.action);
                line(l+158,top,r-4,top+35,bold,text,label(*config, labels, tip).c_str(),DT_RIGHT);
            }
        }
        box(28,409,692,410,RGB(60,72,90));
        line(28,415,320,454,small,hint,L"Default driving layout");
        line(320,415,692,454,bold,text,L"F2   Change labels        F1   Close",DT_RIGHT);
        RestoreDC(dc, saved);
        for (auto item : {large, body, bold, small}) DeleteObject(item);
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Guide*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_PAINT && self) {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            self->draw(dc, rc.right, rc.bottom);
            EndPaint(hwnd, &paint);
            return 0;
        }
        if (msg == WM_NCDESTROY && self) self->panel = nullptr;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void hide() {
        if (panel) DestroyWindow(panel);
        panel = nullptr;
    }
    void place(HWND owner) {
        RECT client{};
        if (!GetClientRect(owner,&client) || client.right < 320 || client.bottom < 200 ||
            IsIconic(owner)) { hide(); return; }
        POINT corner{};
        ClientToScreen(owner, &corner);
        float scale = std::min({GetDpiForWindow(owner) / 96.f, (client.right-20.f) / width,
                                (client.bottom-20.f) / height});
        int w = int(width * scale), h = int(height * scale);
        SetWindowPos(panel, HWND_TOP, corner.x + (client.right - w) / 2, corner.y + (client.bottom - h) / 2,
                     w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(panel, nullptr, FALSE);
    }
    bool key(HWND owner, WPARAM vk, bool repeat) {
        if (!config || !config->guide) return false;
        if (panel && (vk == VK_ESCAPE || vk == VK_F2)) {
            if (vk == VK_ESCAPE) hide();
            else if (!repeat) {
                labels = Labels((int(labels) + 1) % 3);
                InvalidateRect(panel, nullptr, FALSE);
            }
            return true;
        }
        if (vk != VK_F1) return false;
        if (repeat) return true;
        if (panel) { hide(); return true; }
        WNDCLASSEXW cls{sizeof(WNDCLASSEXW)};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = proc;
        cls.lpszClassName = class_name;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        panel = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                 class_name, L"Controls", WS_POPUP, 0,0,0,0,owner,nullptr,cls.hInstance,this);
        if (!panel) return false;
        SetLayeredWindowAttributes(panel, 0, 248, LWA_ALPHA);
        place(owner);
        return true;
    }
};

} // namespace mcla::input
