#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "core/DebugData.h"
#include "core/Feature.h"
#include "core/Config.h"
#include "ocr/OCR.h"
#include "ocr/OcrRowCache.h"
#include "recipes/RecipeDatabase.h"
#include "ui/OverlayState.h"

class PriceService;

struct OcrPipelineResult
{
    OverlayFrame overlay;
    DebugData debug;
};

class OcrPipeline
{
public:
    OcrPipeline(FeatureRegistry& features, PriceService& prices);

    bool LoadLanguage(const std::string& language);
    std::pair<std::uint64_t, std::uint64_t> FrameRevision() const;
    bool NeedsFrame() const;
    std::vector<LootLine> RecognizeLoot(
        const cv::Mat& image,
        OcrRowCache& rowCache,
        bool* debugSaved = nullptr,
        std::chrono::steady_clock::time_point deadline = (std::chrono::steady_clock::time_point::max)()
    );
    OcrPipelineResult BuildFrame(
        const std::vector<LootLine>& loot,
        const cv::Mat& image,
        const cv::Rect& region,
        const AppConfig& config,
        const OcrRowCache& rowCache
    );

private:
    OCR ocr_;
    NameMatcher translations_;
    FeatureRegistry& features_;
    PriceService& prices_;
};
