#include "panels.h"
#include "overlay.h"
#include "assets.h"

#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <format>
#include <optional>

namespace {

constexpr int refresh = 1, settings = 2;
constexpr int interval_field = 100, threshold_field = 101, override_first = 102;
constexpr int offset_field = 105, tray_field = 106;
constexpr int details_width = 364;

int scaled(int dip, UINT dpi) { return MulDiv(dip, dpi, 96); }

int details_header(int height, UINT dpi) {
    return std::clamp(height - scaled(24, dpi), 0, scaled(44, dpi));
}

HFONT font(UINT dpi, bool heading = false) {
    auto style = system_ui_font(dpi);
    if (heading) {
        style.lfHeight = MulDiv(style.lfHeight, 115, 100);
        style.lfWeight = FW_SEMIBOLD;
    }
    return CreateFontIndirectW(&style);
}

std::wstring issue_text(Issue issue, size_t provider) {
    switch (issue) {
        case Issue::starting: return L"最新値を確認するまで、保存済みの値を表示する。";
        case Issue::login: return std::wstring(provider_names[provider]) + L" で再ログインが必要。";
        case Issue::network: return L"通信が途切れた。時間をおいて再試行する。";
        case Issue::rate_limit: return L"アクセス制限に達した。間隔を広げて再試行する。";
        case Issue::response: return L"応答から利用枠を読み取れなかった。次回の更新で再試行する。";
        case Issue::cli: return L"agy /usage を実行できなかった。Antigravity CLI の起動とログインを確認。";
        case Issue::timeout: return L"Antigravity CLI が30秒以内に応答しなかった。";
        case Issue::no_quota: return L"statusLine に利用枠がない。Claude Code の /usage で確認。";
        case Issue::claude_statusline: return L"Claude Code の statusLine から利用枠を受け取っていない。";
        case Issue::codex_cli: return L"Codex CLI の導入と ChatGPT へのログインを確認。";
        case Issue::codex_timeout: return L"Codex CLI が12秒以内に応答しなかった。";
        case Issue::forbidden: return L"利用枠の照会が拒否された。本家アプリでアカウントを確認。";
        default: return {};
    }
}

template<class T>
T* instance(HWND window, UINT message, LPARAM parameter) {
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
            reinterpret_cast<CREATESTRUCTW*>(parameter)->lpCreateParams));
    return reinterpret_cast<T*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

RECT monitor_work(RECT anchor) {
    MONITORINFO monitor{sizeof(MONITORINFO), {}, {}, 0};
    GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor);
    return monitor.rcWork;
}

void place(HWND window, RECT anchor, RECT work, int width, int height, UINT dpi) {
    width = std::min<int>(width, work.right - work.left);
    height = std::min<int>(height, work.bottom - work.top);
    const int gap = scaled(8, dpi);
    const auto x = std::clamp<LONG>(anchor.right - width, work.left, work.right - width);
    const auto y = std::clamp<LONG>(anchor.top - height - gap, work.top, work.bottom - height);
    SetWindowPos(window, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
}

RECT action_rect(int id, LONG width, UINT dpi) {
    return {width - scaled(id == settings ? 68 : 136, dpi), 0,
            width - scaled(id == settings ? 10 : 74, dpi), scaled(40, dpi)};
}

int action_at(POINT point, LONG width, UINT dpi) {
    const auto reload = action_rect(refresh, width, dpi), configure = action_rect(settings, width, dpi);
    if (PtInRect(&reload, point)) return refresh;
    if (PtInRect(&configure, point)) return settings;
    return 0;
}

std::optional<int> field(HWND window, int id, int minimum, int maximum, bool optional = false) {
    wchar_t text[24]{};
    GetDlgItemTextW(window, id, text, static_cast<int>(std::size(text)));
    if (!*text && optional) return -1;
    wchar_t* end{};
    const auto value = wcstol(text, &end, 10);
    if (end == text || *end || value < minimum || value > maximum) return std::nullopt;
    return static_cast<int>(value);
}

}

Panels::~Panels() {
    if (details_) DestroyWindow(details_);
    if (settings_) DestroyWindow(settings_);
}

void Panels::create(HINSTANCE module, HWND controller) {
    instance_ = module;
    controller_ = controller;
    WNDCLASSW cls{};
    cls.hInstance = module;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpfnWndProc = detail_proc;
    cls.lpszClassName = L"AgentUsageBar.Details";
    RegisterClassW(&cls);
    cls.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    cls.lpfnWndProc = setting_proc;
    cls.lpszClassName = L"AgentUsageBar.Settings";
    RegisterClassW(&cls);
}

