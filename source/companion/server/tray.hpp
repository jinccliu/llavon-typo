#pragma once

#include "settings.hpp"

#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <functional>
#include <string>

namespace llavon::typo {

enum class TrayCommand : UINT { Enabled = 1, Careful, Normal, Eager, CpuOnly, LeftShift, Quit };

// The notification area icon with its menu, and the message loop of the main
// thread. Also there without an icon, for the end of the session.
class Tray {
public:
    struct Events {
        // Follows the name in the tooltip.
        std::function<std::wstring()> status;
        std::function<void(const Settings&)> changed;
        // The process may be killed as soon as this has returned.
        std::function<void()> session_ends;
    };

    Tray(Settings settings, Events events);
    ~Tray();
    Tray(const Tray&) = delete;
    Tray& operator=(const Tray&) = delete;

    // False when the window cannot be created. It is never shown.
    bool create();
    void show_icon();
    void hide_icon() noexcept;
    // Returns after quit().
    void run();

    // Callable from any thread.
    void refresh() const noexcept;
    void quit() const noexcept;

    // To be destroyed by the caller.
    HMENU create_menu() const;
    void execute(TrayCommand command);
    std::wstring tooltip() const;
    HWND window() const noexcept { return window_; }

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);
    void update_icon();
    void show_menu(POINT position);

    Settings settings_;
    const Events events_;
    std::atomic<HWND> window_{nullptr};
    UINT taskbar_created_ = 0;
    bool icon_shown_ = false;
    bool icon_added_ = false;
    HICON icon_ = nullptr;
    int icon_size_ = 0;
    bool icon_active_ = false;
};

// To be destroyed by the caller; null on failure.
HICON draw_tray_icon(int size, bool active) noexcept;

}  // namespace llavon::typo
