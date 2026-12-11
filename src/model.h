#pragma once

#include <windows.h>
#include <array>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

inline constexpr size_t provider_count = 3;
inline constexpr size_t claude = 0, codex = 1, antigravity = 2;
inline constexpr std::array provider_ids{"claude", "codex", "antigravity"};
inline constexpr std::array provider_names{L"Claude Code", L"Codex", L"Antigravity"};
inline constexpr std::wstring_view antigravity_group_separator = L" · ";

enum class Source { none, api, session, cli, cache };
enum class Issue { none, starting, login, network, rate_limit, response, cli, timeout, no_quota, forbidden, claude_statusline, codex_cli, codex_timeout };

struct Bucket {
    std::string id;
    std::wstring name;
    double used{};
    int64_t reset{};
    bool primary{};
};

struct Usage {
    std::vector<Bucket> buckets;
    int64_t fetched{};
    Source source{};
    Issue issue{};
    int64_t retry_after{};
    std::string local_day;
    double local_messages{-1};
};

struct Settings {
    int interval{5};
    int offset{};
    bool tray{};
    int threshold{80};
    std::array<int, provider_count> overrides{-1, -1, -1};

    int limit(size_t provider) const {
        return overrides[provider] < 0 ? threshold : overrides[provider];
    }
};

inline int64_t now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

inline int percent(double used) {
    return static_cast<int>(std::round(std::clamp(used, 0.0, 100.0)));
}

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);
std::filesystem::path environment_path(const wchar_t* name);
std::string read_file(const std::filesystem::path& path, size_t max_size = 1024 * 1024);
int64_t iso_time(std::string_view text);
LOGFONTW system_ui_font(UINT dpi);
std::wstring reset_remaining(int64_t stamp, int64_t now);
std::wstring compact_reset_remaining(int64_t stamp, int64_t now);
bool weekly_pace_exceeded(double used, int64_t reset, int64_t now);
