#include "overlay.h"
#include "assets.h"

#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <windowsx.h>
#include <utility>

namespace {
constexpr int icon_dip = 15, icon_column_dip = 20, value_dip = 34;
constexpr int time_gap_dip = 8, time_dip = 44, service_gap_dip = 12;
constexpr int inset_dip = 4, refresh_dip = 26, gap_dip = 6;

int slot_width(const std::array<PreviewRow, 2>& rows) {
    const bool has_time = std::ranges::any_of(rows, [](const PreviewRow& row) { return !row.remaining.empty(); });
    return icon_column_dip + value_dip + service_gap_dip + (has_time ? time_gap_dip + time_dip : 0);
}

LONG width(const RECT& rect) { return rect.right - rect.left; }
LONG height(const RECT& rect) { return rect.bottom - rect.top; }

RECT refresh_rect(int width_px, int height_px, UINT dpi) {
    const int inset = MulDiv(3, dpi, 96);
    return {width_px - MulDiv(refresh_dip, dpi, 96), inset, width_px - inset, height_px - inset};
}

void draw_refresh(Gdiplus::Graphics& canvas, RECT rect, UINT dpi, Gdiplus::Color ink) {
    using namespace Gdiplus;
    const auto size = static_cast<REAL>(MulDiv(15, dpi, 96));
    const auto x = static_cast<REAL>(rect.left + rect.right) / 2 - size / 2;
    const auto y = static_cast<REAL>(rect.top + rect.bottom) / 2 - size / 2;
    const auto scale = size / 24;
    const auto state = canvas.Save();
    const Matrix transform(scale, 0, 0, scale, x, y);
    canvas.SetTransform(&transform);
    canvas.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen pen(ink, 1.8f);
    pen.SetLineJoin(LineJoinRound);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    canvas.DrawArc(&pen, 3.5f, 3.5f, 17.0f, 17.0f, 198.0f, 143.0f);
    canvas.DrawArc(&pen, 3.5f, 3.5f, 17.0f, 17.0f, 18.0f, 143.0f);
    const PointF upper[]{PointF(20.5f, 4.2f), PointF(20.5f, 9.3f), PointF(15.3f, 9.3f)};
    const PointF lower[]{PointF(3.5f, 19.8f), PointF(3.5f, 14.7f), PointF(8.7f, 14.7f)};
    canvas.DrawLines(&pen, upper, 3);
    canvas.DrawLines(&pen, lower, 3);
    canvas.Restore(state);
}

void keep_above_taskbar(HWND overlay, HWND taskbar) {
    // Explorer can raise the taskbar when it receives a click, even when its bounds stay the same.
    for (auto above = GetWindow(overlay, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
        if (above != taskbar) continue;
        const auto before_taskbar = GetWindow(taskbar, GW_HWNDPREV);
        SetWindowPos(overlay, before_taskbar ? before_taskbar : HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        break;
    }
}

bool hidden_taskbar(HWND bar, const RECT& bounds, const RECT& monitor, UINT dpi) {
    if (!IsWindowVisible(bar)) return true;
    RECT visible{};
    if (!IntersectRect(&visible, &bounds, &monitor) || height(visible) < MulDiv(24, dpi, 96)) return true;
    APPBARDATA appbar{};
    appbar.cbSize = sizeof(appbar);
    if (SHAppBarMessage(ABM_GETSTATE, &appbar) & ABS_AUTOHIDE)
        return height(visible) + 2 < height(bounds);
    return false;
}

bool fullscreen(HWND bar, HMONITOR monitor, const RECT& screen) {
    const auto front = GetForegroundWindow();
    if (!front || front == bar || MonitorFromWindow(front, MONITOR_DEFAULTTONULL) != monitor ||
        IsIconic(front) || GetWindow(front, GW_OWNER)) return false;
    DWORD foreground_process{}, shell_process{};
    GetWindowThreadProcessId(front, &foreground_process);
    GetWindowThreadProcessId(bar, &shell_process);
    if (foreground_process == shell_process || foreground_process == GetCurrentProcessId()) return false;
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(front, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(front, &bounds)) return false;
    if (IsZoomed(front) && (GetWindowLongPtrW(front, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) {
        RECT client{};
        if (GetClientRect(front, &client)) {
            MapWindowPoints(front, nullptr, reinterpret_cast<POINT*>(&client), 2);
            bounds = client;
        }
    }
    return bounds.left <= screen.left + 1 && bounds.top <= screen.top + 1 &&
           bounds.right >= screen.right - 1 && bounds.bottom >= screen.bottom - 1;
}

LONG centered_boundary(HWND bar, const RECT& bounds, UINT dpi) {
    RECT start{}, rebar{};
    if (const auto button = FindWindowExW(bar, nullptr, L"Start", nullptr)) GetWindowRect(button, &start);
    if (const auto tasks = FindWindowExW(bar, nullptr, L"ReBarWindow32", nullptr)) GetWindowRect(tasks, &rebar);
    const auto edge = std::max(start.right, rebar.right);
    if (width(start) > 0 && start.left > bounds.left + MulDiv(96, dpi, 96)) {
        // The centered XAML task list is wider than the compatibility ReBar window on 25H2.
        return std::max(edge, bounds.right - (start.left - bounds.left));
    }
    return bounds.left;
}

LONG accessible_boundary(HWND bar, const RECT& bounds, LONG tray_left) {
    using Microsoft::WRL::ComPtr;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return tray_left;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation))))
        return tray_left;
    ComPtr<IUIAutomation2> version_two;
    if (SUCCEEDED(automation.As(&version_two))) {
        version_two->put_ConnectionTimeout(500);
        version_two->put_TransactionTimeout(500);
    }
    ComPtr<IUIAutomationElement> root;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> button;
    VARIANT type{};
    type.vt = VT_I4;
    type.lVal = UIA_ButtonControlTypeId;
    if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId, type, &button)) ||
        FAILED(automation->ElementFromHandle(bar, &root)) ||
        FAILED(automation->CreateCacheRequest(&cache)) ||
        FAILED(cache->AddProperty(UIA_BoundingRectanglePropertyId)) ||
        FAILED(cache->AddProperty(UIA_IsOffscreenPropertyId))) return tray_left;
    ComPtr<IUIAutomationElementArray> elements;
    if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, button.Get(), cache.Get(), &elements)) || !elements)
        return tray_left;
    int count{};
    if (FAILED(elements->get_Length(&count))) return tray_left;
    LONG edge = bounds.left;
    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> element;
        RECT rect{}, intersection{};
        BOOL offscreen{};
        if (SUCCEEDED(elements->GetElement(i, &element)) && element &&
            SUCCEEDED(element->get_CachedIsOffscreen(&offscreen)) && !offscreen &&
            SUCCEEDED(element->get_CachedBoundingRectangle(&rect)) && rect.left < tray_left - 2 &&
            IntersectRect(&intersection, &rect, &bounds)) edge = std::max(edge, intersection.right);
    }
    return edge == bounds.left ? tray_left : edge;
}

}

