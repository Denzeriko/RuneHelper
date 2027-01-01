#pragma once

#include <array>
#include <optional>
#include <chrono>
#include <string>
#include <vector>

#include "core/Feature.h"
#include "items/MapItem.h"
#include "platform/CursorPosition.h"

enum class MapRuleTarget
{
    Property,
    Modifier
};

enum class MapRuleList
{
    Whitelist,
    Blacklist
};

enum class MapComparison
{
    Greater,
    GreaterEqual,
    Less,
    LessEqual,
    Equal
};

struct MapNumericRule
{
    std::string pattern;
    MapRuleTarget target = MapRuleTarget::Modifier;
    MapRuleList list = MapRuleList::Whitelist;
    MapComparison comparison = MapComparison::Greater;
    double value = 0.0;
};

class MapCheckFeature : public Feature
{
public:
    std::string Name() const override { return "map_check"; }

    bool Init(ConfigManager& configManager) override;
    void Tick(const AppConfig& config) override;
    void OnCopiedItem(const CopiedItem& copied, const AppConfig& config) override;
    std::optional<OverlayPanelKey> PanelKey(const AppConfig& config, std::chrono::steady_clock::time_point now) const override;
    OverlayPanel BuildPanel(const OverlayPanelKey& key, const std::vector<OverlayPanel>& panels) const override;

    void DrawTab(UIManager& manager) override;
    void DrawTools(UIManager& manager) override;
    void DrawSettings(UIManager& manager) override;

private:
    void DrawItem();
    void DrawClipboardStatus(UIManager& manager);
    void DrawRules();
    void DrawNumericCondition(std::string_view pattern, MapRuleTarget target, double currentValue);
    void StoreSettings();
    void EvaluateItem();
    bool UseCursorAnchor() const;

    struct LineMatch
    {
        bool allowed = false;
        bool blocked = false;
        bool avoidAny = false;
    };

    struct Evaluation
    {
        bool hasWhitelist = false;
        bool hasBlacklist = false;
        bool whitelistPassed = true;
        bool blacklistHit = false;
        std::vector<LineMatch> properties;
        std::vector<LineMatch> modifiers;
        std::vector<OverlayPanelLine> lines;
    };

    ConfigManager* configManager_ = nullptr;
    bool chooseArea_ = false;
    bool preview_ = false;
    bool cursorPosition_ = false;
    cv::Rect overlayArea_;
    std::uint64_t panelRevision_ = 0;
    std::chrono::steady_clock::time_point visibleUntil_{};
    int cursorAnchorX_ = 0;
    int cursorAnchorY_ = 0;
    int screenX_ = 0;
    int screenY_ = 0;
    int screenWidth_ = 0;
    int screenHeight_ = 0;
    bool hasCursorAnchor_ = false;
    std::optional<MapItem> item_;
    Evaluation evaluation_;
    std::string error_;
    std::vector<std::string> blacklistModifiers_;
    std::vector<MapNumericRule> numericRules_;
    bool focusRules_ = false;
    std::string editingPattern_;
    MapRuleTarget editingTarget_ = MapRuleTarget::Modifier;
    MapRuleList editingList_ = MapRuleList::Whitelist;
    std::array<char, 128> modifierSearch_{};
};
