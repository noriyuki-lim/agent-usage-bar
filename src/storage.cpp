#include "storage.h"
#include "json.h"

#include <shlobj.h>
#include <format>

bool replace_file(const std::filesystem::path& path, const std::string& text) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error || text.size() > MAXDWORD) return false;
    auto staging = path;
    staging += std::format(L".{}.tmp", GetCurrentProcessId());
    auto file = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    const bool complete = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                          written == text.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (complete && MoveFileExW(staging.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(staging.c_str());
    return false;
}

namespace {

json::Value load_file(const std::filesystem::path& path) {
    try { return json::parse(read_file(path)); }
    catch (const std::runtime_error&) { return {}; }
}

int integer(const json::Value& value, int fallback, int low, int high) {
    const auto number = value.num(fallback);
    return number >= low && number <= high && std::trunc(number) == number ? static_cast<int>(number) : fallback;
}

int64_t stamp(const json::Value& value) {
    const auto number = value.num(0);
    return number > 0 && number < 253402300800 ? static_cast<int64_t>(number) : 0;
}

}

Storage::Storage() {
    PWSTR path{};
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &path))) {
        directory_ = std::filesystem::path(path) / L"agent-usage-bar-release";
        CoTaskMemFree(path);
    }
}

Settings Storage::load_settings() const {
    Settings settings;
    if (directory_.empty()) return settings;
    const auto root = load_file(directory_ / L"config.json");
    settings.interval = integer(root["interval_minutes"], settings.interval, 2, 30);
    settings.offset = integer(root["offset_dip"], settings.offset, -2000, 2000);
    settings.tray = root["mode"].str() == "tray";
    settings.threshold = integer(root["threshold"], settings.threshold, 0, 100);
    for (size_t i = 0; i < provider_count; ++i)
        settings.overrides[i] = integer(root["thresholds"][provider_ids[i]], -1, -1, 100);
    return settings;
}

State Storage::load_state() const {
    State state;
    if (directory_.empty()) return state;
    const auto root = load_file(directory_ / L"state.json");
    for (size_t i = 0; i < provider_count; ++i) {
        const auto& data = root[provider_ids[i]];
        auto& usage = state.usage[i];
        usage.fetched = stamp(data["fetched"]);
        usage.source = static_cast<Source>(integer(data["source"], 0, 0, static_cast<int>(Source::cache)));
        usage.issue = static_cast<Issue>(integer(data["issue"], static_cast<int>(Issue::starting),
                                                 0, static_cast<int>(Issue::codex_timeout)));
        for (const auto& bucket : data["buckets"].array()) {
            const auto id = bucket["id"].str();
            const auto name = widen(bucket["name"].str());
            const auto used = bucket["used"].num();
            if (!id.empty() && !name.empty() && used >= 0 && used <= 100)
                usage.buckets.push_back({std::string(id), name, used, stamp(bucket["reset"]), bucket["primary"].num() == 1});
        }
        if (usage.buckets.empty() && usage.issue != Issue::no_quota) usage.source = Source::none;
        for (const auto& item : data["notified"].array()) {
            const auto id = item["id"].str();
            const auto reset = stamp(item["reset"]);
            if (!id.empty() && reset) state.notified[i].emplace(id, reset);
        }
        auto& attempt = state.attempts[i];
        attempt.started = stamp(data["started"]);
        attempt.blocked_until = stamp(data["blocked_until"]);
        attempt.failures = integer(data["failures"], 0, 0, 10);
    }
    return state;
}

bool Storage::save(const Settings& settings) const {
    if (directory_.empty()) return false;
    std::string text = std::format(
        "{{\n  \"interval_minutes\": {},\n  \"offset_dip\": {},\n  \"mode\": \"{}\",\n  \"threshold\": {},\n  \"thresholds\": {{",
        settings.interval, settings.offset, settings.tray ? "tray" : "overlay", settings.threshold);
    for (size_t i = 0; i < provider_count; ++i)
        text += std::format("{}\"{}\": {}", i ? ", " : "", provider_ids[i], settings.overrides[i]);
    return replace_file(directory_ / L"config.json", text + "}\n}\n");
}

bool Storage::save(const State& state) const {
    if (directory_.empty()) return false;
    std::string text = "{\n";
    for (size_t i = 0; i < provider_count; ++i) {
        const auto& usage = state.usage[i];
        const auto& attempt = state.attempts[i];
        text += std::format("{}  \"{}\": {{\n    \"fetched\": {}, \"source\": {}, \"issue\": {},\n"
                            "    \"started\": {}, \"blocked_until\": {}, \"failures\": {},\n    \"buckets\": [",
                            i ? ",\n" : "", provider_ids[i], usage.fetched, static_cast<int>(usage.source), static_cast<int>(usage.issue),
                            attempt.started, attempt.blocked_until, attempt.failures);
        bool comma = false;
        for (const auto& bucket : usage.buckets) {
            text += std::format("{}\n      {{\"id\": {}, \"name\": {}, \"used\": {}, \"reset\": {}, \"primary\": {}}}",
                                comma ? "," : "", json::quote(bucket.id), json::quote(narrow(bucket.name)),
                                bucket.used, bucket.reset, bucket.primary ? 1 : 0);
            comma = true;
        }
        text += "\n    ],\n    \"notified\": [";
        comma = false;
        for (const auto& [id, reset] : state.notified[i]) {
            text += std::format("{}{{\"id\": {}, \"reset\": {}}}", comma ? ", " : "", json::quote(id), reset);
            comma = true;
        }
        text += "]\n  }";
    }
    return replace_file(directory_ / L"state.json", text + "\n}\n");
}
