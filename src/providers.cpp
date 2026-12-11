#include "providers.h"
#include "json.h"

#include "storage.h"
#include <shlobj.h>
#include <fstream>
#include <format>
#include <memory>
#include <optional>

namespace {

constexpr size_t response_limit = 1024 * 1024;
constexpr int64_t max_epoch = 253402300799;

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;
json::Value parse_file(const std::filesystem::path& path) {
    try { return json::parse(read_file(path)); }
    catch (const std::runtime_error&) { return {}; }
}

int64_t epoch(const json::Value& value) {
    const auto stamp = value.num(0);
    return stamp > 0 && stamp <= max_epoch ? static_cast<int64_t>(stamp) : iso_time(value.str());
}

void add_bucket(Usage& usage, std::string id, std::wstring name, double used, int64_t reset, bool primary) {
    if (used < 0 || id.empty() || name.empty()) return;
    usage.buckets.push_back({std::move(id), std::move(name), std::min(used, 100.0), reset, primary});
}

std::filesystem::path claude_statusline_path() {
    auto folder = environment_path(L"CLAUDE_CONFIG_DIR");
    if (folder.empty()) {
        const auto home = environment_path(L"USERPROFILE");
        if (home.empty()) return {};
        folder = home / L".claude";
    }
    return folder / L"agent-usage-bar-statusline.json";
}

struct SpendPeriod {
    std::string_view id;
    const wchar_t* label;
};

const SpendPeriod* spend_period(const json::Value& spend) {
    static constexpr std::array periods{
        SpendPeriod{"daily", L"日次支出上限"},
        SpendPeriod{"weekly", L"週次支出上限"},
        SpendPeriod{"monthly", L"月次支出上限"}
    };
    const auto found = std::ranges::find(periods, spend["period"].str(), &SpendPeriod::id);
    return found == periods.end() ? nullptr : &*found;
}

Usage claude_statusline_limits(const json::Value& limits) {
    Usage usage;
    add_bucket(usage, "five_hour", L"5時間枠", limits["five_hour"]["used_percentage"].num(),
               epoch(limits["five_hour"]["resets_at"]), true);
    add_bucket(usage, "seven_day", L"7日間枠", limits["seven_day"]["used_percentage"].num(),
               epoch(limits["seven_day"]["resets_at"]), false);
    if (usage.buckets.empty()) {
        const auto& spend = limits["spend_limit"];
        const auto* period = spend_period(spend);
        auto percentage = spend["used_percentage"].num();
        if (percentage < 0) {
            const auto used = spend["used_usd"].num();
            const auto limit = spend["limit_usd"].num();
            if (used >= 0 && limit > 0) percentage = 100 * (std::min(used, limit) / limit);
        }
        add_bucket(usage, "spend_limit", period ? period->label : L"支出上限", percentage,
                   epoch(spend["resets_at"]), true);
    }
    return usage;
}

Usage claude_usage() {
    const auto path = claude_statusline_path();
    const auto sample = path.empty() ? json::Value{} : parse_file(path);
    auto usage = claude_statusline_limits(sample["rate_limits"]);
    usage.fetched = epoch(sample["fetched"]);
    if (!usage.fetched || usage.fetched > now_seconds()) {
        usage = {};
        usage.issue = Issue::claude_statusline;
    } else {
        usage.source = Source::session;
        usage.issue = usage.buckets.empty() ? Issue::no_quota : Issue::none;
    }
    return usage;
}

std::wstring find_executable(const wchar_t* name) {
    // An explicit PATH keeps the current directory out of the search.
    const auto path = environment_path(L"PATH").wstring();
    if (path.empty()) return {};
    std::wstring executable(32768, L'\0');
    const DWORD length = SearchPathW(path.c_str(), name, nullptr, static_cast<DWORD>(executable.size()),
                                     executable.data(), nullptr);
    if (!length || length >= executable.size()) return {};
    executable.resize(length);
    return executable;
}

std::wstring find_codex() {
    const auto local = environment_path(L"LOCALAPPDATA");
    if (!local.empty()) {
        const auto installed = local / L"Programs" / L"OpenAI" / L"Codex" / L"bin" / L"codex.exe";
        if (GetFileAttributesW(installed.c_str()) != INVALID_FILE_ATTRIBUTES) return installed.wstring();
    }
    const auto roaming = environment_path(L"APPDATA");
    if (!roaming.empty()) {
        const auto packages = roaming / L"npm" / L"node_modules" / L"@openai";
        const auto vendor_binary = std::filesystem::path(L"vendor") / L"x86_64-pc-windows-msvc" / L"bin" / L"codex.exe";
        for (const auto& package : {packages / L"codex-win32-x64",
                                    packages / L"codex" / L"node_modules" / L"@openai" / L"codex-win32-x64",
                                    packages / L"codex"}) {
            const auto installed = package / vendor_binary;
            if (GetFileAttributesW(installed.c_str()) != INVALID_FILE_ATTRIBUTES) return installed.wstring();
        }
    }
    return find_executable(L"codex.exe");
}

std::wstring find_agy() {
    auto installed = environment_path(L"LOCALAPPDATA") / L"agy" / L"bin" / L"agy.exe";
    if (GetFileAttributesW(installed.c_str()) != INVALID_FILE_ATTRIBUTES) return installed.wstring();
    return find_executable(L"agy.exe");
}

struct CliReply { Issue issue; std::string text; };

CliReply run_cli(bool codex_server, HANDLE cancel) {
    const auto cli_issue = codex_server ? Issue::codex_cli : Issue::cli;
    Handle lock(CreateMutexW(nullptr, FALSE, codex_server ? L"Local\\agent-usage-bar.codex"
                                                         : L"Local\\agent-usage-bar.agy"));
    if (!lock) return {cli_issue, {}};
    const auto locked = WaitForSingleObject(lock.get(), 0);
    if (locked != WAIT_OBJECT_0 && locked != WAIT_ABANDONED) return {cli_issue, {}};
    struct Unlock {
        HANDLE handle;
        ~Unlock() { ReleaseMutex(handle); }
    } unlock{lock.get()};
    const auto path = codex_server ? find_codex() : find_agy();
    if (path.empty()) return {cli_issue, {}};

    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE input{}, output{};
    if (!CreatePipe(&input, &output, &inheritable, 0)) return {cli_issue, {}};
    Handle reader(input), writer(output);
    if (!SetHandleInformation(reader.get(), HANDLE_FLAG_INHERIT, 0)) return {cli_issue, {}};
    const auto null_file = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      &inheritable, OPEN_EXISTING, 0, nullptr);
    if (null_file == INVALID_HANDLE_VALUE) return {cli_issue, {}};
    Handle null_handle(null_file);
    Handle rpc_reader, rpc_writer;
    if (codex_server) {
        HANDLE read{}, write{};
        if (!CreatePipe(&read, &write, &inheritable, 0)) return {cli_issue, {}};
        rpc_reader.reset(read);
        rpc_writer.reset(write);
        if (!SetHandleInformation(rpc_writer.get(), HANDLE_FLAG_INHERIT, 0)) return {cli_issue, {}};
    }

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limit, sizeof(limit)))
        return {cli_issue, {}};
    SIZE_T attributes_size{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributes_size);
    std::vector<std::byte> attributes(attributes_size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &attributes_size)) return {cli_issue, {}};
    struct DeleteAttributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~DeleteAttributes() { DeleteProcThreadAttributeList(list); }
    } cleanup{list};
    const auto stdin_handle = codex_server ? rpc_reader.get() : null_handle.get();
    HANDLE inherited[]{writer.get(), null_handle.get(), rpc_reader.get()};
    const size_t inherited_count = codex_server ? 3 : 2;
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                   inherited_count * sizeof(HANDLE), nullptr, nullptr)) return {cli_issue, {}};

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = stdin_handle;
    startup.StartupInfo.hStdError = null_handle.get();
    startup.StartupInfo.hStdOutput = writer.get();
    startup.lpAttributeList = list;
    PROCESS_INFORMATION child{};
    auto command = L"\"" + path + L"\"" +
                   (codex_server ? L" app-server --listen stdio://" : L" -p \"/usage\" --output-format json --print-timeout 30s");
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                        &startup.StartupInfo, &child)) return {cli_issue, {}};
    Handle process(child.hProcess), thread(child.hThread);
    writer.reset();
    rpc_reader.reset();
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        TerminateProcess(process.get(), 1);
        WaitForSingleObject(process.get(), INFINITE);
        return {cli_issue, {}};
    }
    if (ResumeThread(thread.get()) == DWORD(-1)) return {cli_issue, {}};

    const auto send = [&](std::string_view message) {
        DWORD wrote{};
        return WriteFile(rpc_writer.get(), message.data(), static_cast<DWORD>(message.size()), &wrote, nullptr) &&
               wrote == message.size();
    };
    if (codex_server && !send(R"({"id":1,"method":"initialize","params":{"clientInfo":{"name":"agent-usage-bar","version":"0.1.1"}}})" "\n"))
        return {cli_issue, {}};

    const auto deadline = GetTickCount64() + (codex_server ? 12000 : 30000);
    size_t consumed = 0;
    std::string text;
    char buffer[8192];
    for (;;) {
        if (cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) return {cli_issue, {}};
        if (GetTickCount64() >= deadline) {
            TerminateJobObject(job.get(), 1);
            WaitForSingleObject(process.get(), INFINITE);
            return {codex_server ? Issue::codex_timeout : Issue::timeout, {}};
        }
        DWORD pending{}, read{};
        if (PeekNamedPipe(reader.get(), nullptr, 0, nullptr, &pending, nullptr) && pending) {
            if (!ReadFile(reader.get(), buffer, std::min<DWORD>(pending, sizeof(buffer)), &read, nullptr) ||
                text.size() + read > response_limit) return {Issue::response, {}};
            text.append(buffer, read);
            if (codex_server) {
                for (auto end = text.find('\n', consumed); end != std::string::npos;
                     end = text.find('\n', consumed)) {
                    const auto frame = text.substr(consumed, end - consumed);
                    consumed = end + 1;
                    try {
                        const auto message = json::parse(frame);
                        const auto id = message["id"].num();
                        if (id == 2) return {Issue::none, frame};
                        if (id == 1 && (!std::holds_alternative<json::Value::Object>(message["result"].data) ||
                            !send(R"({"method":"initialized"})" "\n" R"({"id":2,"method":"account/rateLimits/read"})" "\n")))
                            return {cli_issue, {}};
                    } catch (const std::runtime_error&) {}
                }
            }
            continue;
        }
        if (WaitForSingleObject(process.get(), 25) == WAIT_OBJECT_0) {
            if (PeekNamedPipe(reader.get(), nullptr, 0, nullptr, &pending, nullptr) && pending) continue;
            DWORD exit{};
            if (!GetExitCodeProcess(process.get(), &exit) || exit != 0) return {cli_issue, {}};
            return {codex_server ? cli_issue : Issue::none, std::move(text)};
        }
    }
}

