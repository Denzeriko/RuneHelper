#pragma once

#include <chrono>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <vector>

#include "core/ConfigManager.h"
#include "core/Feature.h"
#include "core/OcrService.h"
#include "core/UpdateChecker.h"
#include "price/PriceService.h"
#include "platform/ClipboardWatcher.h"

#include "ui/Overlay.h"
#include "ui/UIManager.h"

class RuneHelperApp
{
public:
    int Run();
    std::optional<std::filesystem::path> RestartTarget() const;

private:
    bool Init();
    void Shutdown();

    void MainLoop();

    void PublishStatus();
    void HandleCommands(const std::vector<UICommand>& commands);
    void SelectRegion();
    void StartBugReport();
    void FinishBugReport();
    std::string DescribeRun(bool freshDump);
    void UpdateOverlay(const AppConfig& config);
    void UpdateClipboard(const AppConfig& config);
    void UpdateRegionPreview(const AppConfig& config);

    ConfigManager configManager_;
    UpdateChecker updateChecker_;
    PriceService prices_;
    FeatureRegistry features_;
    ClipboardWatcher clipboard_;
    bool clipboardAttempted_ = false;

    UIManager ui_{ configManager_, updateChecker_, features_ };
    OverlayWindow overlay_;
    OverlayFrame ocrFrame_;
    OcrService ocrService_{ configManager_, features_, prices_ };

    std::optional<std::filesystem::path> restartTarget_;

    std::future<bool> reportDump_;
    std::chrono::steady_clock::time_point reportDeadline_;
};
