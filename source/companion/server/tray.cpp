#include "tray.hpp"

#include <windowsx.h>

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace llavon::typo {
namespace {

constexpr wchar_t window_class[] = L"LlavonTypoTrayWindow";
constexpr wchar_t feature_name[] = L"近音糾錯";
constexpr UINT icon_message = WM_APP + 1;
constexpr UINT refresh_message = WM_APP + 2;
constexpr UINT quit_message = WM_APP + 3;
constexpr UINT icon_id = 1;
constexpr UINT_PTR retry_timer = 1;
constexpr UINT retry_interval = 2000;

}  // namespace

HICON draw_tray_icon(int size, bool active) noexcept {
    if (size < 8 || size > 256) return nullptr;
    // GDI leaves no alpha behind. So the glyph is drawn white on black and much
    // larger, and its average brightness becomes the coverage of a pixel.
    constexpr int oversampling = 8;
    const int large = size * oversampling;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(info.bmiHeader), large, -large, 1, 32, BI_RGB, 0, 0, 0, 0, 0};

    HICON icon = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    void* glyph_bits = nullptr;
    const HBITMAP glyph = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &glyph_bits, nullptr, 0) : nullptr;
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    void* color_bits = nullptr;
    const HBITMAP color = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &color_bits, nullptr, 0) : nullptr;
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    const HFONT font = CreateFontW(-large * 13 / 16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft JhengHei UI");
    if (glyph && color && mask && font) {
        const HGDIOBJ old_bitmap = SelectObject(dc, glyph);
        const HGDIOBJ old_font = SelectObject(dc, font);
        constexpr wchar_t character = L'近';
        GLYPHMETRICS metrics{};
        const MAT2 identity{{0, 1}, {0, 0}, {0, 0}, {0, 1}};
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        if (GetGlyphOutlineW(dc, character, GGO_METRICS, &metrics, 0, nullptr, &identity) != GDI_ERROR) {
            // Centre the visible part, not the character cell.
            SetTextAlign(dc, TA_LEFT | TA_BASELINE);
            TextOutW(dc, (large - static_cast<int>(metrics.gmBlackBoxX)) / 2 - metrics.gmptGlyphOrigin.x,
                     (large - static_cast<int>(metrics.gmBlackBoxY)) / 2 + metrics.gmptGlyphOrigin.y, &character, 1);
        } else {
            RECT area{0, 0, large, large};
            DrawTextW(dc, &character, 1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        GdiFlush();

        const auto* source = static_cast<const std::uint32_t*>(glyph_bits);
        auto* target = static_cast<std::uint32_t*>(color_bits);
        const std::uint32_t background = active ? 0x1F6FEB : 0x7A7F87;
        const int radius = large / 5;
        constexpr int samples = oversampling * oversampling;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                int inside = 0;
                int light = 0;
                for (int v = y * oversampling; v < (y + 1) * oversampling; ++v) {
                    for (int u = x * oversampling; u < (x + 1) * oversampling; ++u) {
                        const int dx = std::max({radius - u, u - (large - 1 - radius), 0});
                        const int dy = std::max({radius - v, v - (large - 1 - radius), 0});
                        inside += dx * dx + dy * dy <= radius * radius;
                        light += static_cast<int>(source[v * large + u] & 0xFF);
                    }
                }
                light /= samples;
                std::uint32_t pixel = static_cast<std::uint32_t>(inside * 255 / samples) << 24;
                for (const int shift : {0, 8, 16}) {
                    const int base = static_cast<int>(background >> shift & 0xFF);
                    pixel |= static_cast<std::uint32_t>(base + (255 - base) * light / 255) << shift;
                }
                target[y * size + x] = pixel;
            }
        }
        SelectObject(dc, old_font);
        SelectObject(dc, old_bitmap);
        ICONINFO description{TRUE, 0, 0, mask, color};
        icon = CreateIconIndirect(&description);
    }
    if (font) DeleteObject(font);
    if (mask) DeleteObject(mask);
    if (color) DeleteObject(color);
    if (glyph) DeleteObject(glyph);
    if (dc) DeleteDC(dc);
    return icon;
}

Tray::Tray(Settings settings, Events events) : settings_(settings), events_(std::move(events)) {}

Tray::~Tray() {
    if (window_) DestroyWindow(window_);
    if (icon_) DestroyIcon(icon_);
}

bool Tray::create() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW description{sizeof(description)};
    description.lpfnWndProc = procedure;
    description.hInstance = instance;
    description.lpszClassName = window_class;
    if (!RegisterClassExW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    // A hidden top-level window: message-only ones get no broadcasts, and both
    // TaskbarCreated and the end of the session are broadcast.
    return CreateWindowExW(WS_EX_TOOLWINDOW, window_class, feature_name, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance,
                           this) != nullptr;
}

void Tray::show_icon() {
    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    // Explorer has a lower integrity level when this process is elevated.
    ChangeWindowMessageFilterEx(window_, taskbar_created_, MSGFLT_ALLOW, nullptr);
    icon_shown_ = true;
    update_icon();
}

void Tray::hide_icon() noexcept {
    if (!icon_shown_) return;
    icon_shown_ = false;
    icon_added_ = false;
    KillTimer(window_, retry_timer);
    // Also when adding it seemed to fail: Explorer may have added it late.
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = window_;
    data.uID = icon_id;
    Shell_NotifyIconW(NIM_DELETE, &data);
}

void Tray::run() {
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

void Tray::refresh() const noexcept {
    if (const HWND window = window_) PostMessageW(window, refresh_message, 0, 0);
}

void Tray::quit() const noexcept {
    if (const HWND window = window_) PostMessageW(window, quit_message, 0, 0);
}

LRESULT CALLBACK Tray::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* self = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Tray*>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    try {
        return self->handle(message, wparam, lparam);
    } catch (...) {
        return 0;
    }
}