Usage codex_usage(HANDLE cancel) {
    const auto reply = run_cli(true, cancel);
    Usage usage;
    usage.issue = reply.issue;
    if (reply.issue != Issue::none) return usage;
    const auto message = json::parse(reply.text);
    const auto& result = message["result"];
    auto* limits = &result["rateLimitsByLimitId"]["codex"];
    if (!std::holds_alternative<json::Value::Object>(limits->data)) limits = &result["rateLimits"];
    for (const auto* key : {"primary", "secondary"}) {
        const auto& window = (*limits)[key];
        const bool primary = std::string_view(key) == "primary";
        const auto minutes = window["windowDurationMins"].num();
        std::wstring name = primary ? L"短期枠" : L"長期枠";
        if (minutes == 300) name = L"5時間枠";
        if (minutes == 10080) name = L"7日間枠";
        std::string id = key;
        if (minutes > 0 && minutes <= 525600) id += "-" + std::to_string(static_cast<int>(minutes));
        add_bucket(usage, std::move(id), std::move(name), window["usedPercent"].num(),
                   epoch(window["resetsAt"]), primary);
    }
    if (usage.buckets.empty()) {
        usage.issue = Issue::codex_cli;
    } else {
        usage.source = Source::cli;
        usage.fetched = now_seconds();
    }
    return usage;
}

