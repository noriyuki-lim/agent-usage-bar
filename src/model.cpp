#include "model.h"

#include <charconv>
#include <format>
#include <fstream>

std::wstring widen(std::string_view text) {
    if (text.empty()) return {};
    const auto size = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    std::wstring output(length, L'\0');
    if (length) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, output.data(), length);
    return output;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const auto size = static_cast<int>(text.size());
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr);
    std::string output(length, '\0');
    if (length) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, output.data(), length, nullptr, nullptr);
    return output;
}

std::filesystem::path environment_path(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    if (!length || length >= size) return {};
    value.resize(length);
    return value;
}

std::string read_file(const std::filesystem::path& path, size_t max_size) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto end = file.tellg();
    if (end <= 0 || static_cast<uint64_t>(end) > max_size) return {};
    std::string text(static_cast<size_t>(end), '\0');
    file.seekg(0);
    if (!file.read(text.data(), static_cast<std::streamsize>(text.size()))) return {};
    return text;
}

int64_t iso_time(std::string_view text) {
    using namespace std::chrono;
    if (text.size() < 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':') return 0;
    const auto field = [text](size_t index, size_t count) {
        int value{};
        const auto* start = text.data() + index;
        auto [end, error] = std::from_chars(start, start + count, value);
        return error == std::errc{} && end == start + count && value >= 0 ? value : -1;
    };
    const auto date = year(field(0, 4)) / month(field(5, 2)) / day(field(8, 2));
    const int hour = field(11, 2), minute = field(14, 2), second = field(17, 2);
    if (!date.ok() || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return 0;
    size_t zone = 19;
    if (text[zone] == '.') {
        ++zone;
        while (zone < text.size() && text[zone] >= '0' && text[zone] <= '9') ++zone;
        if (zone == 20) return 0;
    }
    if (zone >= text.size()) return 0;
    int offset = 0;
    if (text[zone] != 'Z' || zone + 1 != text.size()) {
        if (zone + 6 != text.size() || (text[zone] != '+' && text[zone] != '-') || text[zone + 3] != ':') return 0;
        const int hours_offset = field(zone + 1, 2), minutes_offset = field(zone + 4, 2);
        if (hours_offset < 0 || hours_offset > 23 || minutes_offset < 0 || minutes_offset > 59) return 0;
        offset = (text[zone] == '-' ? -1 : 1) * (hours_offset * 60 + minutes_offset);
    }
    return duration_cast<seconds>(sys_days(date).time_since_epoch() + hours(hour) +
                                  minutes(minute - offset) + seconds(second)).count();
}

LOGFONTW system_ui_font(UINT dpi) {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi))
        return metrics.lfMessageFont;
    LOGFONTW fallback{};
    fallback.lfHeight = -MulDiv(12, dpi, 96);
    fallback.lfWeight = FW_NORMAL;
    wcscpy_s(fallback.lfFaceName, L"Segoe UI");
    return fallback;
}

std::wstring reset_remaining(int64_t stamp, int64_t now) {
    if (stamp <= 0) return L"リセット時刻なし";
    if (stamp <= now) return L"リセット予定時刻を経過";
    const auto minutes = (stamp - now + 59) / 60;
    if (minutes < 60) return std::format(L"残り {}分", minutes);
    if (minutes < 1440) return std::format(L"残り {}時間{}分", minutes / 60, minutes % 60);
    return std::format(L"残り {}日{}時間", minutes / 1440, minutes % 1440 / 60);
}

std::wstring compact_reset_remaining(int64_t stamp, int64_t now) {
    if (stamp <= 0 || stamp <= now) return {};
    const auto seconds = stamp - now;
    if (seconds >= 86400) return std::format(L"{}d{}h", seconds / 86400, seconds % 86400 / 3600);
    const auto minutes = std::min<int64_t>((seconds + 59) / 60, 1439);
    return std::format(L"{}:{:02}", minutes / 60, minutes % 60);
}

bool weekly_pace_exceeded(double used, int64_t reset, int64_t now) {
    constexpr int64_t week = 7 * 24 * 60 * 60;
    constexpr double margin = 5;
    const auto remaining = reset - now;
    if (remaining <= 0 || remaining > week) return false;
    const auto elapsed = 100.0 * (week - remaining) / week;
    return used >= elapsed + margin;
}