void Panels::update(const std::array<Usage, provider_count>& usage, std::wstring refresh_status) {
    usage_ = usage;
    refresh_status_ = std::move(refresh_status);
    if (details_ && IsWindowVisible(details_)) resize_details(details_, GetDpiForWindow(details_));
}

void Panels::toggle_details(RECT anchor) {
    if (details_ && IsWindowVisible(details_)) {
        ShowWindow(details_, SW_HIDE);
        return;
    }
    anchor_ = anchor;
    const auto work = monitor_work(anchor);
    const auto x = std::clamp(anchor.right - 1, work.left, work.right - 1);
    const auto y = std::clamp(anchor.top, work.top, work.bottom - 1);
    if (!details_) {
        details_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"AgentUsageBar.Details", L"利用枠",
                                   WS_POPUP, x, y, 1, 1, controller_, nullptr, instance_, this);
    } else if (MonitorFromWindow(details_, MONITOR_DEFAULTTONEAREST) !=
               MonitorFromPoint({x, y}, MONITOR_DEFAULTTONEAREST)) {
        SetWindowPos(details_, nullptr, x, y, 1, 1, SWP_NOACTIVATE | SWP_NOZORDER);
    }
    if (!details_) return;
    const DWORD rounded = DWMWCP_ROUND;
    DwmSetWindowAttribute(details_, DWMWA_WINDOW_CORNER_PREFERENCE, &rounded, sizeof(rounded));
    scroll_ = hover_ = wheel_ = 0;
    resize_details(details_, GetDpiForWindow(details_));
    ShowWindow(details_, SW_SHOWNORMAL);
    SetForegroundWindow(details_);
    SetFocus(details_);
}

void Panels::resize_details(HWND window, UINT dpi) {
    const auto work = monitor_work(anchor_);
    const RECT bounds{0, 0, std::min<LONG>(scaled(details_width, dpi), work.right - work.left),
                      work.bottom - work.top};
    const auto dc = CreateCompatibleDC(nullptr);
    if (dc) {
        const int height = layout_details(dc, bounds, dpi, false);
        DeleteDC(dc);
        scroll_max_ = std::max(0, height - static_cast<int>(bounds.bottom));
        scroll_ = std::min(scroll_, scroll_max_);
        place(window, anchor_, work, bounds.right, height, dpi);
    }
    InvalidateRect(window, nullptr, FALSE);
}

void Panels::paint_details(HWND window) {
    PAINTSTRUCT paint{};
    const auto target = BeginPaint(window, &paint);
    RECT client{};
    GetClientRect(window, &client);
    const auto dc = CreateCompatibleDC(target);
    const auto bitmap = dc ? CreateCompatibleBitmap(target, client.right, client.bottom) : nullptr;
    if (!bitmap) {
        if (dc) DeleteDC(dc);
        EndPaint(window, &paint);
        return;
    }
    const auto old_bitmap = SelectObject(dc, bitmap);
    layout_details(dc, client, GetDpiForWindow(window), true);
    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &paint);
}