Usage antigravity_usage(HANDLE cancel) {
    const auto reply = run_cli(false, cancel);
    Usage usage;
    usage.issue = reply.issue;
    if (reply.issue != Issue::none) return usage;
    usage.issue = Issue::response;
    const auto root = json::parse(reply.text);
    for (const auto& group : root["command"]["data"]["groups"].array()) {
        const auto group_name = group["name"].str();
        if (group_name.empty()) continue;
        for (const auto& bucket : group["buckets"].array()) {
            const auto remaining = bucket["remaining_fraction"].num();
            const auto window = bucket["window"].str();
            const auto id = bucket["id"].str();
            if (remaining < 0 || remaining > 1 || id.empty()) continue;
            const bool primary = window == "5h" || window == "weekly";
            const std::wstring window_label = window == "5h" ? L"5時間枠" :
                                              window == "weekly" ? L"7日間枠" : widen(window);
            auto label = widen(group_name);
            label.append(antigravity_group_separator).append(window_label);
            add_bucket(usage, std::string(group_name) + "/" + std::string(id) + "/" + std::string(window),
                       std::move(label), (1.0 - remaining) * 100, epoch(bucket["reset_time"]), primary);
        }
    }
    if (!usage.buckets.empty()) {
        usage.issue = Issue::none;
        usage.source = Source::cli;
        usage.fetched = now_seconds();
    }
    return usage;
}

}

