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

ResolvedPrice PriceService::Resolve(const std::string& rawName, int quantity)
{
    std::lock_guard lock(namesMutex_);
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const auto version = cache_.Version();
        if (namesVersion_ != version)
        {
            names_.reset();
            resolvedNames_.clear();
            namesVersion_ = version;
        }

        if (const auto it = resolvedNames_.find(rawName); it != resolvedNames_.end())
        {
            ResolvedPrice resolved = it->second;
            if (cache_.Version() != version)
                continue;
            resolved.totalEx = resolved.unitEx.value_or(0.0) * quantity;
            return resolved;
        }

        ResolvedPrice resolved;
        resolved.name = rawName;
        auto price = cache_.GetPrice(rawName);
        if (price)
            resolved.confidence = 100;
        else
        {
            if (!names_)
                names_ = std::make_shared<const NameMatcher>(NameMatcher::Build(cache_.GetAllItemNames()));
            if (auto guess = names_->FindBest(rawName))
            {
                resolved.name = guess->name;
                resolved.confidence = guess->confidence;
                price = cache_.GetPrice(guess->name);
            }
        }

        if (cache_.Version() != version)
            continue;

        resolved.unitEx = price;
        if (resolvedNames_.size() >= 1024)
            resolvedNames_.clear();
        resolvedNames_.emplace(rawName, resolved);
        resolved.totalEx = price.value_or(0.0) * quantity;
        return resolved;
    }

    ResolvedPrice resolved;
    resolved.name = rawName;
    return resolved;
}

std::uint64_t PriceService::Version() const
{
    return cache_.Version();
}

double PriceService::DivineRate() const
{
    return cache_.DivineRate();
}
