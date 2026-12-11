#pragma once

#include "model.h"
#include <map>

bool replace_file(const std::filesystem::path& path, const std::string& text);

struct Attempt {
    int64_t started{};
    int64_t blocked_until{};
    int failures{};
};

struct State {
    std::array<Usage, provider_count> usage;
    std::array<Attempt, provider_count> attempts;
    std::array<std::map<std::string, int64_t, std::less<>>, provider_count> notified;
};

class Storage {
    std::filesystem::path directory_;

public:
    Storage();
    Settings load_settings() const;
    State load_state() const;
    bool save(const Settings& settings) const;
    bool save(const State& state) const;
};
