#include "PriceCache.h"

#include "core/Config.h"
#include "common/ExceptionLogging.h"
#include "common/Logger.h"
#include "price/PoeNinjaPriceProvider.h"

#include <chrono>
#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace
{
struct RefreshGuard
{
    std::atomic<bool>& flag;

    ~RefreshGuard() { flag.store(false); }
};

int64_t BackoffSeconds(int failureStreak)
{
    if (failureStreak <= 0)
        return 0;

    constexpr int64_t kFirstRetrySeconds = 30;
    constexpr int64_t kMaxRetrySeconds = 30LL * 60;

    const int shift = std::min(failureStreak - 1, 10);

    return std::min<int64_t>(kFirstRetrySeconds << shift, kMaxRetrySeconds);
}
}

PriceCache::PriceCache(std::unique_ptr<PriceProvider> provider, std::unique_ptr<PriceStore> store)
    : provider_(provider ? std::move(provider) : std::make_unique<PoeNinjaPriceProvider>()),
      store_(store ? std::move(store) : CreatePriceStore())
{
}

PriceCache::~PriceCache()
{
    std::lock_guard<std::mutex> lock(refreshThreadMutex_);

    if (refreshThread_.joinable())
        refreshThread_.request_stop();
}

PriceSnapshot::PriceSnapshot(PriceDump data) : dump(std::move(data))
{
    std::vector<NameAlias> aliases;
    aliases.reserve(dump.items.size());
    for (const auto& [name, info] : dump.items)
        aliases.push_back({ name, name });
    names = NameMatcher::Build(aliases);
}

std::optional<double> PriceSnapshot::GetPrice(const std::string& itemName) const
{
    const auto it = dump.items.find(itemName);
    if (it == dump.items.end())
        return std::nullopt;
    return it->second.ex;
}

ResolvedPrice PriceSnapshot::Resolve(const std::string& rawName, int quantity) const
{
    {
        std::lock_guard lock(namesMutex_);
        if (const auto it = resolvedNames_.find(rawName); it != resolvedNames_.end())
        {
            auto resolved = it->second;
            resolved.totalEx = resolved.unitEx.value_or(0.0) * quantity;
            return resolved;
        }
    }

    ResolvedPrice resolved;
    resolved.name = rawName;
    resolved.unitEx = GetPrice(rawName);
    if (resolved.unitEx)
        resolved.confidence = 100;
    else if (auto guess = names.FindBest(rawName))
    {
        resolved.name = guess->name;
        resolved.confidence = guess->confidence;
        resolved.unitEx = GetPrice(guess->name);
    }

    {
        std::lock_guard lock(namesMutex_);
        if (resolvedNames_.size() >= 1024)
            resolvedNames_.clear();
        resolvedNames_.emplace(rawName, resolved);
    }
    resolved.totalEx = resolved.unitEx.value_or(0.0) * quantity;
    return resolved;
}

std::shared_ptr<const PriceSnapshot> PriceCache::Snapshot(PriceStatus* status) const
{
    std::lock_guard lock(mutex_);
    if (status)
        *status = { refreshInProgress_.load(), snapshot_->dump.items.size(), snapshot_->dump.updatedAt, failureStreak_ > 0 };
    return snapshot_;
}

std::optional<double> PriceCache::GetPrice(const std::string& itemName) const
{
    return Snapshot()->GetPrice(itemName);
}

double PriceCache::DivineRate() const
{
    return Snapshot()->dump.divineToEx;
}

void PriceCache::RefreshIfNeeded()
{
    int64_t now = NowUnix();

    {
        std::lock_guard<std::mutex> lock(mutex_);

        if (failureStreak_ == 0 && !snapshot_->dump.items.empty() && now - snapshot_->dump.updatedAt < refreshSeconds_)
            return;

        if (now - lastFailureAt_ < BackoffSeconds(failureStreak_))
            return;
    }

    ForceRefreshAsync();
}

void PriceCache::ForceRefreshAsync()
{
    std::jthread previous;

    {
        std::lock_guard<std::mutex> lock(refreshThreadMutex_);
        bool expected = false;
        if (!refreshInProgress_.compare_exchange_strong(expected, true))
        {
            LOG_INFO("PriceCache::ForceRefreshAsync() -> already in progress");
            return;
        }

        previous = std::move(refreshThread_);

        refreshThread_ = std::jthread([this](const std::stop_token& stop)
                                      { RunLoggingExceptions("PriceCache refresh thread", [&] { RefreshWorker(stop); }); });
    }
}

void PriceCache::SetRefreshMinutes(int minutes)
{
    const int clampedMinutes = std::clamp(minutes, kMinPriceRefreshMinutes, kMaxPriceRefreshMinutes);
    std::lock_guard<std::mutex> lock(mutex_);
    refreshSeconds_ = static_cast<int64_t>(clampedMinutes) * 60;
}

