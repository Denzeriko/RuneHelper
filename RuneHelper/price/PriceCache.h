#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>

#include "ocr/NameMatcher.h"
#include "price/PriceProvider.h"
#include "price/PriceStore.h"
#include "price/ResolvedPrice.h"

struct PriceStatus
{
    bool downloading = false;
    std::size_t priceCount = 0;
    std::int64_t updatedAt = 0;
    bool refreshFailed = false;
};

struct PriceSnapshot
{
    PriceSnapshot() = default;
    explicit PriceSnapshot(PriceDump data);

    std::optional<double> GetPrice(const std::string& itemName) const;

    ResolvedPrice Resolve(const std::string& rawName, int quantity) const;

    PriceDump dump;
    NameMatcher names;
    std::uint64_t version = 0;

private:
    mutable std::mutex namesMutex_;
    mutable std::unordered_map<std::string, ResolvedPrice> resolvedNames_;
};

class PriceCache
{
public:
    PriceCache(std::unique_ptr<PriceProvider> provider = {}, std::unique_ptr<PriceStore> store = {});
    ~PriceCache();

    void RefreshIfNeeded();
    void ForceRefreshAsync();
    void SetRefreshMinutes(int minutes);
    void SetLeague(std::string league);

    bool IsRefreshInProgress() const;
    size_t GetPriceCount() const;
    PriceStatus Status() const;
    std::uint64_t Version() const;

    std::optional<double> GetPrice(const std::string& itemName) const;
    double DivineRate() const;
    std::shared_ptr<const PriceSnapshot> Snapshot(PriceStatus* status = nullptr) const;

private:
    static int64_t NowUnix();

    void RefreshWorker(const std::stop_token& stop);

    void LoadDump();

private:
    mutable std::mutex mutex_;

    std::shared_ptr<const PriceSnapshot> snapshot_ = std::make_shared<PriceSnapshot>();
    std::uint64_t leagueVersion_ = 0;
    int64_t refreshSeconds_ = 60LL * 60;
    int64_t lastFailureAt_ = 0;
    int failureStreak_ = 0;
    std::string league_;
    std::unique_ptr<PriceProvider> provider_;
    std::unique_ptr<PriceStore> store_;

    std::atomic<bool> refreshInProgress_ = false;

    std::mutex refreshThreadMutex_;
    std::jthread refreshThread_;
};
