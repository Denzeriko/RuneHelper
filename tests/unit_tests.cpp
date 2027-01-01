#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include "core/BugReport.h"
#include "core/Config.h"
#include "core/ConfigManager.h"
#include "common/Logger.h"
#include "core/ReleaseInfo.h"
#include "core/SelfUpdate.h"
#include "common/Sha256.h"
#include "common/ZipWriter.h"
#include "ocr/LootParser.h"
#include "ocr/LootRows.h"
#include "ocr/NameMatcher.h"
#include "ocr/OcrFrameDiffer.h"
#include "platform/CaptureGeometry.h"
#include "platform/linux/wayland/PortalScreenCast.h"
#include "ocr/TextStart.h"
#include "platform/PlatformPaths.h"
#include "price/PoeNinjaPriceProvider.h"
#include "price/PriceCache.h"
#include "price/PriceColors.h"
#include "price/PriceStore.h"
#include "recipes/RecipeDatabase.h"
#include "ui/OverlayIcons.h"

namespace
{
int gChecks = 0;
int gFailures = 0;

void Check(bool ok, const std::string& what)
{
    ++gChecks;

    if (ok)
        return;

    ++gFailures;
    std::printf("  FAIL  %s\n", what.c_str());
}

void CheckEqual(const std::string& got, const std::string& want, const std::string& what)
{
    Check(got == want, what + "  (got \"" + got + "\", want \"" + want + "\")");
}

void CheckEqual(int got, int want, const std::string& what)
{
    Check(got == want, what + "  (got " + std::to_string(got) + ", want " + std::to_string(want) + ")");
}

void Section(const char* name)
{
    std::printf("%s\n", name);
}

AppConfig Normalized(const AppConfig& input)
{
    AppConfig config = input;
    ConfigManager::Normalize(config);
    return config;
}

void TestConfigLeagues()
{
    Section("ConfigManager::Normalize, price league");

    auto league = [](const std::string& in)
    {
        AppConfig config;
        config.priceLeague = in;
        return Normalized(config).priceLeague;
    };

    CheckEqual(league("Conquerors of Wraeclast"), "Conquerors of Wraeclast", "the current league survives");
    CheckEqual(league("Forbidden Rites"), "Forbidden Rites", "a configured previous league survives");
    CheckEqual(league(std::string(63, 'a') + "Б"), std::string(63, 'a'), "a partial UTF-8 character is dropped");
    CheckEqual(league(std::string(62, 'a') + "Бx"), std::string(62, 'a') + "Б", "a complete UTF-8 character fits");
    CheckEqual(league("Standard"), "Standard", "Standard survives");
    CheckEqual(league("Hardcore Runes of Aldur"), "HC Runes of Aldur", "the old name still migrates");
    CheckEqual(league("Rise of the Abyssal"), "Rise of the Abyssal", "an unknown league survives");
    CheckEqual(league("HC Rise of the Abyssal"), "HC Rise of the Abyssal", "an unknown hardcore league survives");
    CheckEqual(league("  Padded League  "), "Padded League", "surrounding spaces are trimmed");
    CheckEqual(league(""), kDefaultPriceLeague, "an empty league falls back");
    CheckEqual(league("   "), kDefaultPriceLeague, "a blank league falls back");
    CheckEqual(league("Bad\nLeague\tName"), "BadLeagueName", "control characters are dropped");
    CheckEqual(static_cast<int>(league(std::string(200, 'x')).size()), 64, "a long league is capped");
}

void TestConfigLanguage()
{
    Section("ConfigManager::Normalize, game language");

    auto language = [](const std::string& in)
    {
        AppConfig config;
        config.gameLanguage = in;
        return Normalized(config).gameLanguage;
    };

    CheckEqual(language("en"), "en", "English survives");
    CheckEqual(language("ko"), "ko", "a known language survives");
    CheckEqual(language("zh-TW"), "en", "a language the game client lacks falls back to English");
    CheckEqual(language("xx"), "en", "an unknown language falls back to English");
    CheckEqual(language(""), "en", "an empty language falls back to English");
}

void TestConfigClamps()
{
    Section("ConfigManager::Normalize, clamps");

    AppConfig wild;
    wild.regionW = -10;
    wild.regionH = -1;
    wild.overlayFontSize = 999;
    wild.priceRefreshMinutes = 1;
    wild.priceColorMedium = 50;
    wild.priceColorHigh = 10;
    wild.priceColorVeryHigh = 5;

    const AppConfig config = Normalized(wild);

    CheckEqual(config.regionW, 0, "a negative region width clamps to zero");
    CheckEqual(config.regionH, 0, "a negative region height clamps to zero");
    CheckEqual(config.overlayFontSize, 48, "the font size clamps to the maximum");
    CheckEqual(config.priceRefreshMinutes, 5, "the refresh interval clamps to the minimum");

    Check(config.priceColorMedium <= config.priceColorHigh, "the medium threshold does not exceed high");
    Check(config.priceColorHigh <= config.priceColorVeryHigh, "the high threshold does not exceed very high");

    AppConfig small;
    small.overlayFontSize = 1;
    CheckEqual(Normalized(small).overlayFontSize, 8, "the font size clamps to the minimum");

    for (const int percent : kUiScalePercentages)
    {
        small.uiScalePercent = percent;
        CheckEqual(Normalized(small).uiScalePercent, percent, "a supported UI scale is preserved");
    }

    small.uiScalePercent = 130;
    CheckEqual(Normalized(small).uiScalePercent, kSystemUiScale, "an unknown UI scale falls back to system scaling");
}

void TestLootParser()
{
    Section("LootParser::ParseLootLine");

    auto parse = [](const std::string& line) { return LootParser::ParseLootLine(line); };

    auto name = [&parse](const std::string& line) { return parse(line).itemName; };
    auto qty = [&parse](const std::string& line) { return parse(line).quantity; };

    CheckEqual(name("1x Runic Alloy"), "Runic Alloy", "a plain line gives the name");
    CheckEqual(qty("1x Runic Alloy"), 1, "a plain line gives the quantity");
    CheckEqual(qty("12x Runic Alloy"), 12, "a two digit quantity parses");
    CheckEqual(qty("ix Runic Alloy"), 1, "a lowercase i reads as one");
    CheckEqual(qty("Ix Runic Alloy"), 1, "an uppercase I reads as one");
    CheckEqual(qty("lx Runic Alloy"), 1, "a lowercase l reads as one");
    CheckEqual(qty("|x Runic Alloy"), 1, "a pipe reads as one");
    CheckEqual(qty("Sx Runic Alloy"), 5, "an S reads as five");
    CheckEqual(qty("Ox Runic Alloy"), 1, "a leading O parses as zero and falls back to one");
    CheckEqual(name("In Swift Alloy"), "Swift Alloy", "an x misread as n still ends the quantity");
    CheckEqual(name("Iw Mystic Alloy"), "Mystic Alloy", "an x misread as w still ends the quantity");
    CheckEqual(name("1x Ox Idol"), "Ox Idol", "a name that looks like a quantity survives behind the real one");
    CheckEqual(qty("3n Chaos Orb"), 3, "a digit before a misread x keeps its value");
    CheckEqual(name("Inspiration Rune"), "Inspiration Rune", "a name starting with In is left whole");
    CheckEqual(name("12n Chaos Orb"), "12n Chaos Orb", "only a single digit before n counts as a quantity");

    CheckEqual(name("Runic Alloy"), "Runic Alloy", "a line with no quantity keeps the name");
    CheckEqual(qty("Runic Alloy"), 1, "a line with no quantity defaults to one");

    CheckEqual(name("1x Runic Alloy a"), "Runic Alloy", "a trailing one character token is stripped");
    CheckEqual(name("1x Runic Alloy-"), "Runic Alloy", "a trailing dash is stripped");
    CheckEqual(name("1x Runic Alloy'"), "Runic Alloy", "a trailing apostrophe is stripped");
    CheckEqual(name("1x The Runefather's Alloy"), "The Runefather's Alloy", "an inner apostrophe is kept");
}

void TestTextStart()
{
    Section("OCR text start");

    cv::Mat row(32, 400, CV_8UC1, cv::Scalar(255));
    const std::vector<cv::Rect> rows{ cv::Rect(0, 0, row.cols, row.rows) };

    for (int x : { 8, 41, 74, 114 })
        cv::rectangle(row, cv::Rect(x, 0, 32, row.rows), cv::Scalar(0), 1);

    cv::rectangle(row, cv::Rect(315, 8, 70, 16), cv::Scalar(0), cv::FILLED);
    const int start = FindTextStartX(row, rows).front();
    Check(start >= 146 && start < 315, "a wide gap after the last rune excludes a tile missed by the grid");

    row.setTo(255);
    for (int x : { 0, 37, 76, 114 })
        cv::rectangle(row, cv::Rect(x, 0, 32, row.rows), cv::Scalar(0), 1);
    cv::rectangle(row, cv::Rect(156, 8, 84, 16), cv::Scalar(0), cv::FILLED);
    cv::rectangle(row, cv::Rect(253, 8, 132, 16), cv::Scalar(0), cv::FILLED);
    const int longName = FindTextStartX(row, rows).front();
    Check(longName >= 146 && longName < 156, "a space inside a long name keeps the quantity and the first word");
}

void TestOverlayAnchor()
{
    Section("OverlayTextX");

    AppConfig config;
    config.overlayOffsetX = 20;

    const cv::Rect region(100, 50, 400, 300);

    CheckEqual(OverlayTextX(region, std::nullopt, config), 520, "before the first read the text sits past the region");
    CheckEqual(OverlayTextX(region, cv::Rect(0, 0, 400, 300), config), 520, "a panel filling the region keeps the old place");
    CheckEqual(
        OverlayTextX(region, cv::Rect(40, 30, 300, 240), config),
        460,
        "a panel inside a loose region anchors the text to its edge"
    );
    CheckEqual(OverlayTextX(region, cv::Rect(0, 0, 900, 300), config), 520, "a panel never pushes the text past the region");
}

void TestFormatting()
{
    Section("LootParser formatting");

    CheckEqual(LootParser::FormatPrice(1.0), "1 ex", "a whole price drops the decimals");
    CheckEqual(LootParser::FormatPrice(1.5), "1.5 ex", "a small price keeps one decimal");
    CheckEqual(LootParser::FormatPrice(250.0), "250 ex", "a large price has no decimals");
    CheckEqual(LootParser::FormatAmount(2.0, "div"), "2 div", "the unit follows the amount");
    CheckEqual(LootParser::FormatStack(2.0, 1, "ex"), "2 ex", "a single item shows no total");
    CheckEqual(LootParser::FormatStack(2.0, 3, "ex"), "2 ex (6 ex)", "a stack shows the total");
}

void TestOverlayIcons()
{
    Section("Overlay icons");

    const std::string exalted = IconString(kExaltedOrbIcon);
    const std::string divine = IconString(kDivineOrbIcon);

    CheckEqual(WithIconLabels("2 " + exalted + " (6 " + exalted + ")"), "2 ex (6 ex)", "the stroke font shows the exalted label");
    CheckEqual(WithIconLabels("1.5 " + divine + " ?"), "1.5 div ?", "the stroke font shows the divine label");
    Check(FindOverlayIcon(U'e') == nullptr, "ordinary text is not an icon");

    for (const OverlayIcon& icon : kOverlayIcons)
    {
        const cv::Mat image = LoadIconImage(icon);
        Check(!image.empty() && image.type() == CV_8UC4, std::string(icon.file) + " is embedded with an alpha channel");
    }
}

void TestNameMatching()
{
    Section("NameMatcher::FindBest");

    const std::vector<std::string> names = {
        "Runic Alloy",
        "Mystic Alloy",
        "Perfect Exalted Orb",
        "The Runefather's Alloy",
    };

    const NameMatcher cache = NameMatcher::Build(names);

    Check(!cache.Empty(), "the cache is built");
    CheckEqual(static_cast<int>(cache.Size()), 4, "every name is kept");

    const auto exact = cache.FindBest("Runic Alloy");
    Check(exact.has_value(), "an exact name matches");

    if (exact)
    {
        CheckEqual(exact->name, "Runic Alloy", "an exact name returns itself");
        CheckEqual(exact->confidence, 100, "an exact name scores 100");
    }

    const auto oneEdit = cache.FindBest("Runlc Alloy");
    Check(oneEdit.has_value(), "one misread character still matches");

    if (oneEdit)
        CheckEqual(oneEdit->name, "Runic Alloy", "one misread character resolves to the right entry");

    Check(!cache.FindBest("Runlc Alioy").has_value(), "two misreads in an eleven character name fall outside the tolerance");

    const auto longer = cache.FindBest("Perfecl Exalted 0rb");
    Check(longer.has_value(), "a longer name absorbs more misreads");

    if (longer)
        CheckEqual(longer->name, "Perfect Exalted Orb", "a longer misread name resolves correctly");

    Check(!cache.FindBest("Completely Different Thing").has_value(), "an unrelated name is rejected");
    Check(!cache.FindBest("").has_value(), "an empty name is rejected");

    CheckEqual(NormalizeName("  The Runefather's ALLOY "), "the runefathers alloy", "normalisation folds case and punctuation");
}

void TestLocalizedNames()
{
    Section("Localized item names");

    CheckEqual(NormalizeName("Сфера ХАОСА"), "сфера хаоса", "Cyrillic folds to lower case");
    CheckEqual(NormalizeName("Очернённые"), "очерненные", "yo folds to ye");
    CheckEqual(NormalizeName("Chaossphäre"), "chaossphare", "German umlauts fold to the base letter");
    CheckEqual(NormalizeName("Orbe d'altération"), "orbe dalteration", "French accents fold and apostrophes drop");
    CheckEqual(NormalizeName("카오스 오브"), "카오스 오브", "Hangul is kept");
    CheckEqual(NormalizeName("混沌石（Ｌｖ２０）"), "混沌石lv20", "full width letters fold and brackets drop");

    const NameMatcher translations = NameMatcher::Build(
        std::vector<NameAlias>{
            { "Chaos Orb", "Сфера хаоса" },
            { "Chaos Orb", "카오스 오브" },
            { "Mirror of Kalandra", "Зеркало Каландры" },
        }
    );

    const auto russian = translations.FindBest("Сфера хаоса");
    Check(russian && russian->name == "Chaos Orb", "a Russian name resolves to the English one");

    const auto misread = translations.FindBest("Сфера хаоcа");
    Check(misread && misread->name == "Chaos Orb", "a Latin c in place of a Cyrillic one is a single misread");

    const auto korean = translations.FindBest("카오스 오브");
    Check(korean && korean->name == "Chaos Orb", "a Korean name resolves to the English one");

    Check(!translations.FindBest("Сфера").has_value(), "a fragment of a name does not resolve");

    const auto parsed = LootParser::ParseLootLine("3х Сфера хаоса");
    CheckEqual(parsed.quantity, 3, "a Cyrillic x marks the quantity");
    CheckEqual(parsed.itemName, "Сфера хаоса", "the name follows a Cyrillic x");
    CheckEqual(
        LootParser::ParseLootLine("1x Сфера хаоса ъ").itemName,
        "Сфера хаоса",
        "a trailing one letter Cyrillic token is stripped"
    );
    CheckEqual(
        LootParser::ParseLootLine("1x 마술의 고대 룬").itemName,
        "마술의 고대 룬",
        "a one syllable Korean word at the end is kept"
    );
    CheckEqual(LootParser::ParseLootLine("고유 창").itemName, "고유 창", "a one syllable Korean noun is kept");
    CheckEqual(LootParser::ParseLootLine("ユニーク 盾").itemName, "ユニーク 盾", "a one kanji word is kept");
    CheckEqual(LootParser::ParseLootLine("1x Exalted Orb l").itemName, "Exalted Orb", "a trailing stray Latin letter is stripped");

    auto suffix = [](const std::string& line)
    {
        const auto result = LootParser::ParseLootLine(line);
        return std::to_string(result.quantity) + " " + result.itemName;
    };

    CheckEqual(suffix("Рунный сплав (2)"), "2 Рунный сплав", "a quantity in brackets after the name is read");
    CheckEqual(
        suffix("Чародейский расплав (Уровень 18) (1)"),
        "1 Чародейский расплав (Уровень 18)",
        "only the last bracket is the quantity"
    );
    CheckEqual(
        suffix("Чародейский расплав (Уровень 18)"),
        "1 Чародейский расплав (Уровень 18)",
        "a level in brackets is not a quantity"
    );
    CheckEqual(suffix("Thaumaturgic Flux (Level 20)"), "1 Thaumaturgic Flux (Level 20)", "an English level is not a quantity");
    CheckEqual(suffix("Рунный сплав (2"), "2 Рунный сплав", "a lost closing bracket still reads");
    CheckEqual(suffix("Рунный сплав 2)"), "2 Рунный сплав", "a lost opening bracket still reads");
    CheckEqual(suffix("Сфера хаоса(3)"), "3 Сфера хаоса", "a bracket glued to the name still reads");
    CheckEqual(suffix("Old Relic (I)"), "1 Old Relic (I)", "a roman numeral is not a quantity");
    CheckEqual(suffix("Orbe divino x1"), "1 Orbe divino", "a Spanish x quantity after the name is read");
    CheckEqual(suffix("Orbe de caos superior x12"), "12 Orbe de caos superior", "a two digit Spanish quantity is read");
    CheckEqual(suffix("Orbe de caos xl"), "1 Orbe de caos", "a misread one after x still reads");
    CheckEqual(suffix("3 Orbe Exaltado Maior"), "3 Orbe Exaltado Maior", "a Portuguese bare number in front is the quantity");
    CheckEqual(
        suffix("1 Fluxo Taumatúrgico (Nível 19)"),
        "1 Fluxo Taumatúrgico (Nível 19)",
        "a bare number keeps the level in the name"
    );
    CheckEqual(
        suffix("5 objetos monetarios aleatorios"),
        "5 objetos monetarios aleatorios",
        "a number opening the name reads as the quantity"
    );
    CheckEqual(suffix("Orbe divino"), "1 Orbe divino", "a name ending in o is not a quantity");
    CheckEqual(suffix("Ix Runic Alloy"), "1 Runic Alloy", "a letter one before x still uses the x rule");

    const std::vector<LootLine> loot = { { "2x Сфера хаоса", 0, 10, 100, 30, 99.0f } };
    const AppConfig config;
    const cv::Rect region(0, 0, 400, 300);

    const std::vector<FrameRow> translated = ParseLootRows(loot, region, config, &translations);
    CheckEqual(translated.front().name, "Chaos Orb", "a row is translated before pricing");
    CheckEqual(translated.front().quantity, 2, "translation keeps the quantity");
    CheckEqual(ParseLootRows(loot, region, config).front().name, "Сфера хаоса", "without translations the row keeps its text");

    RecipeDatabase database;

    if (!database.Load())
    {
        Check(false, "the embedded database loads for the translation checks");
        return;
    }

    const Recipe* legacy = database.FindRecipe("Наследие Альдура", 1);
    Check(legacy && legacy->output == "Aldur's Legacy", "a recipe is found by its Russian name");

    const NameMatcher russianNames = database.Translations("ru");
    const auto divine = russianNames.FindBest("Божественная сфера", 100);
    Check(divine && divine->name == "Divine Orb", "the Russian Divine Orb name resolves with exact clipboard matching");

    const NameMatcher koreanNames = database.Translations("ko");
    Check(!koreanNames.Empty(), "Korean names load from the embedded database");

    const auto orb = koreanNames.FindBest("카오스 오브");
    Check(orb && orb->name == "Chaos Orb", "the embedded Korean name of Chaos Orb resolves");

    Check(database.Translations("xx").Empty(), "an unknown language has no translations");
}

void TestCaptureGeometry()
{
    const cv::Rect left(-1920, -200, 1920, 1080);
    const cv::Rect right(0, 0, 2560, 1440);
    const cv::Rect spanning(-100, -50, 600, 400);
    Check(OutputCoversRegion(left, { -500, -200, 500, 1080 }), "negative monitor coordinates and exact edges");
    Check(!OutputCoversRegion(left, spanning) && !OutputCoversRegion(right, spanning), "spanning capture needs fallback");
    Check(CapturedRegion(spanning, right.tl(), right.size()) == cv::Rect(0, 0, 500, 350), "left and top clips adjust origin");
    Check(CapturedRegion(spanning, left.tl(), left.size()) == cv::Rect(-100, -50, 100, 400), "negative clipped origin");
    Check(CapturedRegion({ 0, 0, 200, 300 }, left.tl(), left.size()).empty(), "non-overlapping output");
    PortalFrame frame;
    frame.receivedAtMs = 2000;
    Check(!frame.Expired(11999, true) && frame.Expired(12000, true), "stalled fixed-rate stream needs reactivation");
    frame.variableRate = true;
    Check(!frame.Expired(62000, true) && !frame.Expired(3602000, true), "idle variable-rate desktop lost the last frame");
    Check(frame.Expired(12000, false), "a paused stream cannot keep an old frame alive");
    frame.receivedAtMs = 0;
    Check(!frame.Expired(12000, false), "an empty frame cannot trigger repeated restarts");
}

void TestFrameSimilarity()
{
    Section("SimilarImages");

    cv::Mat base(40, 200, CV_8UC1, cv::Scalar(200));
    cv::rectangle(base, cv::Rect(20, 10, 60, 20), cv::Scalar(30), cv::FILLED);

    Check(SimilarImages(base, base.clone()), "an identical image matches itself");

    cv::Mat nudged = base.clone();
    nudged += 3;
    Check(SimilarImages(base, nudged), "a shift below the pixel threshold still matches");

    cv::Mat changed = base.clone();
    cv::rectangle(changed, cv::Rect(120, 10, 60, 20), cv::Scalar(30), cv::FILLED);
    Check(!SimilarImages(base, changed), "a real change is detected");

    cv::Mat resized;
    cv::resize(base, resized, cv::Size(100, 40));
    Check(!SimilarImages(base, resized), "a different size never matches");

    Check(!SimilarImages(base, cv::Mat()), "an empty image never matches");

    OcrFrameDiffer differ;
    const std::vector<LootLine> loot{ { "item", 20, 10, 80, 30, 100.0f }, { "item", 120, 10, 180, 30, 100.0f } };
    const cv::Mat closed(base.size(), CV_8UC1, cv::Scalar(0));
    differ.StoreOcrFrame(base);
    differ.StoreFrame(base);
    cv::Mat digit = base.clone();
    digit(cv::Rect(25, 14, 3, 4)).setTo(0);
    Check(SimilarImages(base, digit), "digit change is below the full frame threshold");
    Check(differ.ChangedSinceOcr(digit, loot), "a different quantity triggers OCR");
    Check(!differ.ChangedSinceOcr(nudged, loot), "small brightness shifts are ignored");
    Check(!differ.OcrTextDisappeared(closed, loot), "one changed frame does not invalidate the text");
    differ.StoreFrame(closed);
    Check(differ.OcrTextDisappeared(closed, loot), "two frames without the old text invalidate it");
    Check(!differ.OcrTextDisappeared(nudged, loot), "returning text cancels the disappearance");
    differ.StoreFrame(changed);
    Check(!differ.OcrTextDisappeared(changed, loot), "one unchanged row keeps the text visible");
    Check(!differ.OcrTextDisappeared(closed, {}), "missing OCR results do not signal disappearing text");
    differ.Reset();
    Check(!differ.OcrTextDisappeared(closed, loot), "reset forgets the old text");
}

void TestRecipeDatabase()
{
    Section("RecipeDatabase");

    RecipeDatabase database;
    const bool loaded = database.Load();

    Check(loaded, "the embedded database loads");

    if (!loaded)
        return;

    Check(!database.Recipes().empty(), "the database has recipes");

    const Recipe& first = database.Recipes().front();
    const Recipe* found = database.FindRecipe(first.output, first.count);

    Check(found != nullptr, "a known output is found");

    if (found)
        CheckEqual(found->output, first.output, "the lookup returns the right recipe");

    Check(database.FindRecipe(first.output + " x", first.count) != nullptr, "a trailing OCR token is tolerated");
    Check(database.FindRecipe("Not A Real Output At All", 1) == nullptr, "an unknown output is not found");
}

void TestPriceCacheDump()
{
    Section("PriceCache dump round trip");

    PriceCache cache;
    cache.SetLeague("Unit Test League");

    CheckEqual(static_cast<int>(cache.GetPriceCount()), 0, "a fresh league starts empty");
    Check(!cache.GetPrice("Runic Alloy").has_value(), "an unknown item has no price");

    const std::uint64_t version = cache.Version();
    cache.SetLeague("Another League");
    Check(cache.Version() != version, "switching leagues bumps the version");
    CheckEqual(static_cast<int>(cache.GetPriceCount()), 0, "switching leagues clears the prices");
}

class MemoryPriceStore final : public PriceStore
{
public:
    std::optional<PriceDump> Load(const std::string& league) override
    {
        loadedLeague = league;
        return dump;
    }

