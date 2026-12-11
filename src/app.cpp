#include "overlay.h"
#include "panels.h"
#include "providers.h"
#include "storage.h"

#include <shellapi.h>
#include <wtsapi32.h>
#include <windowsx.h>
#include <format>
#include <utility>

namespace {

constexpr UINT worker_done = WM_APP + 1, tray_event = WM_APP + 2;
constexpr int manual_cooldown = 30;
constexpr UINT_PTR tick_timer = 1;
constexpr wchar_t app_name[] = L"Agent Usage Bar";
constexpr wchar_t run_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t run_name[] = L"agent-usage-bar-release";
constexpr UINT menu_refresh = 1, menu_mode = 2, menu_settings = 3, menu_autorun = 4, menu_exit = 5;

bool startup_enabled() {
    DWORD length{};
    return RegGetValueW(HKEY_CURRENT_USER, run_key, run_name, RRF_RT_REG_SZ, nullptr, nullptr, &length) == ERROR_SUCCESS;
}

bool set_startup(bool enabled) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, run_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    auto result = ERROR_INVALID_PARAMETER;
    if (enabled) {
        std::wstring path(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length && length < path.size()) {
            path.resize(length);
            const auto value = L"\"" + path + L"\"";
            result = RegSetValueExW(key, run_name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        result = RegDeleteValueW(key, run_name);
    }
    RegCloseKey(key);
    return result == ERROR_SUCCESS || (!enabled && result == ERROR_FILE_NOT_FOUND);
}

HICON create_icon() {
    constexpr int side = 32;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = side;
    info.bmiHeader.biHeight = -side;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits{};
    const auto color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color) return nullptr;
    const auto pixel = static_cast<DWORD*>(bits);
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            const int column = (x - 4) / 9;
            const bool bar = x >= 4 && column < 3 && (x - 4) % 9 < 6 && y < 27 && y >= 15 - column * 5;
            pixel[y * side + x] = bar ? 0xff629fea : 0;
        }
    }
    BYTE mask_bits[side * side / 8]{};
    const auto mask = CreateBitmap(side, side, 1, 1, mask_bits);
    ICONINFO data{TRUE, 0, 0, mask, color};
    const auto icon = mask ? CreateIconIndirect(&data) : nullptr;
    if (mask) DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

bool is_stale(const Usage& usage, const Bucket& bucket, int interval, int64_t now) {
    return usage.issue != Issue::none || (bucket.reset && bucket.reset <= now) ||
           usage.fetched + interval * 60 + 40 < now;
}

const Bucket* displayed_bucket(const Usage& usage) {
    if (usage.buckets.empty()) return nullptr;
    return &*std::ranges::max_element(usage.buckets, {}, [](const Bucket& bucket) {
        return std::pair{bucket.primary, bucket.used};
    });
}

enum class PreviewWindow { session, weekly, other };

PreviewWindow preview_window(size_t provider, std::string_view id) {
    if (provider == claude) {
        if (id == "five_hour") return PreviewWindow::session;
        if (id == "seven_day") return PreviewWindow::weekly;
    } else if (provider == codex) {
        if (id.ends_with("-300")) return PreviewWindow::session;
        if (id.ends_with("-10080")) return PreviewWindow::weekly;
    } else {
        if (id.ends_with("/5h")) return PreviewWindow::session;
        if (id.ends_with("/weekly")) return PreviewWindow::weekly;
    }
    return PreviewWindow::other;
}

std::array<const Bucket*, 2> preview_buckets(size_t provider, const Usage& usage, int64_t now) {
    std::array<const Bucket*, 2> windows{};
    for (const auto& bucket : usage.buckets) {
        const auto window = preview_window(provider, bucket.id);
        if (window == PreviewWindow::other) continue;
        auto& selected = windows[window == PreviewWindow::session ? 0 : 1];
        if (!selected || std::pair{bucket.used, bucket.reset > now} >
                         std::pair{selected->used, selected->reset > now}) selected = &bucket;
    }
    if (!windows[0]) windows[0] = std::exchange(windows[1], nullptr);
    if (!windows[0]) windows[0] = displayed_bucket(usage);
    return windows;
}