bool light_theme() {
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        const auto color = GetSysColor(COLOR_WINDOW);
        return GetRValue(color) + GetGValue(color) + GetBValue(color) >= 384;
    }
    DWORD light{}, length = sizeof(light);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &length) == ERROR_SUCCESS && light;
}

RECT taskbar_rect() {
    RECT rect{};
    const auto bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (bar) GetWindowRect(bar, &rect);
    return rect;
}

std::wstring Labels::tooltip() const {
    std::wstring text;
    for (size_t i = 0; i < provider_count; ++i) {
        if (i) text += L"  ";
        text += provider_names[i];
        const auto& service_rows = rows[i];
        text += L" " + service_rows[0].value;
        if (!service_rows[0].remaining.empty()) text += L" " + service_rows[0].remaining;
        if (!service_rows[1].value.empty()) {
            text += L" / " + service_rows[1].value;
            if (!service_rows[1].remaining.empty()) text += L" " + service_rows[1].remaining;
        }
    }
    return text;
}

void Overlay::create(HINSTANCE instance, HWND controller) {
    controller_ = controller;
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = procedure;
    cls.lpszClassName = L"AgentUsageBar.Overlay";
    cls.hCursor = LoadCursorW(nullptr, IDC_HAND);
    RegisterClassW(&cls);
    window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                              cls.lpszClassName, L"Agent Usage Bar", WS_POPUP, 0, 0, 0, 0,
                              nullptr, nullptr, instance, this);
}

Overlay::~Overlay() {
    if (window_) DestroyWindow(window_);
}

