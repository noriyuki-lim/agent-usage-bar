#pragma once

#include "model.h"

inline constexpr UINT panel_refresh = WM_APP + 21;
inline constexpr UINT panel_settings = WM_APP + 22;
inline constexpr UINT panel_apply = WM_APP + 23;

class Panels {
    HINSTANCE instance_{};
    HWND controller_{};
    HWND details_{};
    HWND settings_{};
    HFONT settings_font_{};
    std::array<Usage, provider_count> usage_;
    std::wstring refresh_status_;
    int scroll_{};
    int scroll_max_{};
    int wheel_{};
    int hover_{};
    RECT anchor_{};

    static LRESULT CALLBACK detail_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK setting_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    void resize_details(HWND window, UINT dpi);
    int layout_details(HDC dc, RECT client, UINT dpi, bool draw) const;
    void paint_details(HWND window);
    void scroll_by(int pixels);

public:
    ~Panels();
    void create(HINSTANCE instance, HWND controller);
    void update(const std::array<Usage, provider_count>& usage, std::wstring refresh_status);
    void toggle_details(RECT anchor);
    void open_settings(const Settings& values, RECT anchor);
    bool translate(MSG& message);
};