class App {
    struct Worker {
        App* app{};
        size_t provider{};
        PTP_WORK work{};
        bool busy{};
        Usage result;
    };

    Storage storage_;
    Settings settings_ = storage_.load_settings();
    State state_ = storage_.load_state();
    std::array<Worker, provider_count> workers_;
    Overlay overlay_;
    Panels panels_;
    HWND window_{};
    HICON icon_{};
    HANDLE cancel_{};
    bool icon_added_{};
    bool locked_{};
    bool suspended_{};
    bool closing_{};
    UINT taskbar_created_{};
    ULONGLONG resume_at_{};
    ULONGLONG manual_at_{};
    ULONGLONG notification_at_{};
    int64_t details_updated_{};
    std::wstring tooltip_;
    std::wstring manual_status_;

    static void CALLBACK fetch(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
        auto& worker = *static_cast<Worker*>(context);
        worker.result = fetch_usage(worker.provider, worker.app->cancel_);
        PostMessageW(worker.app->window_, worker_done, worker.provider, 0);
    }

    bool paused() const { return locked_ || suspended_ || (resume_at_ && GetTickCount64() < resume_at_); }

    void update_schedule(bool manual = false, bool resumed = false) {
        if (paused() || closing_) return;
        const auto now = now_seconds();
        std::array<PTP_WORK, provider_count> queued{};
        size_t count = 0;
        for (auto& worker : workers_) {
            if (!worker.work || worker.busy) continue;
            auto& attempt = state_.attempts[worker.provider];
            if (attempt.blocked_until > now) continue;
            const auto minimum = manual || resumed ? manual_cooldown : settings_.interval * 60;
            if (attempt.started <= now && now - attempt.started < minimum) continue;
            attempt.started = now;
            worker.busy = true;
            queued[count++] = worker.work;
        }
        if (!count) return;
        storage_.save(state_);
        for (size_t i = 0; i < count; ++i) SubmitThreadpoolWork(queued[i]);
    }

    void consume(size_t provider) {
        auto& worker = workers_[provider];
        WaitForThreadpoolWorkCallbacks(worker.work, FALSE);
        worker.busy = false;
        auto result = std::move(worker.result);
        auto& current = state_.usage[provider];
        auto& attempt = state_.attempts[provider];
        if (result.issue == Issue::network || result.issue == Issue::rate_limit ||
            result.issue == Issue::timeout || result.issue == Issue::codex_timeout ||
            (provider == antigravity && result.issue == Issue::cli)) {
            attempt.failures = std::min(10, attempt.failures + 1);
            const auto wait = std::min(3600, settings_.interval * 60 * (1 << attempt.failures));
            attempt.blocked_until = now_seconds() + std::max<int64_t>(result.retry_after, wait);
        } else {
            attempt.failures = 0;
            attempt.blocked_until = 0;
        }
        if ((!result.buckets.empty() || (result.issue == Issue::no_quota && current.buckets.empty())) &&
            (result.source != Source::session || result.fetched >= current.fetched)) {
            current = std::move(result);
        } else {
            current.issue = result.issue;
            current.local_day = std::move(result.local_day);
            current.local_messages = result.local_messages;
        }
        storage_.save(state_);
        draw(true);
        notify();
    }

