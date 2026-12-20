#pragma once

#include <windows.h>

#include <string>

#include <llavon-ipc/typo_hint_protocol.hpp>

namespace llavon::typo {

// A small popup that neither takes the focus nor reacts to the mouse. Looks
// like the input method's candidate window. Used on one thread.
class HintWindow {
public:
    HintWindow() = default;
    ~HintWindow();
    HintWindow(const HintWindow&) = delete;
    HintWindow& operator=(const HintWindow&) = delete;

    bool show(const Hint& hint) noexcept;
    void hide() noexcept;

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    bool create() noexcept;
    void paint(HDC dc, const RECT& client) const noexcept;
    int scale(int value) const noexcept { return MulDiv(value, static_cast<int>(dpi_), USER_DEFAULT_SCREEN_DPI); }

    HWND window_ = nullptr;
    UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
    std::wstring text_;
    std::wstring key_;
};

}  // namespace llavon::typo