    bool Save(const std::string& league, const PriceDump& value) override
    {
        savedLeague = league;
        dump = value;
        return true;
    }

    PriceDump dump;
    std::string loadedLeague;
    std::string savedLeague;
};

void TestPriceCacheInjectedStore()
{
    Section("PriceCache injected store");

    auto store = std::make_unique<MemoryPriceStore>();
    MemoryPriceStore* observed = store.get();
    observed->dump.items.emplace("Runic Alloy", PriceInfo{ 12.5 });
    observed->dump.divineToEx = 180.0;
    observed->dump.updatedAt = 1234;

    PriceCache cache({}, std::move(store));
    cache.SetLeague("Memory League");

    CheckEqual(observed->loadedLeague, "Memory League", "the selected league is sent to the injected store");
    Check(cache.GetPrice("Runic Alloy") == 12.5, "the injected store supplies cached prices");
    Check(cache.DivineRate() == 180.0, "the injected store supplies the currency rate");
}

void WriteText(const std::filesystem::path& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void TestConfigLoadMalformed()
{
    Section("ConfigManager::Load, malformed files");

    const std::filesystem::path config = GetUserDataDir() / "config.json";
    std::filesystem::path aside = config;
    aside += ".bad";

    WriteText(config, R"({"regionX": "100", "regionY": 7, "ocrEnabled": "yes", "priceLeague": null, "overlayFontSize": 30})");

    {
        ConfigManager manager;
        bool loaded = false;

        try
        {
            loaded = manager.Load();
        }
        catch (const std::exception&)
        {
            Check(false, "a config with wrong-typed fields throws");
        }

        Check(loaded, "a config with wrong-typed fields still loads");

        const AppConfig values = manager.Snapshot();
        CheckEqual(values.regionX, 0, "a string region keeps the default");
        CheckEqual(values.regionY, 7, "a well-typed field next to it is read");
        Check(values.ocrEnabled, "a string boolean keeps the default");
        CheckEqual(values.priceLeague, kDefaultPriceLeague, "a null league keeps the default");
        CheckEqual(values.overlayFontSize, 30, "the font size is read");
        Check(values.overlayIcons, "a config written before the icon switch shows currency icons");
        Check(values.autoPriceColors, "a config written before automatic colors uses them");
        Check(values.pauseWhenGameInactive, "a config written before the pause switch pauses with the game");
        CheckEqual(values.uiScalePercent, kSystemUiScale, "a config written before UI scaling follows the system");
    }

    for (const char* text : { "null", "[1, 2]", "{broken" })
    {
        std::error_code ec;
        std::filesystem::remove(aside, ec);
        WriteText(config, text);

        ConfigManager manager;
        bool loaded = true;

        try
        {
            loaded = manager.Load();
        }
        catch (const std::exception&)
        {
            Check(false, std::string("an unreadable config throws: ") + text);
        }

        Check(!loaded, std::string("an unreadable config is rejected: ") + text);
        Check(std::filesystem::exists(aside), std::string("an unreadable config is kept as config.json.bad: ") + text);
        Check(!std::filesystem::exists(config), std::string("an unreadable config is moved, not copied: ") + text);
    }

    std::error_code ec;
    std::filesystem::remove(aside, ec);
}

void TestConfigSaveLoad()
{
    Section("ConfigManager, save and load");

    {
        ConfigManager manager;
        manager.Update(
            [](AppConfig& config)
            {
                config.overlayIcons = false;
                config.uiScalePercent = 175;
            }
        );
        manager.Flush();
    }

    ConfigManager manager;
    Check(manager.Load(), "a saved config loads");
    Check(!manager.Snapshot().overlayIcons, "the currency icon switch survives a restart");
    CheckEqual(manager.Snapshot().uiScalePercent, 175, "a manual UI scale survives a restart");
}

void TestRecipeDatabaseDownloadWithoutNames()
{
    Section("RecipeDatabase, downloaded update without localized names");

    const std::filesystem::path downloaded = DownloadedRecipeDatabasePath();
    WriteText(downloaded, R"({"generated": "2099-01-01", "combinations": [{"output": "Chaos Orb", "count": 1, "runes": ["Fire"]}]})");

    RecipeDatabase database;
    Check(database.Load(), "a newer download without names loads");
    CheckEqual(database.LoadedFrom(), PathToUtf8(downloaded), "the newer download is the one used");

    const Recipe* recipe = database.FindRecipe("Сфера хаоса", 1);
    Check(recipe && recipe->output == "Chaos Orb", "names missing from the download come from the built-in copy");

    std::error_code ec;
    std::filesystem::remove(downloaded, ec);
}

void TestRecipeDatabaseMalformedDownload()
{
    Section("RecipeDatabase, malformed downloaded update");

    RecipeDatabase shipped;
    Check(shipped.Load(), "the shipped database loads");

    const std::filesystem::path downloaded = DownloadedRecipeDatabasePath();

    const char* broken[] = {
        R"({"generated": "2099-01-01", "combinations": [1, {"output": 5}, {"output": "X", "count": "2", "runes": ["A"]}]})",
        R"({"generated": 20990101, "combinations": [{"output": "X", "count": 1, "runes": ["A"]}]})",
        R"({"generated": "2099-01-01", "combinations": {"output": "X"}})",
        R"(["not", "an", "object"])",
    };

    for (const char* text : broken)
    {
        WriteText(downloaded, text);

        RecipeDatabase database;
        bool loaded = false;

        try
        {
            loaded = database.Load();
        }
        catch (const std::exception&)
        {
            Check(false, std::string("a malformed download throws: ") + text);
        }

        Check(loaded, std::string("a malformed download falls back to the shipped database: ") + text);
        CheckEqual(
            static_cast<int>(database.Recipes().size()),
            static_cast<int>(shipped.Recipes().size()),
            std::string("the fallback has every shipped recipe: ") + text
        );
        Check(!std::filesystem::exists(downloaded), std::string("the malformed download is removed: ") + text);
    }

    Check(!RecipeDatabase::Accepts(nlohmann::json::parse(broken[0])), "an update with no valid entry is not accepted");
    Check(
        RecipeDatabase::Accepts(
            nlohmann::json::parse(R"({"generated": "2099-01-01", "combinations": [{"output": "X", "count": 2, "runes": ["A"]}]})")
        ),
        "a minimal valid update is accepted"
    );
}

void TestPriceCacheMalformedDump()
{
    Section("PriceCache, malformed dump");

    const std::filesystem::path dump = GetUserDataDir() / "prices_dump_Malformed_League.json";
    WriteText(
        dump,
        R"({"league": "Malformed League", "items": {"Runic Alloy": 1.5, "Broken": "x", "Null": null}, "divine_to_ex": "bad", "dump_updated_at": "bad"})"
    );

    PriceCache cache;

    try
    {
        cache.SetLeague("Malformed League");
    }
    catch (const std::exception&)
    {
        Check(false, "a malformed dump throws");
    }

    CheckEqual(static_cast<int>(cache.GetPriceCount()), 1, "only the numeric price is loaded");
    Check(cache.GetPrice("Runic Alloy") == 1.5, "the numeric price is kept");
    Check(cache.DivineRate() == 0.0, "a string divine rate is ignored");

    std::error_code ec;
    std::filesystem::remove(dump, ec);
}

void TestPoeNinjaParsing()
{
    Section("PoeNinjaPriceProvider::ParseCategoryDump");

    const auto parse = [](const char* text) { return PoeNinjaPriceProvider::ParseCategoryDump(nlohmann::json::parse(text)); };

    const PriceTable good = parse(
        R"({"core": {"rates": {"exalted": 400}}, "items": [{"id": "a", "name": "Runic Alloy"}, {"id": "b", "name": "Mystic Alloy"}],)"
        R"( "lines": [{"id": "a", "primaryValue": 0.5}, {"id": "b", "primaryValue": null}]})"
    );

    Check(good.complete, "a well formed category is complete");
    CheckEqual(static_cast<int>(good.items.size()), 1, "a null primaryValue is skipped");
    Check(good.items.count("Runic Alloy") == 1 && good.items.at("Runic Alloy").ex == 200.0, "the price is converted to exalted");

    for (const char* broken : { R"({"id":"wrong","primaryValue":1})",
                                R"({"primaryValue":1})",
                                R"({"id":"b"})",
                                R"({"id":"b","primaryValue":"broken"})",
                                R"({"id":"b","primaryValue":-1})",
                                "null" })
    {
        const auto mixed = nlohmann::json::parse(
            R"({"core":{"rates":{"exalted":400}},"items":[{"id":"a","name":"Alloy"},{"id":"b","name":"Shard"}],)"
            R"("lines":[{"id":"a","primaryValue":0.5},)" +
            std::string(broken) + "]}"
        );
        const PriceTable table = PoeNinjaPriceProvider::ParseCategoryDump(mixed);
        Check(
            !table.complete && table.items.size() == 1 && table.items.at("Alloy").ex == 200.0,
            "a malformed row marks the category partial without discarding valid prices"
        );
    }

    const PriceTable hardcore = parse(
        R"({"core": {"primary": "exalted", "rates": {"divine": 0.02}}, "items": [{"id": "a", "name": "Runic Alloy"}],)"
        R"( "lines": [{"id": "a", "primaryValue": 2.5}]})"
    );
    Check(hardcore.complete, "a category priced in exalted is complete");
    Check(hardcore.divineToEx == 50.0, "the divine rate is derived from the rate per exalted");
    Check(hardcore.items.contains("Runic Alloy") && hardcore.items.at("Runic Alloy").ex == 2.5, "the exalted price is kept");

    struct Case
    {
        const char* text;
        bool complete;
    };

    const Case cases[] = {
        { R"([1, 2, 3])", false },
        { R"({"core": {"rates": []}, "items": [], "lines": []})", false },
        { R"({"core": {"rates": {"exalted": "400"}}, "items": [], "lines": []})", false },
        { R"({"core": {"rates": {"exalted": 400}}, "items": [1, "x", null], "lines": [7, {"id": 5}]})", false },
        { R"({"core":{"rates":{"exalted":400}},"items":[{"id":"a","name":"Orb"}],"lines":[{"id":"b","primaryValue":1}]})", false },
        { R"({"core":{"rates":{"exalted":400}},"items":[],"lines":[]})", true },
    };

    for (const Case& c : cases)
    {
        try
        {
            const PriceTable table = parse(c.text);
            Check(table.complete == c.complete && table.items.empty(), std::string("malformed poe.ninja JSON is handled: ") + c.text);
        }
        catch (const std::exception&)
        {
            Check(false, std::string("malformed poe.ninja JSON throws: ") + c.text);
        }
    }
}

void TestLoggerRepeats()
{
    Section("Logger, repeated messages");

    Logger::Instance().Init();

    for (int i = 0; i < 10; ++i)
        LOG_ERROR("unit test repeated message");

    LOG_INFO("unit test distinct message");

    const std::string log = ReadText(GetUserDataDir() / "runehelper.log");
    const std::string repeated = "unit test repeated message";

    int written = 0;

    for (std::size_t at = log.find(repeated); at != std::string::npos; at = log.find(repeated, at + 1))
        ++written;

    CheckEqual(written, 3, "a repeated message is written three times, then held back");
    Check(log.find("unit test distinct message") != std::string::npos, "a different message is still written");
}

void TestPriceColors()
{
    Section("Price colors");

    const OverlayColor red = OverlayRgb(255, 60, 60);
    const OverlayColor yellow = OverlayRgb(255, 220, 80);
    const OverlayColor green = OverlayRgb(80, 255, 80);
    const OverlayColor gray = OverlayRgb(160, 160, 160);

    const PriceTiers automatic = AutoPriceTiers(400.0);
    Check(PriceColor(400.0, automatic) == red, "the most valuable row is red");
    Check(PriceColor(200.0, automatic) == red, "half of the best row is still red");
    Check(PriceColor(100.0, automatic) == yellow, "a quarter of the best row is yellow");
    Check(PriceColor(30.0, automatic) == green, "a thirteenth of the best row is green");
    Check(PriceColor(10.0, automatic) == gray, "a fortieth of the best row stays gray");
    Check(PriceColor(0.0, AutoPriceTiers(0.0)) == gray, "a screen without prices stays gray");

    AppConfig config;
    config.priceColorMedium = 5;
    config.priceColorHigh = 20;
    config.priceColorVeryHigh = 100;

    const PriceTiers manual = ManualPriceTiers(config);
    Check(PriceColor(100.0, manual) == red, "a manual threshold includes its own value");
    Check(PriceColor(99.0, manual) == yellow, "just under red is yellow");
    Check(PriceColor(5.0, manual) == green, "the green threshold is green");
    Check(PriceColor(4.0, manual) == gray, "under every threshold is gray");
}

void TestZipWriter()
{
    Section("ZipWriter");

    Check(Crc32("123456789") == 0xCBF43926u, "CRC-32 matches the standard check value");
    Check(Crc32("") == 0u, "the CRC-32 of nothing is zero");

    std::tm time{};
    time.tm_year = 126;
    time.tm_mon = 8;
    time.tm_mday = 26;
    time.tm_hour = 12;

    const std::vector<ZipEntry> entries = { { "system.txt", "hello" },
                                            { "ocr_debug/latest/source.png", std::string("\x89PNG\0x", 6) } };
    const std::string zip = BuildZip(entries, time);

    std::size_t expectedSize = 22;

    for (const ZipEntry& entry : entries)
        expectedSize += 30 + 46 + 2 * entry.name.size() + entry.data.size();

    CheckEqual(static_cast<int>(zip.size()), static_cast<int>(expectedSize), "headers, names, data and the end record add up");
    Check(zip.starts_with(std::string("PK\x03\x04", 4)), "the archive starts with a local header");

    const std::size_t end = zip.size() - 22;
    Check(zip.compare(end, 4, std::string("PK\x05\x06", 4)) == 0, "the archive ends with the end record");
    CheckEqual(
        static_cast<unsigned char>(zip[end + 10]) | (static_cast<unsigned char>(zip[end + 11]) << 8),
        2,
        "the end record counts both files"
    );
}

void TestStorageRecovery()
{
    const auto config = GetUserDataDir() / "config.json";
    std::filesystem::remove(config);
    std::filesystem::create_directory(config);
    ConfigManager manager;
    manager.Update([](AppConfig& value) { value.regionW = 213; });
    manager.Flush();
    std::filesystem::remove(config);
    manager.Flush();
    ConfigManager loaded;
    Check(loaded.Load() && loaded.Snapshot().regionW == 213, "a failed write can be retried without editing the settings");

    JsonPriceStore store;
    PriceDump dump;
    dump.items["Orb"].ex = 123;
    Check(store.Save("Test A", dump), "save first league");
    Check(!store.Load("Test-A"), "punctuation does not alias a league");
    dump.items["Orb"].ex = 456;
    Check(store.Save("Test-A", dump), "save second league");
    auto first = store.Load("Test A");
    Check(first && first->items.at("Orb").ex == 123, "another league did not overwrite the first dump");
    WriteText(GetUserDataDir() / "prices_dump_Old_League.json", R"({"league":"Old League","items":{"Orb":2}})");
    Check(store.Load("Old League").has_value(), "matching legacy dump loads");
    Check(!store.Load("Old-League"), "legacy dump for another league rejected");
}

void TestBugReport()
{
    Section("Bug report");

    const std::filesystem::path dataDir = GetUserDataDir();
    const std::filesystem::path debugDir = dataDir / "ocr_debug" / "latest";

    std::error_code ec;
    std::filesystem::create_directories(debugDir, ec);
    WriteText(debugDir / "source.png", "not really a png");

    std::string oldLog = "first line of the old log\n";

    while (oldLog.size() < 1200 * 1024)
        oldLog += "an old log line that pads the file past the report limit\n";

    oldLog += "last line of the old log\n";
    WriteText(dataDir / "runehelper.old.log", oldLog);

    const std::optional<std::filesystem::path> report = WriteBugReport("RuneHelper unit test system info\n", true);
    Check(report.has_value(), "a report is written");

    if (!report)
        return;

    CheckEqual(PathToUtf8(report->parent_path()), PathToUtf8(dataDir / "reports"), "the report lands in the reports folder");
    Check(report->filename().string().starts_with("runehelper-report-"), "the report name says what it is");

    const std::string zip = ReadText(*report);

    for (const char* name : { "system.txt", "config.json", "runehelper.log", "runehelper.old.log", "ocr_debug/latest/source.png" })
        Check(zip.find(name) != std::string::npos, std::string("the report holds ") + name);

    Check(zip.find("RuneHelper unit test system info") != std::string::npos, "the system info is packed");
    Check(zip.find("last line of the old log") != std::string::npos, "a long log keeps its end");
    Check(zip.find("first line of the old log") == std::string::npos, "a long log loses its beginning");
    const auto stale = WriteBugReport("no fresh capture", false);
    Check(stale && ReadText(*stale).find("ocr_debug/") == std::string::npos, "old screenshots excluded from a failed capture");
    Check(zip.size() < 1150 * 1024, "a long log is cut to its last megabyte");
}

void TestSha256()
{
    Section("SHA-256");

    CheckEqual(Sha256Hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "the hash of nothing");
    CheckEqual(Sha256Hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "the hash of abc");
    CheckEqual(
        Sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
        "a message spilling into a second block"
    );

    Sha256 million;
    const std::string thousand(1000, 'a');

    for (int i = 0; i < 1000; ++i)
        million.Update(thousand);

    CheckEqual(million.FinishHex(), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "a million a's fed in pieces");
}

void TestReleaseParsing()
{
    Section("ReleaseInfo, GitHub release parsing");

    CheckEqual(ReleaseAssetName("windows"), "RuneHelper-windows-x86_64.exe", "the Windows build's asset");
    CheckEqual(ReleaseAssetName("linux-x11"), "RuneHelper-linux-x86_64-x11", "the X11 build's asset");
    CheckEqual(ReleaseAssetName("linux-wayland"), "RuneHelper-linux-x86_64-wayland", "the Wayland build's asset");
    CheckEqual(ReleaseAssetName("macos"), "", "an unknown build has no asset");

    const std::string downloads = "https://github.com/Denzeriko/RuneHelper/releases/download/1.9.0/";
    const std::string windowsAsset = "RuneHelper-windows-x86_64.exe";

    auto asset = [&downloads](const std::string& name, std::int64_t size, const std::string& digest)
    {
        return nlohmann::json{ { "name", name },
                               { "size", size },
                               { "browser_download_url", downloads + name },
                               { "digest", digest } };
    };

    const nlohmann::json release = {
        { "tag_name", "1.9.0" },
        { "html_url", "https://github.com/Denzeriko/RuneHelper/releases/tag/1.9.0" },
        { "assets",
          nlohmann::json::array(
              { asset("RuneHelper-linux-x86_64-x11", 100, "sha256:" + std::string(64, 'b')),
                asset(windowsAsset, 12175872, "sha256:" + std::string(64, 'A')) }
          ) },
    };

    const ReleaseInfo windows = ParseRelease(release, windowsAsset);
    CheckEqual(windows.version, "1.9.0", "the tag is the version");
    CheckEqual(windows.pageUrl, "https://github.com/Denzeriko/RuneHelper/releases/tag/1.9.0", "the release page is kept");
    Check(windows.asset && windows.asset->size == 12175872, "this build's asset is picked with its size");
    Check(windows.asset && windows.asset->sha256 == std::string(64, 'a'), "the digest is read and lowercased");
    Check(windows.asset && windows.asset->url == downloads + windowsAsset, "the download link is kept");

    Check(!ParseRelease(release, "RuneHelper-linux-x86_64-wayland").asset, "a build missing from the release gets no asset");
    Check(!ParseRelease(release, "").asset, "an unknown build gets no asset");

    auto broken = [&release, &windowsAsset](const char* field, const nlohmann::json& value)
    {
        nlohmann::json changed = release;

        if (value.is_null())
            changed["assets"][1].erase(field);
        else
            changed["assets"][1][field] = value;

        return !ParseRelease(changed, windowsAsset).asset;
    };

    Check(
        broken("browser_download_url", "https://example.com/RuneHelper.exe"),
        "a download outside the repository's releases is refused"
    );
    Check(broken("digest", nullptr), "an asset without a digest is not installed");
    Check(broken("digest", "sha1:0123"), "a digest that is not SHA-256 is refused");
    Check(broken("digest", "sha256:" + std::string(64, 'x')), "a digest that is not hex is refused");
    Check(broken("size", 0), "an empty asset is refused");

    nlohmann::json foreignPage = release;
    foreignPage["html_url"] = "https://example.com/";
    CheckEqual(
        ParseRelease(foreignPage, windowsAsset).pageUrl,
        "https://github.com/Denzeriko/RuneHelper/releases/latest",
        "a foreign page falls back to the latest release"
    );
    CheckEqual(ParseRelease(nlohmann::json::array(), windowsAsset).version, "", "a malformed answer yields no version");

    Check(IsNewerVersion("1.8.1", "1.8.0"), "a patch release is newer");
    Check(IsNewerVersion("v1.10.0", "1.9.9"), "versions compare by number, not text");
    Check(!IsNewerVersion("1.8.0", "1.8.0"), "the same version is not newer");
    Check(!IsNewerVersion("1.8", "1.8.0"), "a missing part counts as zero");
    Check(!IsNewerVersion("1.7.9", "1.8.0"), "an older version is not newer");
}

void TestSelfUpdate()
{
    Section("SelfUpdate, replacing the binary");

    const UpdatePaths windows = UpdatePathsFor(std::filesystem::path("dir") / "RuneHelper-windows-x86_64.exe");
    CheckEqual(windows.download.filename().string(), "RuneHelper-windows-x86_64.new.exe", "the download keeps the .exe extension");
    CheckEqual(windows.backup.filename().string(), "RuneHelper-windows-x86_64.old.exe", "so does the backup");
    CheckEqual(
        UpdatePathsFor("RuneHelper-linux-x86_64-wayland").download.filename().string(),
        "RuneHelper-linux-x86_64-wayland.new",
        "a Linux binary gets a suffix"
    );

    const std::filesystem::path dir = GetUserDataDir() / "self-update";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    const UpdatePaths paths = UpdatePathsFor(dir / "RuneHelper");
    WriteText(paths.current, "old build");

    Check(CanReplace(paths), "a writable folder can take an update");
    Check(!std::filesystem::exists(paths.download), "the write probe leaves nothing behind");

    WriteText(paths.download, "new build");
    Check(FileMatches(paths.download, 9, Sha256Hex("new build")), "the download matches its size and hash");
    Check(!FileMatches(paths.download, 10, Sha256Hex("new build")), "a wrong size does not match");
    Check(!FileMatches(paths.download, 9, Sha256Hex("old build")), "a wrong hash does not match");
    Check(MakeExecutable(paths.download), "the download can be made executable");

    Check(SwapExecutable(paths), "the binary is replaced");
    CheckEqual(ReadText(paths.current), "new build", "the new build is in place");
    CheckEqual(ReadText(paths.backup), "old build", "the old build is kept aside");
    Check(!std::filesystem::exists(paths.download), "the download is used up");

    RemoveUpdateLeftovers(paths);
    Check(!std::filesystem::exists(paths.backup), "the old build is removed on the next start");
    CheckEqual(ReadText(paths.current), "new build", "the current build stays");

    Check(!SwapExecutable(paths), "a swap without a download fails");
    CheckEqual(ReadText(paths.current), "new build", "and puts the running binary back");
}
}

int main()
{
    const std::filesystem::path sandbox = std::filesystem::temp_directory_path() / "runehelper-unit-tests";

    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
    std::filesystem::create_directories(sandbox, ec);

    setenv("XDG_CONFIG_HOME", sandbox.c_str(), 1);

    TestConfigLeagues();
    TestConfigClamps();
    TestConfigLanguage();
    TestLootParser();
    TestTextStart();
    TestOverlayAnchor();
    TestFormatting();
    TestOverlayIcons();
    TestNameMatching();
    TestLocalizedNames();
    TestCaptureGeometry();
    TestFrameSimilarity();
    TestRecipeDatabase();
    TestPriceCacheDump();
    TestPriceCacheInjectedStore();
    TestConfigLoadMalformed();
    TestConfigSaveLoad();
    TestRecipeDatabaseMalformedDownload();
    TestRecipeDatabaseDownloadWithoutNames();
    TestPriceCacheMalformedDump();
    TestPoeNinjaParsing();
    TestLoggerRepeats();
    TestPriceColors();
    TestZipWriter();
    TestStorageRecovery();
    TestBugReport();
    TestSha256();
    TestReleaseParsing();
    TestSelfUpdate();

    std::filesystem::remove_all(sandbox, ec);

    std::printf("\n%d checks, %d failures\n", gChecks, gFailures);

    return gFailures == 0 ? 0 : 1;
}