void Overlay::hide() {
    if (IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
    placed_ = {};
    dirty_ = true;
    refresh_hover_ = false;
    pressed_ = Press::none;
    drag_delta_ = 0;
    if (GetCapture() == window_) ReleaseCapture();
}

void Overlay::update(const Labels& labels, const Settings& settings) {
    if (!window_) return;
    if (settings.tray) { hide(); return; }
    const auto bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const auto tray = bar ? FindWindowExW(bar, nullptr, L"TrayNotifyWnd", nullptr) : nullptr;
    RECT bounds{}, notification{};
    if (!bar || !tray || !GetWindowRect(bar, &bounds) || !GetWindowRect(tray, &notification)) {
        hide();
        return;
    }
    const auto monitor = MonitorFromWindow(bar, MONITOR_DEFAULTTONULL);
    MONITORINFO monitor_info{sizeof(MONITORINFO), {}, {}, 0};
    const UINT dpi = GetDpiForWindow(bar);
    if (!monitor || !dpi || !GetMonitorInfoW(monitor, &monitor_info) || width(bounds) <= height(bounds) ||
        hidden_taskbar(bar, bounds, monitor_info.rcMonitor, dpi) || fullscreen(bar, monitor, monitor_info.rcMonitor)) {
        hide();
        return;
    }
    int bar_width = inset_dip + refresh_dip;
    for (const auto& rows : labels.rows) bar_width += slot_width(rows);
    const bool two_rows = std::ranges::any_of(labels.rows, [](const auto& rows) { return !rows[1].value.empty(); });
    const int box_width = MulDiv(bar_width, dpi, 96);
    const int box_height = std::min<int>(height(bounds), MulDiv(two_rows ? 38 : 28, dpi, 96));
    const int gap = MulDiv(gap_dip, dpi, 96);
    auto boundary = centered_boundary(bar, bounds, dpi);
    if (boundary == bounds.left) {
        const auto tick = GetTickCount64();
        if (tick - measured_at_ >= 2000 || !EqualRect(&measured_taskbar_, &bounds) ||
            measured_tray_left_ != notification.left) {
            measured_at_ = tick;
            measured_taskbar_ = bounds;
            measured_tray_left_ = notification.left;
            occupied_until_ = notification.left;
            occupied_until_ = accessible_boundary(bar, bounds, notification.left);
        }
        boundary = occupied_until_;
    }
    const auto left = boundary + gap;
    const auto right = notification.left - gap - box_width;
    if (right < left) { hide(); return; }
    const auto x = std::clamp<LONG>(right + MulDiv(settings.offset, dpi, 96) + drag_delta_, left, right);
    const auto y = bounds.top + (height(bounds) - box_height) / 2;
    const RECT rect{x, y, x + box_width, y + box_height};
    const bool dark = !light_theme();
    if (dpi_ != dpi || dark_ != dark || labels_ != labels ||
        width(placed_) != box_width || height(placed_) != box_height) dirty_ = true;
    dpi_ = dpi;
    dark_ = dark;
    labels_ = labels;
    if (!dirty_ && !EqualRect(&placed_, &rect)) {
        SetWindowPos(window_, HWND_TOPMOST, x, y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
        placed_ = rect;
    }
    if (dirty_) {
        placed_ = rect;
        if (!paint()) { hide(); return; }
        dirty_ = false;
    }
    if (!IsWindowVisible(window_))
        SetWindowPos(window_, HWND_TOPMOST, x, y, 0, 0, SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOSIZE);
    keep_above_taskbar(window_, bar);
}

bool Overlay::paint() {
    using namespace Gdiplus;
    if (!graphics_available()) return false;
    const int w = width(placed_), h = height(placed_);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels{};
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    const auto dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!dib) { DeleteDC(dc); return false; }
    const auto previous = SelectObject(dc, dib);
    {
        Bitmap surface(w, h, w * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pixels));
        Graphics canvas(&surface);
        // Windows passes clicks through fully transparent pixels of a layered window.
        canvas.Clear(dark_ ? Color(1, 255, 255, 255) : Color(1, 0, 0, 0));
        canvas.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        canvas.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        const auto logfont = system_ui_font(dpi_);
        const Font font(dc, &logfont);
        const Color normal(dark_ ? 0xfff5f5f5 : 0xff181818);
        const Color warning(dark_ ? 0xffffa362 : 0xffa12c00);
        const Color over_pace(dark_ ? 0xffff747d : 0xffaf2029);
        const Color stale(dark_ ? 0xffc4c4c4 : 0xff555555);
        const Color secondary(dark_ ? 0xffbabec4 : 0xff4c5158);
        StringFormat time_format(StringFormat::GenericTypographic());
        time_format.SetLineAlignment(StringAlignmentCenter);
        time_format.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
        StringFormat value_format(&time_format);
        value_format.SetAlignment(StringAlignmentFar);
        const auto px = [this](int dip) { return static_cast<REAL>(MulDiv(dip, dpi_, 96)); };
        const auto icon_size = MulDiv(icon_dip, dpi_, 96);
        int slot = inset_dip;
        for (size_t i = 0; i < provider_count; ++i) {
            const auto& rows = labels_.rows[i];
            const auto row_height = rows[1].value.empty() ? REAL(h) : REAL(h) / 2;
            const auto& percent_format = rows[1].value.empty() && rows[0].remaining.empty() ? time_format : value_format;
            const auto value_left = slot + icon_column_dip;
            const auto time_left = value_left + value_dip + time_gap_dip;
            draw_provider_icon(canvas, i, MulDiv(slot, dpi_, 96), (h - icon_size) / 2, icon_size, normal);
            for (size_t j = 0; j < rows.size() && !rows[j].value.empty(); ++j) {
                const auto& row = rows[j];
                const auto top = row_height * static_cast<REAL>(j);
                const SolidBrush value_color(row.stale ? stale : row.over_pace ? over_pace :
                                             row.warning ? warning : normal);
                canvas.DrawString(row.value.c_str(), -1, &font,
                                  RectF(px(value_left), top, px(value_dip), row_height), &percent_format, &value_color);
                if (!row.remaining.empty()) {
                    const SolidBrush time_color(row.stale ? stale : secondary);
                    canvas.DrawString(row.remaining.c_str(), -1, &font,
                                      RectF(px(time_left), top, px(time_dip), row_height), &time_format, &time_color);
                }
            }
            slot += slot_width(rows);
        }
        draw_refresh(canvas, refresh_rect(w, h, dpi_), dpi_,
                     refresh_hover_ ? normal : labels_.refreshing ? stale : secondary);
        canvas.Flush(FlushIntentionSync);
    }
    POINT target{placed_.left, placed_.top}, origin{};
    SIZE size{w, h};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const bool drawn = UpdateLayeredWindow(window_, nullptr, &target, &size, dc, &origin, 0, &blend, ULW_ALPHA);
    SelectObject(dc, previous);
    DeleteObject(dib);
    DeleteDC(dc);
    return drawn;
}

