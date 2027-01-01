#include "OCR.h"

#include "common/Logger.h"
#include "common/Text.h"
#include "ocr/OcrDebug.h"
#include "ocr/OcrRowCache.h"
#include "ocr/RowFinder.h"
#include "ocr/TextStart.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <functional>
#include <optional>
#include <system_error>
#include <thread>

namespace
{
constexpr std::size_t kMaxOcrWorkers = 8;

constexpr float kMinReadConfidence = 80.0f;

struct RowJob
{
    cv::Mat textGray;
    cv::Mat anchor;
    std::filesystem::path debugPath;
    int offsetX = 0;
    int offsetY = 0;
    bool reused = false;
    bool debugSaved = false;
    std::optional<LootLine> line;
};

int ToSource(int value, double scale)
{
    return static_cast<int>(std::lround(value / scale));
}

std::size_t OcrWorkerCount()
{
    const unsigned hardware = std::thread::hardware_concurrency();

    if (hardware <= 1)
        return 1;

    return (std::min)(kMaxOcrWorkers, static_cast<std::size_t>(hardware / 2));
}

cv::Rect ChoosePanel(const cv::Mat& source, OcrRowCache* rowCache)
{
    const cv::Rect whole(0, 0, source.cols, source.rows);
    cv::Rect panel = FindPanel(source);

    if (rowCache)
    {
        const std::optional<cv::Rect>& held = rowCache->Panel();

        if (held && ClosePanels(*held, panel) && (*held & whole) == *held)
            panel = *held;

        rowCache->SetPanel(panel);
    }

    return panel;
}

std::vector<RowJob> CutRows(
    const cv::Mat& gray,
    const std::vector<cv::Rect>& rows,
    const std::vector<int>& textStarts,
    OcrRowCache* rowCache,
    OcrDebugDump* debug
)
{
    std::vector<RowJob> jobs(rows.size());

    for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex)
    {
        const cv::Rect& rowRect = rows[rowIndex];
        cv::Mat rowGray = gray(rowRect);

        const int textX = textStarts[rowIndex];
        const cv::Rect textRect(textX, 0, rowGray.cols - textX, rowGray.rows);

        RowJob& job = jobs[rowIndex];
        job.textGray = rowGray(textRect);
        job.offsetX = rowRect.x + textX;
        job.offsetY = rowRect.y;

        if (rowCache)
        {
            if (const OcrRowCache::Row* cached = rowCache->Find(job.textGray))
            {
                job.line = cached->line;
                job.anchor = cached->textGray;
                job.reused = true;
            }
        }

        if (debug)
            job.debugPath = debug->SaveRow(rowIndex, rowGray, job.textGray, rowRect, job.offsetX);
    }

    return jobs;
}

std::optional<LootLine> ReadRow(
    const LineReader& reader,
    const cv::Mat& textGray,
    const std::filesystem::path& debugPath,
    bool& debugSaved
)
{
    if (textGray.empty())
        return std::nullopt;

    bool imageSaved = false;
    if (!debugPath.empty())
    {
        cv::Mat input;
        reader.Prepare(textGray).convertTo(input, CV_8U, 255.0);
        imageSaved = SaveOcrDebugImage(debugPath, input);
    }

    const LineReader::Result read = reader.Read(textGray);
    const std::string line(Trim(read.text));

    if (line.empty())
    {
        debugSaved = imageSaved && SaveOcrDebugText(debugPath, read.text, line, read.confidence, "rejected_empty");
        return std::nullopt;
    }

    if (read.confidence < kMinReadConfidence)
    {
        debugSaved = imageSaved && SaveOcrDebugText(debugPath, read.text, line, read.confidence, "rejected_low_confidence");
        return std::nullopt;
    }

    debugSaved = imageSaved && SaveOcrDebugText(debugPath, read.text, line, read.confidence, "accepted");

    return LootLine{ line, 0, 0, textGray.cols, textGray.rows, read.confidence };
}

void ReadRowLoggingErrors(const LineReader& reader, RowJob& job, std::atomic<bool>& errorLogged)
{
    try
    {
        job.line = ReadRow(reader, job.textGray, job.debugPath, job.debugSaved);
    }
    catch (const std::exception& error)
    {
        if (!errorLogged.exchange(true))
            LOG_ERROR(std::string("OCR row failed: ") + error.what());
    }
    catch (...)
    {
        if (!errorLogged.exchange(true))
            LOG_ERROR("OCR row failed with an exception of unknown type");
    }
}

void ReadRows(const LineReader& reader, std::vector<RowJob>& jobs, std::size_t workerLimit)
{
    const auto count = static_cast<std::size_t>(std::ranges::count(jobs, false, &RowJob::reused));
    if (count == 0)
        return;

    std::atomic<bool> errorLogged{ false };
    const auto workers = (std::min)(workerLimit, count);
    if (workers == 1)
    {
        for (auto& job : jobs)
            if (!job.reused)
                ReadRowLoggingErrors(reader, job, errorLogged);
        return;
    }

    std::vector<RowJob*> pending;
    pending.reserve(count);
    for (auto& job : jobs)
        if (!job.reused)
            pending.push_back(&job);

    std::ranges::sort(
        pending,
        std::greater{},
        [](const RowJob* job) { return static_cast<double>(job->textGray.cols) / (std::max)(1, job->textGray.rows); }
    );

    std::atomic<std::size_t> next{ 0 };
    const auto readPending = [&]
    {
        for (;;)
        {
            const auto index = next.fetch_add(1, std::memory_order_relaxed);
            if (index >= pending.size())
                return;
            ReadRowLoggingErrors(reader, *pending[index], errorLogged);
        }
    };

    std::vector<std::jthread> helpers;
    helpers.reserve(workers - 1);
    try
    {
        for (std::size_t i = 1; i < workers; ++i)
            helpers.emplace_back(readPending);
    }
    catch (const std::system_error& error)
    {
        LOG_ERROR(std::string("OCR worker creation failed: ") + error.what());
    }

    readPending();
}

