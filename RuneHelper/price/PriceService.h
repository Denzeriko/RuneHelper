#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "core/Config.h"
#include "price/PriceCache.h"

class PriceService
{
public:
    void Apply(const AppConfig& config);
    void Tick(const AppConfig& config);
    void ForceRefresh(const AppConfig& config);

    PriceStatus Status() const;

    std::shared_ptr<const PriceSnapshot> Snapshot(PriceStatus* status = nullptr) const;
    std::uint64_t Version() const;

private:
    PriceCache cache_;

    std::chrono::steady_clock::time_point lastRefreshCheck_{};
    std::string configuredLeague_;
    bool leagueChanged_ = false;
    bool forcePending_ = false;
};