    Labels labels() const {
        Labels result;
        result.refreshing = std::ranges::any_of(workers_, &Worker::busy);
        const auto now = now_seconds();
        for (size_t i = 0; i < provider_count; ++i) {
            const auto& current = state_.usage[i];
            const auto buckets = preview_buckets(i, current, now);
            if (current.issue == Issue::login || !buckets[0]) {
                result.rows[i][0] = {current.issue == Issue::login ? L"!" : L"—", {}, false, true};
                continue;
            }
            for (size_t j = 0; j < buckets.size() && buckets[j]; ++j) {
                const auto& bucket = *buckets[j];
                auto& row = result.rows[i][j];
                row.stale = is_stale(current, bucket, settings_.interval, now);
                row.warning = bucket.used + 0.0000001 >= settings_.limit(i);
                row.over_pace = !row.stale && preview_window(i, bucket.id) == PreviewWindow::weekly &&
                                weekly_pace_exceeded(bucket.used, bucket.reset, now);
                row.value = std::to_wstring(percent(bucket.used)) + (row.stale ? L"%·" : L"%");
                row.remaining = compact_reset_remaining(bucket.reset, now);
            }
        }
        return result;
    }

    NOTIFYICONDATAW icon_data() const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window_;
        data.uID = 1;
        return data;
    }

    void update_icon(const std::wstring& tooltip) {
        if (icon_added_ && tooltip == tooltip_) return;
        auto data = icon_data();
        data.uFlags = NIF_TIP | NIF_SHOWTIP;
        if (!icon_added_) {
            data.uFlags |= NIF_ICON | NIF_MESSAGE;
            data.hIcon = icon_ ? icon_ : LoadIconW(nullptr, IDI_APPLICATION);
            data.uCallbackMessage = tray_event;
        }
        wcsncpy_s(data.szTip, tooltip.c_str(), _TRUNCATE);
        if (!Shell_NotifyIconW(icon_added_ ? NIM_MODIFY : NIM_ADD, &data)) {
            icon_added_ = false;
            return;
        }
        if (!icon_added_) {
            data.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &data);
            icon_added_ = true;
        }
        tooltip_ = tooltip;
    }

    void draw(bool refresh_panel = false) {
        const auto current = labels();
        overlay_.update(current, settings_);
        update_icon(current.tooltip());
        const auto now = now_seconds();
        if (refresh_panel || now - details_updated_ >= 20) {
            panels_.update(state_.usage, manual_status_);
            details_updated_ = now;
        }
    }

    void notify() {
        const auto tick = GetTickCount64();
        if (paused() || !icon_added_ || tick < notification_at_) return;
        const auto now = now_seconds();
        for (size_t provider = 0; provider < provider_count; ++provider) {
            const auto& current = state_.usage[provider];
            const bool fresh = current.fetched + settings_.interval * 60 + 40 >= now &&
                               (current.issue == Issue::none || current.source == Source::session);
            if (!fresh) continue;
            for (const auto& bucket : current.buckets) {
                if (bucket.reset <= now || bucket.used + 0.0000001 < settings_.limit(provider)) continue;
                auto& keys = state_.notified[provider];
                const auto previous = keys.find(bucket.id);
                if (previous != keys.end() && previous->second >= bucket.reset) continue;
                const auto old = previous == keys.end() ? 0 : previous->second;
                keys[bucket.id] = bucket.reset;
                auto data = icon_data();
                data.uFlags = NIF_INFO;
                data.dwInfoFlags = NIIF_WARNING;
                const auto text = std::format(L"{}  {}% · {}", bucket.name, percent(bucket.used),
                                              reset_remaining(bucket.reset, now));
                wcsncpy_s(data.szInfoTitle, provider_names[provider], _TRUNCATE);
                wcsncpy_s(data.szInfo, text.c_str(), _TRUNCATE);
                // Commit before delivery to prevent replay across an interrupted shutdown.
                const bool saved = storage_.save(state_);
                if (saved && Shell_NotifyIconW(NIM_MODIFY, &data)) {
                    notification_at_ = tick + 15000;
                } else {
                    if (old) keys[bucket.id] = old;
                    else keys.erase(bucket.id);
                    if (saved) storage_.save(state_);
                    notification_at_ = tick + 5000;
                }
                return;
            }
        }
    }

    void manual_refresh() {
        const auto tick = GetTickCount64();
        if (paused()) {
            manual_status_ = L"復帰後に更新する。";
        } else if (manual_at_ && tick - manual_at_ < manual_cooldown * 1000) {
            const auto remaining = (manual_cooldown * 1000 - (tick - manual_at_) + 999) / 1000;
            manual_status_ = std::format(L"手動更新はあと {}秒で使える。", remaining);
        } else {
            const auto now = now_seconds();
            const bool can_run = std::ranges::any_of(workers_, [&](const Worker& worker) {
                const auto& attempt = state_.attempts[worker.provider];
                return worker.work && !worker.busy && attempt.blocked_until <= now &&
                       (attempt.started > now || now - attempt.started >= manual_cooldown);
            });
            if (can_run) {
                manual_at_ = tick;
                manual_status_ = {};
                update_schedule(true);
            } else {
                manual_status_ = L"更新中、または再試行まで待機中。";
            }
        }
        draw(true);
    }

    RECT anchor(bool prefer_tray = false) const {
        const auto overlay = overlay_.bounds();
        if (!prefer_tray && !IsRectEmpty(&overlay)) return overlay;
        NOTIFYICONIDENTIFIER identifier{};
        identifier.cbSize = sizeof(identifier);
        identifier.hWnd = window_;
        identifier.uID = 1;
        RECT rect{};
        if (SUCCEEDED(Shell_NotifyIconGetRect(&identifier, &rect))) return rect;
        return taskbar_rect();
    }

    bool apply(const Settings& settings) {
        if (!storage_.save(settings)) {
            MessageBoxW(GetForegroundWindow(), L"設定を保存できなかった。", app_name, MB_OK | MB_ICONWARNING);
            return false;
        }
        settings_ = settings;
        draw(true);
        notify();
        return true;
    }

    void menu(POINT point) {
        if (point.x == -1 && point.y == -1) GetCursorPos(&point);
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, menu_refresh, L"今すぐ更新");
        AppendMenuW(menu, MF_STRING, menu_mode, settings_.tray ? L"タスクバーに表示" : L"トレイだけ表示");
        AppendMenuW(menu, MF_STRING, menu_settings, L"設定");
        AppendMenuW(menu, MF_STRING | (startup_enabled() ? MF_CHECKED : MF_UNCHECKED), menu_autorun,
                    L"ログオン時に自動起動");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, menu_exit, L"終了");
        SetForegroundWindow(window_);
        const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
                                           point.x, point.y, 0, window_, nullptr);
        DestroyMenu(menu);
        PostMessageW(window_, WM_NULL, 0, 0);
        switch (choice) {
            case menu_refresh: manual_refresh(); break;
            case menu_mode: {
                auto updated = settings_;
                updated.tray = !updated.tray;
                apply(updated);
                break;
            }
            case menu_settings: panels_.open_settings(settings_, anchor()); break;
            case menu_autorun:
                if (!set_startup(!startup_enabled()))
                    MessageBoxW(window_, L"自動起動の設定を変更できなかった。", app_name, MB_OK | MB_ICONWARNING);
                break;
            case menu_exit: PostMessageW(window_, WM_CLOSE, 0, 0); break;
        }
    }

    void resume() { resume_at_ = GetTickCount64() + 4000; }

    void tick() {
        const bool resumed = resume_at_ && !paused();
        if (resumed) resume_at_ = 0;
        if (settings_.tray || !locked_) draw();
        update_schedule(false, resumed);
        notify();
    }

    LRESULT message(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == taskbar_created_) { icon_added_ = false; draw(); return 0; }
        switch (message) {
            case WM_TIMER: tick(); return 0;
            case WM_SETTINGCHANGE:
            case WM_THEMECHANGED:
            case WM_DISPLAYCHANGE:
            case WM_DPICHANGED:
                overlay_.invalidate();
                draw(true);
                return 0;
            case WM_WTSSESSION_CHANGE:
                if (wparam == WTS_SESSION_LOCK) locked_ = true;
                if (wparam == WTS_SESSION_UNLOCK) { locked_ = false; resume(); }
                return 0;
            case WM_POWERBROADCAST:
                if (wparam == PBT_APMSUSPEND) suspended_ = true;
                if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) {
                    suspended_ = false;
                    resume();
                }
                return TRUE;
            case worker_done: if (!closing_ && wparam < provider_count) consume(wparam); return 0;
            case bar_open:
                panels_.toggle_details(anchor());
                draw();
                return 0;
            case bar_menu: menu({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}); return 0;
            case bar_offset: {
                auto updated = settings_;
                updated.offset = std::clamp(updated.offset + static_cast<int>(wparam), -2000, 0);
                apply(updated);
                return 0;
            }
            case bar_refresh:
            case panel_refresh: manual_refresh(); return 0;
            case panel_settings: panels_.open_settings(settings_, anchor()); return 0;
            case panel_apply: return apply(*reinterpret_cast<const Settings*>(lparam));
            case tray_event:
                if (LOWORD(lparam) == NIN_SELECT || LOWORD(lparam) == NIN_KEYSELECT ||
                    LOWORD(lparam) == NIN_BALLOONUSERCLICK) panels_.toggle_details(anchor(true));
                if (LOWORD(lparam) == WM_CONTEXTMENU) menu({GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)});
                return 0;
            case WM_CLOSE:
                closing_ = true;
                PostQuitMessage(0);
                return 0;
            case WM_QUERYENDSESSION: return TRUE;
            case WM_ENDSESSION:
                if (wparam) { closing_ = true; PostQuitMessage(0); }
                return 0;
        }
        return DefWindowProcW(window_, message, wparam, lparam);
    }

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            auto* app = static_cast<App*>(cs->lpCreateParams);
            app->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        return app ? app->message(message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
    }

