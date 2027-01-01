#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "core/Config.h"
#include "core/DebugData.h"
#include "ocr/LootRows.h"
#include "ocr/OCR.h"
#include "ui/OverlayState.h"

class ConfigManager;
class UIManager;
struct CopiedItem;

struct RowOverlay
{
    std::string note;
    OverlayColor color = OverlayRgb(160, 160, 160);

    void Append(const std::string& part)
    {
        if (!note.empty())
            note += "  ";

        note += part;
    }

    void SetColor(OverlayColor value) { color = value; }
};

struct FrameContext
{
    const cv::Mat& gray;
    const cv::Rect& region;
    const std::vector<FrameRow>& rows;
    const AppConfig& config;
    double divineToEx = 0.0;

    std::vector<RowOverlay>& rowOverlays;
    OverlayFrame& overlay;
    DebugData& debug;

    cv::Rect panel;
    std::optional<TextLevels> levels;
};

class Feature
{
public:
    virtual ~Feature() = default;

    virtual std::string Name() const = 0;

    virtual bool Init(ConfigManager&) { return true; }

    virtual void Shutdown() {}

    virtual void OnRegionChanged() {}

    virtual void OnFrame(FrameContext&) {}

    virtual std::uint64_t FrameRevision() const { return 0; }

    virtual bool NeedsFrame() const { return false; }

    virtual void Tick() {}

    virtual void OnCopiedItem(const CopiedItem&, const AppConfig&) {}

    virtual void AppendOverlay(OverlayFrame&, const AppConfig&) const {}

    virtual void DrawTools(UIManager&) {}

    virtual void DrawSettings(UIManager&) {}

    virtual void DrawDebug(UIManager&) {}

    virtual void DrawTab(UIManager&) {}
};

class FeatureRegistry
{
public:
    void Add(std::unique_ptr<Feature> feature);

    bool InitAll(ConfigManager& configManager);
    void ShutdownAll();

    void NotifyRegionChanged();
    void RunFrame(FrameContext& frame);
    std::uint64_t FrameRevision() const;
    bool NeedsFrame() const;

    const std::vector<std::unique_ptr<Feature>>& All() const { return features_; }

private:
    std::vector<std::unique_ptr<Feature>> features_;
};