int Panels::layout_details(HDC dc, RECT client, UINT dpi, bool draw) const {
    const bool light = draw && light_theme();
    const auto background = light ? RGB(250, 250, 250) : RGB(30, 30, 30);
    const auto foreground = light ? RGB(22, 22, 22) : RGB(247, 247, 247);
    const auto secondary = light ? RGB(80, 80, 80) : RGB(182, 182, 182);
    const auto normal_font = font(dpi);
    const auto bold_font = font(dpi, true);
    const auto original_font = SelectObject(dc, normal_font);
    const int left = scaled(18, dpi);
    const int header = details_header(client.bottom, dpi);
    const int scroll = draw ? scroll_ : 0;
    int y = header - scroll;
    const auto brush = draw ? CreateSolidBrush(background) : nullptr;
    if (draw) {
        FillRect(dc, &client, brush);
        SetBkMode(dc, TRANSPARENT);
        IntersectClipRect(dc, 0, header, client.right, client.bottom);
    }
    const auto line = [&](std::wstring_view text, bool bold, COLORREF color, int inset = 0) {
        if (text.empty()) return;
        const auto start = left + inset;
        const auto right = std::max<LONG>(start + 1, client.right - left);
        RECT box{start, y, right, y};
        const UINT flags = DT_LEFT | DT_NOPREFIX | DT_WORDBREAK;
        const auto length = static_cast<int>(text.size());
        SelectObject(dc, bold ? bold_font : normal_font);
        DrawTextW(dc, text.data(), length, &box, flags | DT_CALCRECT);
        if (draw && box.bottom > header && y < client.bottom) {
            box.right = right;
            SetTextColor(dc, color);
            DrawTextW(dc, text.data(), length, &box, flags);
        }
        y = box.bottom + scaled(3, dpi);
    };
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const auto now = now_seconds();
    const auto bucket_line = [&](const Bucket& bucket, std::wstring_view label, int inset = 0) {
        const auto bottom = y + metrics.tmHeight;
        if (draw && bottom > header && y < client.bottom) {
            const auto used = std::format(L"{}%", percent(bucket.used));
            const auto remaining = reset_remaining(bucket.reset, now);
            SelectObject(dc, normal_font);
            const auto measure = [&](std::wstring_view text) {
                SIZE size{};
                GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &size);
                return size.cx;
            };
            const auto start = left + inset;
            const auto right = std::max<LONG>(start, client.right - left);
            const auto remaining_left = std::max<LONG>(start, right - measure(remaining));
            const auto used_limit = remaining_left - scaled(16, dpi) - measure(used);
            const auto name_right = std::max<LONG>(start, used_limit - scaled(6, dpi));
            const auto used_left = std::clamp<LONG>(start + measure(label) + scaled(6, dpi), start,
                                                   std::max<LONG>(start, used_limit));
            RECT name{start, y, name_right, bottom};
            RECT value{used_left, y, remaining_left, bottom};
            RECT time{remaining_left, y, right, bottom};
            constexpr UINT flags = DT_SINGLELINE | DT_NOPREFIX;
            SetTextColor(dc, foreground);
            DrawTextW(dc, label.data(), static_cast<int>(label.size()), &name, flags | DT_END_ELLIPSIS);
            DrawTextW(dc, used.c_str(), -1, &value, flags);
            SetTextColor(dc, secondary);
            DrawTextW(dc, remaining.c_str(), -1, &time, flags | DT_RIGHT);
        }
        y = bottom + scaled(3, dpi);
    };
    if (!refresh_status_.empty()) {
        line(refresh_status_, false, secondary);
        y += scaled(7, dpi);
    }
    const int icon_size = graphics_available() ? scaled(16, dpi) : 0;
    const auto icon_color = Gdiplus::Color(GetRValue(foreground), GetGValue(foreground), GetBValue(foreground));
    for (size_t index = 0; index < provider_count; ++index) {
        if (index != 0) y += scaled(13, dpi);
        const auto& info = usage_[index];
        const auto heading_top = y;
        line(provider_names[index], true, foreground, icon_size ? icon_size + scaled(7, dpi) : 0);
        const auto heading_bottom = y - scaled(3, dpi);
        if (draw && icon_size && heading_bottom > header && heading_top < client.bottom) {
            Gdiplus::Graphics canvas(dc);
            canvas.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            const auto icon_y = heading_top + (heading_bottom - heading_top - icon_size) / 2;
            draw_provider_icon(canvas, index, left, icon_y, icon_size, icon_color);
        }
        std::wstring_view group;
        for (const auto& bucket : info.buckets) {
            const std::wstring_view label = bucket.name;
            const auto boundary = index == antigravity ? label.rfind(antigravity_group_separator)
                                                       : std::wstring_view::npos;
            if (boundary == std::wstring_view::npos) {
                group = {};
                bucket_line(bucket, label);
                continue;
            }
            const auto next_group = label.substr(0, boundary);
            if (next_group != group) {
                if (!group.empty()) y += scaled(3, dpi);
                group = next_group;
                line(group, false, secondary);
            }
            bucket_line(bucket, label.substr(boundary + antigravity_group_separator.size()), scaled(12, dpi));
        }
        if (info.buckets.empty() && info.issue != Issue::no_quota)
            line(L"利用枠の値を取得できていない。", false, secondary);
        if (!info.buckets.empty() && info.issue != Issue::none && info.issue != Issue::starting)
            line(L"保存値を表示中。", false, secondary);
        line(issue_text(info.issue, index), false, secondary);
        if (info.local_messages >= 0 && !info.local_day.empty())
            line(std::format(L"ローカル活動 {} · メッセージ {:.0f}件", widen(info.local_day), info.local_messages),
                 false, secondary);
    }
    if (draw) {
        SelectClipRgn(dc, nullptr);
        IntersectClipRect(dc, 0, 0, client.right, header);
        const RECT head{0, 0, client.right, header};
        FillRect(dc, &head, brush);
        SelectObject(dc, bold_font);
        SetTextColor(dc, foreground);
        RECT title{left, 0, client.right, scaled(40, dpi)};
        DrawTextW(dc, L"利用枠", -1, &title, DT_SINGLELINE | DT_VCENTER);
        SelectObject(dc, normal_font);
        for (int id : {refresh, settings}) {
            auto button = action_rect(id, client.right, dpi);
            if (hover_ == id) {
                const auto hover = CreateSolidBrush(light ? RGB(232, 232, 232) : RGB(52, 52, 52));
                FillRect(dc, &button, hover);
                DeleteObject(hover);
            }
            DrawTextW(dc, id == refresh ? L"更新" : L"設定", -1, &button, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        }
        SelectClipRgn(dc, nullptr);
        if (scroll_max_) {
            const auto track = client.bottom - header;
            const auto thumb_size = std::clamp<LONG>(MulDiv(track, track, track + scroll_max_),
                                                    std::min<LONG>(scaled(18, dpi), track), track);
            const auto top = header + MulDiv(track - thumb_size, scroll, scroll_max_);
            const RECT thumb{client.right - scaled(4, dpi), top, client.right - scaled(2, dpi), top + thumb_size};
            const auto indicator = CreateSolidBrush(secondary);
            FillRect(dc, &thumb, indicator);
            DeleteObject(indicator);
        }
        DeleteObject(brush);
    }
    SelectObject(dc, original_font);
    DeleteObject(normal_font);
    DeleteObject(bold_font);
    return y + scroll + scaled(5, dpi);
}

