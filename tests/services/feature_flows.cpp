#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

#include "core/ConfigManager.h"
#include "core/OcrPipeline.h"
#include "features/CurrencyPriceFeature.h"
#include "features/ExpeditionFeature.h"
#include "features/MapCheckFeature.h"
#include "features/PriceOverlayFeature.h"
#include "items/ItemText.h"
#include "platform/GameFocus.h"
#include "platform/linux/RegionSelect.h"
#include "ui/OverlayPlacement.h"
#include "ui/OverlayRenderer.h"
#include "ui/UIDraw.h"
#include "ui/UIManager.h"

namespace
{
GameFocus focus = GameFocus::Active;
std::optional<CursorPosition> cursor;
int layouts = 0;
}

void RecipeUpdater::Start() {}

void RecipeUpdater::Stop() {}

void UIDraw::CellText(const char*) {}

void UIManager::EnqueueCommand(UICommand) {}

int OverlayRenderer::PanelContentHeight(const OverlayPanel&, float)
{
    ++layouts;
    return 120;
}

cv::Rect RegionSelector::Select()
{
    return {};
}

std::optional<CursorPosition> QueryCursorPosition()
{
    return cursor;
}

GameFocus QueryGameFocus()
{
    return focus;
}

namespace
{
void Require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

CopiedItem Copy(const std::string& text)
{
    return { text, ParseItemText(text) };
}

bool Shows(FeatureRegistry& features, const AppConfig& config, const std::string& text)
{
    features.UpdatePanels(config);
    const auto& panels = features.Panels();
    Require(!features.UpdatePanels(config), "unchanged panel was rebuilt");
    return panels.size() == 1 &&
           std::ranges::any_of(panels.front().lines, [&](const auto& line) { return line.text.find(text) != std::string::npos; });
}

void TestPrices()
{
    ConfigManager settings;
    PriceService prices;
    FeatureRegistry features;
    features.Add(std::make_unique<CurrencyPriceFeature>(prices));
    Require(features.InitAll(settings), "price lookup init");
    auto& feature = *features.All().front();
    auto config = settings.Snapshot();
    feature.OnCopiedItem(Copy("Item Class: Currency\nRarity: Currency\nExalted Orb\n--------\nStack Size: 3/20"), config);
    Require(Shows(features, config, "Price unavailable"), "empty price table not handled");
    const int initialLayouts = layouts;
    for (int i = 0; i < 30; ++i)
    {
        feature.Tick(config);
        Require(!features.UpdatePanels(config), "idle price panel was invalidated");
    }
    Require(layouts == initialLayouts, "price layout repeated while idle");
    ++config.currencyPriceFontSize;
    config.pricePanelOutline = true;
    Require(
        features.UpdatePanels(config) && features.Panels().size() == 1 &&
            features.Panels().front().fontSize == config.currencyPriceFontSize && features.Panels().front().outline,
        "price style did not update"
    );
    focus = GameFocus::Inactive;
    Require(features.UpdatePanels(config) && features.Panels().empty(), "inactive game kept the panel");
    focus = GameFocus::Active;
    Require(Shows(features, config, "Price unavailable"), "focus restoration did not restore the panel");
    for (int price : { 12, 24 })
    {
        config.priceLeague = "League " + std::to_string(price);
        PriceDump dump;
        dump.items["Exalted Orb"].ex = price;
        Require(JsonPriceStore{}.Save(config.priceLeague, dump), "price data setup");
        auto offline = config;
        offline.ocrEnabled = offline.currencyClipboardPriceEnabled = false;
        prices.Apply(offline);
        feature.Tick(config);
        Require(Shows(features, config, "Stack x3: " + std::to_string(price * 3)), "visible stack did not follow market data");
    }
    config.currencyClipboardPriceEnabled = false;
    feature.Tick(config);
    Require(features.UpdatePanels(config) && features.Panels().empty(), "disabling lookup left the panel open");
    config.currencyClipboardPriceEnabled = true;
    feature.Tick(config);
    Require(!features.UpdatePanels(config), "re-enabling lookup restored a stale panel");
    feature.OnCopiedItem(Copy("Item Class: Currency\nRarity: Currency\nExalted Orb\n--------\nStack Size: 1/20"), config);
    Require(Shows(features, config, "Exalted Orb"), "valid copy did not restore the panel");
    feature.OnCopiedItem(Copy("unrelated clipboard text"), config);
    Require(!Shows(features, config, "Exalted Orb"), "unrelated clipboard left the price panel open");
}

void TestMaps()
{
    ConfigManager settings;
    FeatureRegistry features;
    features.Add(std::make_unique<MapCheckFeature>());
    auto& maps = *features.All().front();
    settings.SetFeatureSettings(
        maps.Name(),
        { { "overlayWidth", 500 }, { "overlayHeight", 400 }, { "blacklistModifiers", { "Monsters cannot be Stunned" } } }
    );
    Require(features.InitAll(settings), "map init");
    auto config = settings.Snapshot();
    config.showMapsTab = true;
    maps.OnCopiedItem(
        Copy("Item Class: Waystones\nRarity: Rare\nWaystone\n--------\nItem Level: 80\n--------\nMonsters cannot be Stunned"),
        config
    );
    Require(Shows(features, config, "Filter: REJECT"), "avoid condition on waystone missed");
    maps.OnCopiedItem(
        Copy("Item Class: Tablets\nRarity: Magic\nTablet\n--------\nItem Level: 80\n--------\nAdditional monsters"),
        config
    );
    Require(Shows(features, config, "Filter: ACCEPT"), "tablet retained previous rejection");
    maps.OnCopiedItem(Copy("other text"), config);
    Require(!Shows(features, config, "Filter:"), "map stayed visible after unrelated copy");
}

void TestPanelPlacement()
{
    ConfigManager settings;
    PriceService prices;
    FeatureRegistry features;
    features.Add(std::make_unique<MapCheckFeature>());
    features.Add(std::make_unique<CurrencyPriceFeature>(prices));
    Require(features.InitAll(settings), "combined panel init");
    const auto config = settings.Snapshot();
    const auto item = Copy("Item Class: Tablets\nRarity: Magic\nTablet\n--------\nItem Level: 80\n--------\nAdditional monsters");
    cursor = CursorPosition{ 500, 500, 1920, 1080 };
    for (const auto& feature : features.All())
        feature->OnCopiedItem(item, config);
    Require(features.UpdatePanels(config) && features.Panels().size() == 2, "expected both clipboard panels");
    Require(!OverlayPanelsOverlap(features.Panels()[0], features.Panels()[1]), "clipboard panels overlap");
    const int shiftedY = features.Panels()[1].y;
    features.All().front()->OnCopiedItem(Copy("unrelated"), config);
    Require(
        features.UpdatePanels(config) && features.Panels().size() == 1 && features.Panels()[0].y != shiftedY,
        "price panel failed to return to the cursor after map removal"
    );
    cursor->x += 15;
    for (const auto& feature : features.All())
        feature->Tick(config);
    Require(features.UpdatePanels(config) && features.Panels().empty(), "cursor movement did not clear the panel");

    for (const auto& feature : features.All())
        feature->OnCopiedItem(item, config);
    const auto now = std::chrono::steady_clock::now();
    Require(features.UpdatePanels(config, now) && features.Panels().size() == 2, "repeated copy did not restore panels");
    Require(
        features.UpdatePanels(config, now + std::chrono::seconds(6)) && features.Panels().size() == 1,
        "price panel did not expire"
    );
    Require(features.UpdatePanels(config, now + std::chrono::seconds(8)) && features.Panels().empty(), "map panel did not expire");
    cursor.reset();
}

void TestExpedition()
{
    ConfigManager settings;
    settings.SetFeatureSettings("expedition", { { "enabled", true }, { "showRunes", true } });
    FeatureRegistry features;
    features.Add(std::make_unique<PriceOverlayFeature>());
    features.Add(std::make_unique<ExpeditionFeature>());
    Require(features.InitAll(settings), "expedition init");
    PriceService prices;
    OcrPipeline pipeline(features, prices);
    auto config = settings.Snapshot();
    config.priceSearchEnabled = false;
    config.gameLanguage = "ru";
    Require(pipeline.LoadLanguage(config.gameLanguage), "language load");
    const auto* recipe = SharedRecipeDatabase().FindRecipe("Perfect Exalted Orb", 3);
    Require(recipe && !recipe->runes.empty(), "recipe fixture missing");
    cv::Mat gray(200, 400, CV_8UC1, cv::Scalar(120));
    const cv::Rect region(-900, 100, gray.cols, gray.rows);
    const auto frame = pipeline.BuildFrame({ { "Совершенная сфера возвышения (3)", 30, 10, 200, 30 } }, gray, region, config, {});
    Require(
        frame.overlay.texts.size() == 1 && frame.overlay.texts.front().text.find(recipe->runes.front()) != std::string::npos,
        "offline localized recipe missing"
    );
    Require(
        frame.overlay.texts.front().x == -500 + config.overlayOffsetX && frame.overlay.texts.front().y == 120 + config.overlayOffsetY,
        "wrong monitor origin"
    );
    features.ShutdownAll();
}
}

int main()
{
    std::string dir = (std::filesystem::temp_directory_path() / "runehelper-features-XXXXXX").string();
    if (!mkdtemp(dir.data()) || setenv("XDG_CONFIG_HOME", dir.c_str(), 1) != 0)
        return 1;

    int result = 0;
    try
    {
        TestPrices();
        TestMaps();
        TestPanelPlacement();
        TestExpedition();
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        result = 1;
    }
    std::filesystem::remove_all(dir);
    return result;
}
