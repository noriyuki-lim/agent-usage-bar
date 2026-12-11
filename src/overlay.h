#pragma once

#include "model.h"

inline constexpr UINT bar_open = WM_APP + 11;
inline constexpr UINT bar_menu = WM_APP + 12;
inline constexpr UINT bar_offset = WM_APP + 13;
inline constexpr UINT bar_refresh = WM_APP + 14;

struct PreviewRow {
    std::wstring value;
    std::wstring remaining;
    bool warning{};
    bool stale{};
    bool over_pace{};

    bool operator==(const PreviewRow&) const = default;
};

struct Labels {
    std::array<std::array<PreviewRow, 2>, provider_count> rows;
    bool refreshing{};

    bool operator==(const Labels&) const = default;
    std::wstring tooltip() const;
};

bool light_theme();
RECT taskbar_rect();

class Overlay {
    enum class Press { none, details, refresh, drag };

    HWND window_{};
    HWND controller_{};
    RECT placed_{};
    Labels labels_;
    bool dark_{};
    bool dirty_{true};
    UINT dpi_{};
    Press pressed_{};
    bool refresh_hover_{};
    LONG drag_x_{};
    int drag_delta_{};
    RECT measured_taskbar_{};
    LONG measured_tray_left_{};
    LONG occupied_until_{};
    ULONGLONG measured_at_{};

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    bool paint();
    void hide();

public:
    ~Overlay();
    void create(HINSTANCE instance, HWND controller);
    void update(const Labels& labels, const Settings& settings);
    void invalidate() { dirty_ = true; }
    RECT bounds() const { return placed_; }
};
