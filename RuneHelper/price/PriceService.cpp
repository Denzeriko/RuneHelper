#include "price/PriceService.h"

#include <chrono>

namespace
{
constexpr std::chrono::seconds kRefreshCheckInterval{ 10 };
}

void PriceService::Apply(const AppConfig& config)
{
    cache_.SetRefreshMinutes(config.priceRefreshMinutes);
    cache_.SetLeague(config.priceLeague);
    configuredLeague_ = config.priceLeague;

    if ((config.ocrEnabled && config.priceSearchEnabled) || config.currencyClipboardPriceEnabled)
        cache_.RefreshIfNeeded();
}

void PriceService::Tick(const AppConfig& config)
{
    cache_.SetRefreshMinutes(config.priceRefreshMinutes);
    if (configuredLeague_ != config.priceLeague)
    {
        cache_.SetLeague(config.priceLeague);
        configuredLeague_ = config.priceLeague;
        leagueChanged_ = true;
    }

    if (forcePending_ && !cache_.IsRefreshInProgress())
    {
        forcePending_ = false;
        leagueChanged_ = false;
        cache_.ForceRefreshAsync();
        lastRefreshCheck_ = std::chrono::steady_clock::now();
        return;
    }

    if (!(config.ocrEnabled && config.priceSearchEnabled) && !config.currencyClipboardPriceEnabled)
        return;

    const auto now = std::chrono::steady_clock::now();

    if (leagueChanged_)
    {
        if (cache_.IsRefreshInProgress())
            return;
        leagueChanged_ = false;
    }
    else if (now - lastRefreshCheck_ < kRefreshCheckInterval)
        return;

    lastRefreshCheck_ = now;
    cache_.RefreshIfNeeded();
}

void PriceService::ForceRefresh(const AppConfig& config)
{
    cache_.SetRefreshMinutes(config.priceRefreshMinutes);
    if (configuredLeague_ != config.priceLeague)
    {
        cache_.SetLeague(config.priceLeague);
        configuredLeague_ = config.priceLeague;
        leagueChanged_ = true;
    }
    if (leagueChanged_ && cache_.IsRefreshInProgress())
        forcePending_ = true;
    else
        cache_.ForceRefreshAsync();
}

PriceStatus PriceService::Status() const
{
    return cache_.Status();
}

std::shared_ptr<const PriceSnapshot> PriceService::Snapshot(PriceStatus* status) const
{
    return cache_.Snapshot(status);
}

std::uint64_t PriceService::Version() const
{
    return cache_.Version();
}
