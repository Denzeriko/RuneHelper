#pragma once

#include <opencv2/core.hpp>

#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ocr/LineReader.h"
#include "ocr/PanelPreparation.h"

struct LootLine
{
    std::string text;
    int x1 = 0;
    int y1 = 0;
    int x2 = 0;
    int y2 = 0;
    float conf = 0.0f;
};

class OcrRowCache;

class OCR
{
public:
    OCR() = default;

    OCR(const OCR&) = delete;
    OCR& operator=(const OCR&) = delete;

    bool Init(std::string_view model);

    std::vector<LootLine> RecognizeLoot(
        const cv::Mat& source,
        OcrRowCache* rowCache = nullptr,
        bool* debugSaved = nullptr,
        std::chrono::steady_clock::time_point deadline = (std::chrono::steady_clock::time_point::max)()
    );

private:
    void ReportPreparation(bool scaled, bool normalized, int sourceWidth, int readWidth, double p50, double p95);
    void ReportPanel(const cv::Rect& panel, const cv::Size& source);

    bool readScaled_ = false;
    bool readNormalized_ = false;
    bool readTrimmed_ = false;

    LineReader reader_;
    std::size_t workerLimit_ = 1;
    std::mutex mutex_;
};
