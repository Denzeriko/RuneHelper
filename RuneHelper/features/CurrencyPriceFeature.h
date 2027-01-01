#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "core/Feature.h"
#include "ocr/NameMatcher.h"
#include "price/PriceService.h"

struct ItemPriceDiagnostic
{
    bool parsed = false;
    std::string itemClass;
    std::string rarity;
    std::string name;
    std::string base;
    std::string league;
    std::string priceSource;
    std::string matchedName;
    std::string reason;
    int quantity = 1;
    int confidence = 0;
    std::optional<double> unitEx;
    PriceStatus status;
};

class CurrencyPriceFeature : public Feature
{
public:
    explicit CurrencyPriceFeature(PriceService& prices) : prices_(prices) {}

    std::string Name() const override { return "currency_price"; }

    void Tick(const AppConfig& config) override;
    void OnCopiedItem(const CopiedItem& copied, const AppConfig& config) override;
    std::optional<OverlayPanelKey> PanelKey(const AppConfig& config, std::chrono::steady_clock::time_point now) const override;
    OverlayPanel BuildPanel(const OverlayPanelKey& key, const std::vector<OverlayPanel>& panels) const override;
    void DrawDebug(UIManager& manager) override;

private:
    void RefreshPrice(ItemPriceDiagnostic& diagnostic, const AppConfig& config);
    ResolvedPrice ResolveCopiedName(const PriceSnapshot& prices, const std::string& name) const;

    PriceService& prices_;
    std::uint64_t priceVersion_ = 0;
    std::string translationLanguage_;
    NameMatcher translations_;
    std::string itemName_;
    std::string itemBase_;
    std::optional<ItemPriceDiagnostic> lastDiagnostic_;
    std::optional<double> unitEx_;
    double divineToEx_ = 0.0;
    int quantity_ = 1;
    int x_ = 32;
    int y_ = 32;
    int screenWidth_ = 0;
    int screenHeight_ = 0;
    int screenX_ = 0;
    int screenY_ = 0;
    int cursorAnchorX_ = 0;
    int cursorAnchorY_ = 0;
    bool hasCursorAnchor_ = false;
    std::uint64_t panelRevision_ = 0;
    std::chrono::steady_clock::time_point visibleUntil_{};
};
