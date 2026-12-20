#include "hint_window.hpp"

#include <dwmapi.h>
#include <shellscalingapi.h>

#include <algorithm>

namespace llavon::typo {
namespace {

constexpr wchar_t class_name[] = L"LlavonTypoHintWindow";
constexpr int text_height = 14;
constexpr int key_height = 11;
constexpr int padding_x = 11;
constexpr int padding_y = 7;
constexpr int key_gap = 10;
constexpr int key_padding_x = 5;
constexpr int key_padding_y = 2;

struct Colors {
    COLORREF surface, border, text, key_surface, key_text;
};

// The palette of the candidate window.
Colors colors() noexcept {
    HIGHCONTRASTW contrast{sizeof(contrast), 0, nullptr};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT),
                GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT)};
    }
    DWORD light = 1;
    DWORD size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    if (light) return {RGB(0xFA, 0xFA, 0xFA), RGB(0xD8, 0xD8, 0xD8), RGB(0x21, 0x21, 0x21), RGB(0xE6, 0xF0, 0xFB), RGB(0x00, 0x57, 0xB7)};
    return {RGB(0x2C, 0x2C, 0x2C), RGB(0x45, 0x45, 0x45), RGB(0xF5, 0xF5, 0xF5), RGB(0x1F, 0x41, 0x50), RGB(0x8A, 0xDC, 0xFF)};
}

class Font {
public:
    Font(const wchar_t* face, int height, int weight) noexcept
        : font_(CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face)) {}
    ~Font() { if (font_) DeleteObject(font_); }
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

    SIZE measure(HDC dc, const std::wstring& text) const noexcept {
        const auto previous = SelectObject(dc, font_);
        SIZE size{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
        SelectObject(dc, previous);
        return size;
    }
    void draw(HDC dc, const std::wstring& text, RECT area, COLORREF color, UINT align) const noexcept {
        const auto previous = SelectObject(dc, font_);
        SetTextColor(dc, color);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &area, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, previous);
    }

private:
    HFONT font_;
};

}  // namespace

HintWindow::~HintWindow() {
    if (window_) DestroyWindow(window_);
}

bool HintWindow::create() noexcept {
    if (window_) return true;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW definition{};
    definition.cbSize = sizeof(definition);
    definition.style = CS_HREDRAW | CS_VREDRAW;
    definition.lpfnWndProc = &procedure;
    definition.hInstance = instance;
    definition.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    definition.lpszClassName = class_name;
    if (!RegisterClassExW(&definition) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    // Layered and transparent together let the mouse through to what is below.
    constexpr DWORD extended = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    // Like the service's candidate window: above the Start menu and the search
    // box where Windows allows it. Undocumented, hence the ordinary fallback.
    using CreateInBand = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID, DWORD);
    constexpr DWORD band = 16;
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        if (const auto address = GetProcAddress(user32, "CreateWindowInBand")) {
            window_ = reinterpret_cast<CreateInBand>(reinterpret_cast<void*>(address))(
                extended, class_name, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, this, band);
        }
    }
    if (!window_) window_ = CreateWindowExW(extended, class_name, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, this);
    if (!window_) return false;
    SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA);
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUNDSMALL;
    DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    return true;
}

bool HintWindow::show(const Hint& hint) noexcept {
    try {
        if (!create()) return false;
        const auto separator = hint.text.find(hint_key_separator);
        text_.assign(hint.text.begin(), hint.text.begin() + static_cast<std::ptrdiff_t>(std::min(separator, hint.text.size())));
        key_.clear();
        if (separator != std::u16string::npos) key_.assign(hint.text.begin() + static_cast<std::ptrdiff_t>(separator) + 1, hint.text.end());

        const POINT anchor{hint.left, hint.bottom};
        const HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
        UINT dpi_y = 0;
        if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi_, &dpi_y)) || dpi_ == 0) dpi_ = USER_DEFAULT_SCREEN_DPI;

        const HDC dc = GetDC(window_);
        if (!dc) return false;
        const SIZE text = Font(L"Microsoft JhengHei UI", scale(text_height), FW_NORMAL).measure(dc, text_);
        const SIZE key = key_.empty() ? SIZE{} : Font(L"Segoe UI", scale(key_height), FW_SEMIBOLD).measure(dc, key_);
        ReleaseDC(window_, dc);
        const int width = text.cx + 2 * scale(padding_x) + (key_.empty() ? 0 : key.cx + scale(key_gap) + 2 * scale(key_padding_x) - scale(padding_x - 8));
        const int height = std::max(text.cy, key.cy + 2 * scale(key_padding_y)) + 2 * scale(padding_y);

        // 64-bit, as the anchor is whatever another process sent.
        long long x = hint.left;
        long long y = static_cast<long long>(hint.bottom) + scale(4);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) return false;
        x = std::max<long long>(std::min<long long>(x, info.rcWork.right - width), info.rcWork.left);
        if (y + height > info.rcWork.bottom) y = static_cast<long long>(hint.top) - height - scale(4);
        y = std::max<long long>(std::min<long long>(y, info.rcWork.bottom - height), info.rcWork.top);
        if (!SetWindowPos(window_, HWND_TOPMOST, static_cast<int>(x), static_cast<int>(y), width, height,
                          SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            return false;
        }
        InvalidateRect(window_, nullptr, FALSE);
        UpdateWindow(window_);
        return true;
    } catch (...) {
        hide();
        return false;
    }
}

void HintWindow::hide() noexcept {
    if (window_) ShowWindow(window_, SW_HIDE);
    text_.clear();
    key_.clear();
}

void HintWindow::paint(HDC dc, const RECT& client) const noexcept {
    const Colors color = colors();
    const HBRUSH surface = CreateSolidBrush(color.surface);
    const HBRUSH border = CreateSolidBrush(color.border);
    FillRect(dc, &client, surface);
    FrameRect(dc, &client, border);
    DeleteObject(border);
    DeleteObject(surface);

    RECT area = client;
    area.left += scale(padding_x);
    Font(L"Microsoft JhengHei UI", scale(text_height), FW_NORMAL).draw(dc, text_, area, color.text, DT_LEFT);
    if (key_.empty()) return;

    const Font font(L"Segoe UI", scale(key_height), FW_SEMIBOLD);
    const SIZE size = font.measure(dc, key_);
    RECT cap;
    cap.right = client.right - scale(8);
    cap.left = cap.right - size.cx - 2 * scale(key_padding_x);
    const int cap_height = size.cy + 2 * scale(key_padding_y);
    cap.top = (client.top + client.bottom - cap_height) / 2;
    cap.bottom = cap.top + cap_height;
    const HBRUSH fill = CreateSolidBrush(color.key_surface);
    const HPEN line = CreatePen(PS_SOLID, 1, color.key_surface);
    const auto old_brush = SelectObject(dc, fill);
    const auto old_pen = SelectObject(dc, line);
    RoundRect(dc, cap.left, cap.top, cap.right, cap.bottom, scale(6), scale(6));
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(line);
    DeleteObject(fill);
    font.draw(dc, key_, cap, color.key_text, DT_CENTER);
}

LRESULT CALLBACK HintWindow::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    }
    const auto self = reinterpret_cast<HintWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        const HDC dc = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        if (self && dc) self->paint(dc, client);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_NCDESTROY:
        if (self) self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace llavon::typo