public:
    ~App() {
        closing_ = true;
        if (cancel_) SetEvent(cancel_);
        if (window_) {
            KillTimer(window_, tick_timer);
            WTSUnRegisterSessionNotification(window_);
            auto data = icon_data();
            Shell_NotifyIconW(NIM_DELETE, &data);
        }
        for (auto& worker : workers_) {
            if (!worker.work) continue;
            WaitForThreadpoolWorkCallbacks(worker.work, TRUE);
            CloseThreadpoolWork(worker.work);
        }
        if (cancel_) CloseHandle(cancel_);
        if (icon_) DestroyIcon(icon_);
        if (window_) DestroyWindow(window_);
    }

    int run(HINSTANCE instance) {
        WNDCLASSW window_class{};
        window_class.hInstance = instance;
        window_class.lpfnWndProc = procedure;
        window_class.lpszClassName = L"AgentUsageBar.Controller";
        taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
        if (!RegisterClassW(&window_class)) return 1;
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, window_class.lpszClassName, app_name, WS_POPUP,
                                  0, 0, 0, 0, nullptr, nullptr, instance, this);
        if (!window_) return 1;
        overlay_.create(instance, window_);
        overlay_.update(labels(), settings_);
        cancel_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        for (size_t i = 0; i < provider_count; ++i) {
            auto& worker = workers_[i];
            worker.app = this;
            worker.provider = i;
            worker.work = CreateThreadpoolWork(fetch, &worker, nullptr);
        }
        icon_ = create_icon();
        panels_.create(instance, window_);
        WTSRegisterSessionNotification(window_, NOTIFY_FOR_THIS_SESSION);
        if (!SetTimer(window_, tick_timer, 500, nullptr)) return 1;
        tick();
        MSG event{};
        BOOL received{};
        while ((received = GetMessageW(&event, nullptr, 0, 0)) > 0) {
            if (panels_.translate(event)) continue;
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        return received < 0 ? 1 : static_cast<int>(event.wParam);
    }
};

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    if (std::wstring_view(arguments) == L"--claude-statusline") return record_claude_statusline();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto singleton = CreateMutexW(nullptr, FALSE, L"Local\\agent-usage-bar-release.instance");
    if (!singleton) return 1;
    const bool exists = GetLastError() == ERROR_ALREADY_EXISTS;
    const int result = exists ? 0 : App{}.run(instance);
    CloseHandle(singleton);
    return result;
}