void Panels::scroll_by(int pixels) {
    const auto next = std::clamp(scroll_ + pixels, 0, scroll_max_);
    if (next != scroll_) {
        scroll_ = next;
        InvalidateRect(details_, nullptr, FALSE);
    }
}

LRESULT CALLBACK Panels::detail_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = instance<Panels>(window, message, lparam);
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    const UINT dpi = GetDpiForWindow(window);
    switch (message) {
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE && IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
            return 0;
        case WM_KEYDOWN:
            switch (wparam) {
                case VK_ESCAPE: ShowWindow(window, SW_HIDE); break;
                case VK_UP: self->scroll_by(-scaled(28, dpi)); break;
                case VK_DOWN: self->scroll_by(scaled(28, dpi)); break;
                case VK_PRIOR: self->scroll_by(-scaled(280, dpi)); break;
                case VK_NEXT: self->scroll_by(scaled(280, dpi)); break;
                case VK_HOME: self->scroll_by(-self->scroll_max_); break;
                case VK_END: self->scroll_by(self->scroll_max_); break;
                case 'R': PostMessageW(self->controller_, panel_refresh, 0, 0); break;
                case 'S': PostMessageW(self->controller_, panel_settings, 0, 0); break;
            }
            return 0;
        case WM_MOUSEWHEEL: {
            self->wheel_ += GET_WHEEL_DELTA_WPARAM(wparam);
            self->scroll_by(-(self->wheel_ / WHEEL_DELTA) * scaled(60, dpi));
            self->wheel_ %= WHEEL_DELTA;
            return 0;
        }
        case WM_MOUSELEAVE:
            self->hover_ = 0;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        case WM_LBUTTONUP:
        case WM_MOUSEMOVE: {
            RECT rect{};
            GetClientRect(window, &rect);
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const int action = point.y < details_header(rect.bottom, dpi) ? action_at(point, rect.right, dpi) : 0;
            if (message == WM_LBUTTONUP && action) {
                PostMessageW(self->controller_, action == refresh ? panel_refresh : panel_settings, 0, 0);
            } else if (message == WM_MOUSEMOVE && self->hover_ != action) {
                self->hover_ = action;
                TRACKMOUSEEVENT event{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
                TrackMouseEvent(&event);
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        }
        case WM_PAINT: self->paint_details(window); return 0;
        case WM_DPICHANGED:
            if (IsWindowVisible(window)) self->resize_details(window, HIWORD(wparam));
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            if (IsWindowVisible(window)) self->resize_details(window, dpi);
            return 0;
        case WM_CLOSE: ShowWindow(window, SW_HIDE); return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void Panels::open_settings(const Settings& values, RECT anchor) {
    if (settings_) {
        SetForegroundWindow(settings_);
        return;
    }
    settings_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, L"AgentUsageBar.Settings", L"利用枠の設定",
                                WS_POPUP | WS_CAPTION | WS_SYSMENU, anchor.left, anchor.top, 1, 1,
                                controller_, nullptr, instance_, this);
    if (!settings_) return;
    const UINT dpi = GetDpiForWindow(settings_);
    settings_font_ = font(dpi);
    const auto create = [&](const wchar_t* type, const wchar_t* text, DWORD style, DWORD extended,
                            int id, int x, int y, int w, int h) {
        const auto child = CreateWindowExW(extended, type, text, WS_CHILD | WS_VISIBLE | style,
                                           scaled(x, dpi), scaled(y, dpi), scaled(w, dpi), scaled(h, dpi), settings_,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(settings_font_), TRUE);
        return child;
    };
    const auto edit = [&](const wchar_t* label, int id, int y, int value, bool blank = false) {
        create(L"STATIC", label, SS_CENTERIMAGE, 0, 0, 15, y, 222, 22);
        const auto text = blank ? std::wstring{} : std::to_wstring(value);
        create(L"EDIT", text.c_str(), WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, id, 242, y, 90, 23);
        SendDlgItemMessageW(settings_, id, EM_SETLIMITTEXT, 6, 0);
    };
    edit(L"更新間隔（2〜30分）", interval_field, 14, values.interval);
    edit(L"共通の通知閾値（0〜100%）", threshold_field, 44, values.threshold);
    create(L"STATIC", L"ツール別の通知閾値（空欄は共通値）", 0, 0, 0, 15, 78, 325, 22);
    for (size_t i = 0; i < provider_count; ++i)
        edit(provider_names[i], override_first + static_cast<int>(i), 102 + static_cast<int>(i) * 29,
             values.overrides[i], values.overrides[i] < 0);
    edit(L"表示位置の横補正（左は負の値）", offset_field, 194, values.offset);
    create(L"BUTTON", L"トレイアイコンだけ表示", WS_TABSTOP | BS_AUTOCHECKBOX, 0, tray_field, 15, 228, 318, 24);
    CheckDlgButton(settings_, tray_field, values.tray ? BST_CHECKED : BST_UNCHECKED);
    create(L"BUTTON", L"保存", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, IDOK, 176, 263, 73, 27);
    create(L"BUTTON", L"閉じる", WS_TABSTOP | BS_PUSHBUTTON, 0, IDCANCEL, 259, 263, 73, 27);
    place(settings_, anchor, monitor_work(anchor), scaled(355, dpi), scaled(330, dpi), dpi);
    ShowWindow(settings_, SW_SHOW);
    SetForegroundWindow(settings_);
    SetFocus(GetDlgItem(settings_, interval_field));
}

LRESULT CALLBACK Panels::setting_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = instance<Panels>(window, message, lparam);
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    if (message == WM_COMMAND && LOWORD(wparam) == IDOK) {
        Settings values;
        const auto interval = field(window, interval_field, 2, 30);
        const auto threshold = field(window, threshold_field, 0, 100);
        const auto offset = field(window, offset_field, -2000, 2000);
        bool valid = interval && threshold && offset;
        for (size_t i = 0; i < provider_count; ++i) {
            const auto value = field(window, override_first + static_cast<int>(i), 0, 100, true);
            valid = valid && value.has_value();
            values.overrides[i] = value.value_or(-1);
        }
        if (!valid) {
            MessageBoxW(window, L"入力欄の範囲を確認。横補正は -2000〜2000。", L"利用枠の設定", MB_OK | MB_ICONWARNING);
            return 0;
        }
        values.interval = *interval;
        values.threshold = *threshold;
        values.offset = *offset;
        values.tray = IsDlgButtonChecked(window, tray_field) == BST_CHECKED;
        if (SendMessageW(self->controller_, panel_apply, 0, reinterpret_cast<LPARAM>(&values))) DestroyWindow(window);
        return 0;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_NCDESTROY) {
        if (self->settings_font_) DeleteObject(self->settings_font_);
        self->settings_font_ = nullptr;
        self->settings_ = nullptr;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool Panels::translate(MSG& message) {
    if (!settings_ || (message.hwnd != settings_ && !IsChild(settings_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && (message.wParam == VK_ESCAPE || message.wParam == VK_RETURN)) {
        SendMessageW(settings_, WM_COMMAND, message.wParam == VK_ESCAPE ? IDCANCEL : IDOK, 0);
        return true;
    }
    return IsDialogMessageW(settings_, &message);
}
