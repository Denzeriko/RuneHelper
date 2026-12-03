#pragma once

#include <array>
#include <string>
#include <string_view>

struct GameLanguage
{
    std::string_view code;
    std::string_view name;
};

inline constexpr std::array<GameLanguage, 9> kGameLanguages = { {
    { "en", "English" },
    { "ru", "Russian" },
    { "ko", "Korean" },
    { "ja", "Japanese" },
    { "de", "German" },
    { "fr", "French" },
    { "es", "Spanish" },
    { "pt", "Portuguese" },
    { "th", "Thai" },
} };

inline constexpr int kMinOverlayFontSize = 8;
inline constexpr int kMaxOverlayFontSize = 48;
inline constexpr int kMinCurrencyPriceFontSize = 8;
inline constexpr int kMaxCurrencyPriceFontSize = 48;
inline constexpr int kMinPriceRefreshMinutes = 5;
inline constexpr int kMaxPriceRefreshMinutes = 360;
inline constexpr std::string_view kDefaultPriceLeague = "Forbidden Rites";
inline constexpr int kSystemUiScale = 0;
inline constexpr std::array kUiScalePercentages = { kSystemUiScale, 100, 125, 150, 175, 200 };

enum class PriceUnit
{
    Exalted,
    ExaltedWithDivine,
    Divine
};

struct AppConfig
{
    int regionX = 0;
    int regionY = 0;
    int regionW = 0;
    int regionH = 0;

    bool ocrEnabled = true;
    bool priceSearchEnabled = true;

    int hotkeyToggleOCR = 0x77;      // VK_F8;
    int hotkeySingleSnapshot = 0x78; // VK_F9;
    int hotkeySelectRegion = 0x79;   // VK_F10;

    int overlayOffsetX = 20;
    int overlayOffsetY = 0;
    int overlayFontSize = 24;
    int mapsFontSize = 24;
    bool currencyClipboardPriceEnabled = true;
    int currencyPriceFontSize = 24;
    bool overlayBackground = true;
    bool overlayOutline = false;
    bool overlayIcons = true;
    bool mapsPanelBackground = true;
    bool mapsPanelOutline = false;
    bool pricePanelBackground = true;
    bool pricePanelOutline = false;
    bool showMapsTab = true;

    PriceUnit priceUnit = PriceUnit::ExaltedWithDivine;

    int priceColorMedium = 5;
    int priceColorHigh = 20;
    int priceColorVeryHigh = 100;
    bool autoPriceColors = true;

    int priceRefreshMinutes = 15;

    std::string priceLeague = std::string(kDefaultPriceLeague);

    std::string gameLanguage = "en";

    bool pauseWhenGameInactive = true;
    int uiScalePercent = kSystemUiScale;

    bool operator==(const AppConfig&) const = default;
};
