#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "core/Config.h"
#include "ocr/NameMatcher.h"
#include "price/PriceCache.h"
#include "price/ResolvedPrice.h"

class PriceService
{
public:
    void Apply(const AppConfig& config);
    void Tick(const AppConfig& config);
    void ForceRefresh(const AppConfig& config);

    PriceStatus Status() const;

    ResolvedPrice Resolve(const std::string& rawName, int quantity);

    double DivineRate() const;
    std::uint64_t Version() const;

private:
    PriceCache cache_;

    std::mutex namesMutex_;
    std::shared_ptr<const NameMatcher> names_;
    std::uint64_t namesVersion_ = 0;
    std::unordered_map<std::string, ResolvedPrice> resolvedNames_;

    std::chrono::steady_clock::time_point lastRefreshCheck_{};
    std::string configuredLeague_;
    bool leagueChanged_ = false;
    bool forcePending_ = false;
};