void StoreRows(OcrRowCache& rowCache, const std::vector<RowJob>& jobs)
{
    std::vector<OcrRowCache::Row> generation;
    generation.reserve(jobs.size());

    for (const RowJob& job : jobs)
        generation.push_back({ job.reused ? job.anchor : job.textGray.clone(), job.line });

    rowCache.Store(std::move(generation));
}

std::vector<LootLine> ToSourceLines(std::vector<RowJob>& jobs, const cv::Rect& panel, double scale)
{
    std::vector<LootLine> result;

    for (RowJob& job : jobs)
    {
        if (!job.line)
            continue;

        LootLine& line = *job.line;
        line.x1 = panel.x + ToSource(line.x1 + job.offsetX, scale);
        line.x2 = panel.x + ToSource(line.x2 + job.offsetX, scale);
        line.y1 = panel.y + ToSource(line.y1 + job.offsetY, scale);
        line.y2 = panel.y + ToSource(line.y2 + job.offsetY, scale);

        result.push_back(std::move(line));
    }

    return result;
}
}

bool OCR::Init(std::string_view model)
{
    LOG_INFO("OCR::Init model = " + std::to_string(model.size()) + " bytes");

    std::lock_guard lock(mutex_);

    if (!reader_.Load(model))
    {
        LOG_ERROR("OCR::Init: the text model could not be loaded");
        return false;
    }

    workerLimit_ = OcrWorkerCount();
    LOG_INFO("OCR initialized, worker limit: " + std::to_string(workerLimit_));

    return true;
}

void OCR::ReportPreparation(bool scaled, bool normalized, int sourceWidth, int readWidth, double p50, double p95)
{
    if (scaled != readScaled_)
    {
        readScaled_ = scaled;

        if (scaled)
        {
            LOG_INFO(
                "OCR: the panel is " + std::to_string(sourceWidth) + " px wide, text is read at " + std::to_string(readWidth) + " px"
            );
        }
        else
        {
            LOG_INFO("OCR: the panel is read at its own size");
        }
    }

    if (normalized != readNormalized_)
    {
        readNormalized_ = normalized;

        if (normalized)
        {
            LOG_INFO(
                "OCR: text brightness is off (median " + std::to_string(static_cast<int>(p50)) + ", highlights " +
                std::to_string(static_cast<int>(p95)) + "), it is normalised before reading"
            );
        }
        else
        {
            LOG_INFO("OCR: text brightness is back in the expected range");
        }
    }
}

void OCR::ReportPanel(const cv::Rect& panel, const cv::Size& source)
{
    const bool trimmed = panel.size() != source;

    if (trimmed == readTrimmed_)
        return;

    readTrimmed_ = trimmed;

    if (trimmed)
    {
        LOG_INFO(
            "OCR: the region is " + std::to_string(source.width) + "x" + std::to_string(source.height) + ", only the " +
            std::to_string(panel.width) + "x" + std::to_string(panel.height) + " loot panel at " + std::to_string(panel.x) + "," +
            std::to_string(panel.y) + " inside it is read"
        );
    }
    else
    {
        LOG_INFO("OCR: the whole region is read");
    }
}

std::vector<LootLine> OCR::RecognizeLoot(
    const cv::Mat& source,
    OcrRowCache* rowCache,
    bool* debugSaved,
    std::chrono::steady_clock::time_point deadline
)
{
    if (debugSaved)
        *debugSaved = false;
    std::lock_guard lock(mutex_);
    if (!reader_.Loaded() || source.empty())
        return {};

    const cv::Rect whole(0, 0, source.cols, source.rows);
    const cv::Rect panel = ChoosePanel(source, rowCache);
    const PreparedGray prepared = PrepareGray(source(panel), rowCache ? rowCache->Levels() : std::nullopt);
    const cv::Mat& gray = prepared.gray;

    if (rowCache)
        rowCache->SetLevels(prepared.normalized ? std::optional<TextLevels>(prepared.levels) : std::nullopt);

    ReportPanel(panel, source.size());
    ReportPreparation(prepared.scaled, prepared.normalized, panel.width, gray.cols, prepared.levels.p50, prepared.levels.p95);

    OcrDebugDump debug;
    const bool debugOCR = debugSaved && std::chrono::steady_clock::now() < deadline &&
                          debug.Start(source, gray, prepared.scaled || prepared.normalized || panel != whole);

    const std::vector<cv::Rect> rows = FindLootRows(gray);
    const std::vector<int> textStarts = FindTextStartX(gray, rows);
    OcrRowCache* const reusableRows = debugOCR ? nullptr : rowCache;

    std::vector<RowJob> jobs = CutRows(gray, rows, textStarts, reusableRows, debugOCR ? &debug : nullptr);
    ReadRows(reader_, jobs, workerLimit_);

    if (rowCache)
        StoreRows(*rowCache, jobs);

    std::vector<LootLine> result = ToSourceLines(jobs, panel, prepared.scale);

    if (debugOCR)
        *debugSaved = std::ranges::all_of(jobs, &RowJob::debugSaved) && debug.Finish(deadline);

    return result;
}