Usage fetch_usage(size_t provider, HANDLE cancel) {
    try {
        if (provider == antigravity) return antigravity_usage(cancel);
        return provider == claude ? claude_usage() : codex_usage(cancel);
    } catch (...) {
        Usage result;
        result.issue = Issue::response;
        return result;
    }
}

int record_claude_statusline() {
    try {
        const auto input = GetStdHandle(STD_INPUT_HANDLE);
        if (!input || input == INVALID_HANDLE_VALUE) return 1;
        std::string text;
        char buffer[4096];
        DWORD count{};
        while (ReadFile(input, buffer, sizeof(buffer), &count, nullptr) && count) {
            if (text.size() + count > response_limit) return 1;
            text.append(buffer, count);
        }
        const auto payload = json::parse(text);
        const auto& limits = payload["rate_limits"];
        // Skip startup frames before Claude has received its first API response.
        if (!std::holds_alternative<json::Value::Object>(limits.data) &&
            !std::holds_alternative<json::Value::Object>(payload["context_window"]["current_usage"].data))
            return 0;
        const auto usage = claude_statusline_limits(limits);
        auto sample = std::format("{{\"fetched\":{},\"rate_limits\":{{", now_seconds());
        bool comma = false;
        for (const auto& bucket : usage.buckets) {
            sample += std::format("{}\"{}\":{{\"used_percentage\":{},\"resets_at\":{}",
                                  comma ? "," : "", bucket.id, bucket.used, bucket.reset);
            if (bucket.id == "spend_limit") {
                if (const auto* period = spend_period(limits["spend_limit"]))
                    sample += std::format(",\"period\":\"{}\"", period->id);
            }
            sample += '}';
            comma = true;
        }
        sample += "}}";
        const auto path = claude_statusline_path();
        return !path.empty() && replace_file(path, sample) ? 0 : 1;
    } catch (...) {
        return 1;
    }
}