LRESULT Tray::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbar_created_ != 0 && message == taskbar_created_) {
        icon_added_ = false;
        update_icon();
        return 0;
    }
    switch (message) {
        case icon_message:
            switch (LOWORD(lparam)) {
                case WM_CONTEXTMENU:
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    show_menu({GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)});
                    break;
                default: break;
            }
            return 0;
        case refresh_message:
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE: update_icon(); return 0;
        case WM_TIMER:
            if (wparam == retry_timer) update_icon();
            return 0;
        case quit_message:
        case WM_CLOSE:
            EndMenu();
            PostQuitMessage(0);
            return 0;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION:
            if (wparam) {
                if (events_.session_ends) events_.session_ends();
                PostQuitMessage(0);
            }
            return 0;
        case WM_NCDESTROY: {
            const HWND window = window_.exchange(nullptr);
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, message, wparam, lparam);
        }
        case WM_DESTROY:
            hide_icon();
            return 0;
        default: return DefWindowProcW(window_, message, wparam, lparam);
    }
}

std::wstring Tray::tooltip() const {
    std::wstring text = feature_name;
    if (events_.status) text += L"：" + events_.status();
    return text;
}

void Tray::update_icon() {
    if (!icon_shown_) return;
    const UINT dpi = std::max<UINT>(GetDpiForWindow(window_), USER_DEFAULT_SCREEN_DPI);
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    if (!icon_ || size != icon_size_ || settings_.enabled != icon_active_) {
        if (const HICON fresh = draw_tray_icon(size, settings_.enabled)) {
            if (icon_) DestroyIcon(icon_);
            icon_ = fresh;
            icon_size_ = size;
            icon_active_ = settings_.enabled;
        }
    }

    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = window_;
    data.uID = icon_id;
    data.uFlags = NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP | (icon_ ? NIF_ICON : 0);
    data.uCallbackMessage = icon_message;
    data.hIcon = icon_;
    wcsncpy_s(data.szTip, tooltip().c_str(), _TRUNCATE);
    if (icon_added_) {
        Shell_NotifyIconW(NIM_MODIFY, &data);
        return;
    }
    // Adding also fails when the icon is there already: Explorer was too slow
    // to confirm it, or has only announced a new scale.
    if (!Shell_NotifyIconW(NIM_ADD, &data) && !Shell_NotifyIconW(NIM_MODIFY, &data)) {
        // Explorer is not there yet, or busy.
        SetTimer(window_, retry_timer, retry_interval, nullptr);
        return;
    }
    KillTimer(window_, retry_timer);
    icon_added_ = true;
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
}

HMENU Tray::create_menu() const {
    const HMENU menu = CreatePopupMenu();
    const HMENU sensitivity = CreatePopupMenu();
    if (!menu || !sensitivity) {
        if (menu) DestroyMenu(menu);
        if (sensitivity) DestroyMenu(sensitivity);
        return nullptr;
    }
    const auto add = [](HMENU target, TrayCommand command, const wchar_t* text, bool checked) {
        AppendMenuW(target, MF_STRING | (checked ? MF_CHECKED : 0), static_cast<UINT_PTR>(command), text);
    };
    add(sensitivity, TrayCommand::Careful, L"保守", false);
    add(sensitivity, TrayCommand::Normal, L"標準", false);
    add(sensitivity, TrayCommand::Eager, L"積極", false);
    const auto chosen = settings_.sensitivity == Sensitivity::Careful ? TrayCommand::Careful
                        : settings_.sensitivity == Sensitivity::Eager ? TrayCommand::Eager
                                                                      : TrayCommand::Normal;
    CheckMenuRadioItem(sensitivity, static_cast<UINT>(TrayCommand::Careful), static_cast<UINT>(TrayCommand::Eager),
                       static_cast<UINT>(chosen), MF_BYCOMMAND);

    add(menu, TrayCommand::Enabled, L"開啟近音糾錯", settings_.enabled);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sensitivity), L"敏感度");
    add(menu, TrayCommand::CpuOnly, L"只用 CPU（不佔顯示卡）", settings_.cpu_only);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(menu, TrayCommand::LeftShift, L"左 Shift 不切換中英", settings_.left_shift_keeps_mode);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(menu, TrayCommand::Quit, L"結束", false);
    return menu;
}

void Tray::execute(TrayCommand command) {
    Settings settings = settings_;
    switch (command) {
        case TrayCommand::Enabled: settings.enabled = !settings.enabled; break;
        case TrayCommand::Careful: settings.sensitivity = Sensitivity::Careful; break;
        case TrayCommand::Normal: settings.sensitivity = Sensitivity::Normal; break;
        case TrayCommand::Eager: settings.sensitivity = Sensitivity::Eager; break;
        case TrayCommand::CpuOnly: settings.cpu_only = !settings.cpu_only; break;
        case TrayCommand::LeftShift: settings.left_shift_keeps_mode = !settings.left_shift_keeps_mode; break;
        case TrayCommand::Quit: quit(); return;
        default: return;
    }
    if (settings == settings_) return;
    settings_ = settings;
    if (events_.changed) events_.changed(settings_);
    update_icon();
}

void Tray::show_menu(POINT position) {
    const HMENU menu = create_menu();
    if (!menu) return;
    // Otherwise the menu stays open when the user clicks somewhere else.
    SetForegroundWindow(window_);
    const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    const auto command = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | align,
                                                            position.x, position.y, window_, nullptr));
    DestroyMenu(menu);
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = window_;
    data.uID = icon_id;
    Shell_NotifyIconW(NIM_SETFOCUS, &data);
    if (command != 0) execute(static_cast<TrayCommand>(command));
}

}  // namespace llavon::typo