void PriceCache::SetLeague(std::string league)
{
    std::stop_source cancelled(std::nostopstate);
    std::shared_ptr<const PriceSnapshot> previous;
    {
        std::lock_guard threadLock(refreshThreadMutex_);
        std::lock_guard<std::mutex> lock(mutex_);
        if (league_ == league)
            return;

        auto empty = std::make_shared<PriceSnapshot>();
        empty->version = snapshot_->version + 1;
        previous = std::exchange(snapshot_, std::move(empty));
        league_ = std::move(league);
        ++leagueVersion_;
        lastFailureAt_ = 0;
        failureStreak_ = 0;
        if (refreshThread_.joinable())
            cancelled = refreshThread_.get_stop_source();
    }
    previous.reset();
    cancelled.request_stop();
    LoadDump();
}

bool PriceCache::IsRefreshInProgress() const
{
    return refreshInProgress_.load();
}

size_t PriceCache::GetPriceCount() const
{
    return Snapshot()->dump.items.size();
}

PriceStatus PriceCache::Status() const
{
    PriceStatus status;
    Snapshot(&status);
    return status;
}

std::uint64_t PriceCache::Version() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_->version;
}

void PriceCache::RefreshWorker(const std::stop_token& stop)
{
    RefreshGuard guard{ refreshInProgress_ };
    LOG_INFO("PriceCache::RefreshWorker() -> start");

    std::string league;
    std::uint64_t leagueVersion = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        league = league_;
        leagueVersion = leagueVersion_;
    }

    PriceTable fresh;
    RunLoggingExceptions("PriceCache download", [&] { fresh = provider_->DownloadPrices(league, stop); });

    if (stop.stop_requested())
    {
        LOG_INFO("PriceCache::RefreshWorker() -> cancelled");
        return;
    }

    if (fresh.items.empty())
    {
        int64_t retryIn = 0;
        int attempt = 0;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (leagueVersion_ != leagueVersion)
                return;

            ++failureStreak_;
            lastFailureAt_ = NowUnix();
            attempt = failureStreak_;
            retryIn = BackoffSeconds(failureStreak_);
        }

        LOG_ERROR(
            "PriceCache::RefreshWorker() -> refresh failed or empty, attempt " + std::to_string(attempt) + ", next try in " +
            std::to_string(retryIn) + "s"
        );

        return;
    }

    const bool partial = !fresh.complete;
    int64_t retryIn = 0;
    int attempt = 0;
    std::shared_ptr<const PriceSnapshot> published;
    for (;;)
    {
        const auto previous = Snapshot();
        PriceDump dump;
        if (partial)
        {
            dump = previous->dump;
            for (const auto& [name, info] : fresh.items)
                dump.items[name] = info;
        }
        else
        {
            dump.items = std::move(fresh.items);
            dump.updatedAt = NowUnix();
        }
        auto next = std::make_shared<PriceSnapshot>(std::move(dump));

        std::lock_guard lock(mutex_);
        if (leagueVersion_ != leagueVersion || stop.stop_requested())
            return;
        if (partial && snapshot_ != previous)
            continue;

        if (partial)
        {
            ++failureStreak_;
            lastFailureAt_ = NowUnix();
            attempt = failureStreak_;
            retryIn = BackoffSeconds(failureStreak_);
        }
        else
        {
            lastFailureAt_ = 0;
            failureStreak_ = 0;
        }

        next->dump.divineToEx = fresh.divineToEx > 0.0 ? fresh.divineToEx : snapshot_->dump.divineToEx;
        next->version = snapshot_->version + 1;
        published = std::move(next);
        snapshot_ = published;
        break;
    }

    if (!store_->Save(league, published->dump))
        LOG_ERROR("PriceCache::RefreshWorker() -> failed to save prices");

    if (partial)
    {
        LOG_ERROR(
            "PriceCache::RefreshWorker() -> partial refresh merged, kept the previous prices for the "
            "categories that failed, attempt " +
            std::to_string(attempt) + ", next try in " + std::to_string(retryIn) + "s"
        );

        return;
    }

    LOG_INFO("PriceCache::RefreshWorker() -> done");
}

int64_t PriceCache::NowUnix()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void PriceCache::LoadDump()
{
    std::string league;
    std::uint64_t version = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        league = league_;
        version = snapshot_->version;
    }

    std::optional<PriceDump> dump;
    RunLoggingExceptions("PriceCache load dump", [&] { dump = store_->Load(league); });

    if (!dump)
        return;

    auto loaded = std::make_shared<PriceSnapshot>(std::move(*dump));
    {
        std::lock_guard lock(mutex_);
        if (snapshot_->version != version)
            return;

        loaded->version = version + 1;
        snapshot_ = std::move(loaded);
    }

    LOG_INFO("Loaded dump prices -> " + std::to_string(GetPriceCount()));
}