LRESULT CALLBACK Overlay::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<Overlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    const auto within_refresh = [&] {
        const auto rect = refresh_rect(width(self->placed_), height(self->placed_), self->dpi_);
        return PtInRect(&rect, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}) != FALSE;
    };
    const auto hover_refresh = [&](bool hovered) {
        if (self->refresh_hover_ == hovered) return;
        self->refresh_hover_ = hovered;
        self->dirty_ = true;
        SendMessageW(self->controller_, WM_TIMER, 1, 0);
    };
    switch (message) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_LBUTTONDOWN:
            if (wparam & MK_SHIFT) {
                POINT point{};
                GetCursorPos(&point);
                self->pressed_ = Press::drag;
                self->drag_x_ = point.x;
            } else {
                self->pressed_ = within_refresh() ? Press::refresh : Press::details;
            }
            SetCapture(window);
            return 0;
        case WM_MOUSEMOVE:
            if (self->pressed_ == Press::drag) {
                POINT point{};
                GetCursorPos(&point);
                self->drag_delta_ = point.x - self->drag_x_;
                SendMessageW(self->controller_, WM_TIMER, 1, 0);
            } else {
                const bool hovered = within_refresh();
                if (hovered && !self->refresh_hover_) {
                    TRACKMOUSEEVENT event{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
                    TrackMouseEvent(&event);
                }
                hover_refresh(hovered);
            }
            return 0;
        case WM_MOUSELEAVE:
            hover_refresh(false);
            return 0;
        case WM_LBUTTONUP: {
            const auto pressed = std::exchange(self->pressed_, Press::none);
            if (pressed == Press::none) return 0;
            const int delta = std::exchange(self->drag_delta_, 0);
            ReleaseCapture();
            const RECT area{0, 0, width(self->placed_), height(self->placed_)};
            if (pressed == Press::drag) {
                SendMessageW(self->controller_, bar_offset, static_cast<WPARAM>(MulDiv(delta, 96, self->dpi_)), 0);
            } else if (PtInRect(&area, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) {
                if (pressed == Press::refresh && within_refresh()) SendMessageW(self->controller_, bar_refresh, 0, 0);
                if (pressed == Press::details && !within_refresh()) SendMessageW(self->controller_, bar_open, 0, 0);
            }
            return 0;
        }
        case WM_CANCELMODE:
            if (GetCapture() == window) ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            self->pressed_ = Press::none;
            self->drag_delta_ = 0;
            return 0;
        case WM_CONTEXTMENU:
            SendMessageW(self->controller_, bar_menu, 0, lparam);
            return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
