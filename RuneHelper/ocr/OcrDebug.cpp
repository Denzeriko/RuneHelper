#include "ocr/OcrDebug.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include "common/Logger.h"
#include "platform/PlatformPaths.h"

#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <vector>

namespace
{
std::filesystem::path PrepareOcrDebugDir()
{
    std::filesystem::path dir = GetUserDataDir() / "ocr_debug" / "pending";

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (ec)
    {
        LOG_ERROR("OCR debug remove_all failed: " + ec.message());
        return {};
    }

    ec.clear();
    std::filesystem::create_directories(dir, ec);
    if (ec)
    {
        LOG_ERROR("OCR debug create_directories failed: " + ec.message());
        return {};
    }

    return dir;
}
}

bool SaveOcrDebugImage(const std::filesystem::path& path, const cv::Mat& img)
{
    if (path.empty() || img.empty())
        return false;

    std::vector<unsigned char> png;

    try
    {
        if (!cv::imencode(".png", img, png))
            return false;
    }
    catch (const cv::Exception& ex)
    {
        LOG_ERROR("OCR debug imencode failed: " + PathToUtf8(path) + " - " + ex.what());
        return false;
    }

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));

    file.close();
    return static_cast<bool>(file);
}

bool SaveOcrDebugText(
    const std::filesystem::path& debugPath,
    const std::string& rawText,
    const std::string& trimmedText,
    float confidence,
    const char* status
)
{
    if (debugPath.empty())
        return false;

    std::filesystem::path path = debugPath;
    path.replace_extension(".txt");

    std::ofstream file(path);
    if (!file)
        return false;

    file << "status: " << status << '\n';
    file << "confidence: " << confidence << '\n';
    file << "raw: " << rawText << '\n';
    file << "trimmed: " << trimmedText << '\n';
    file.close();
    return static_cast<bool>(file);
}

OcrDebugDump::~OcrDebugDump()
{
    if (!dir_.empty())
    {
        std::error_code ignored;
        std::filesystem::remove_all(dir_, ignored);
    }
}

bool OcrDebugDump::Start(const cv::Mat& source, const cv::Mat& gray, bool savePrepared)
{
    dir_ = PrepareOcrDebugDir();

    if (dir_.empty())
        return false;

    if (!SaveOcrDebugImage(dir_ / "source.png", source) || (savePrepared && !SaveOcrDebugImage(dir_ / "prepared.png", gray)))
        return false;

    cv::cvtColor(gray, rows_, cv::COLOR_GRAY2BGR);

    return true;
}

std::filesystem::path OcrDebugDump::SaveRow(
    std::size_t index,
    const cv::Mat& rowGray,
    const cv::Mat& textGray,
    const cv::Rect& rowRect,
    int textX
)
{
    if (!SaveOcrDebugImage(RowPath(index, "row"), rowGray) || !SaveOcrDebugImage(RowPath(index, "text"), textGray))
        rowsSaved_ = false;

    cv::rectangle(rows_, rowRect, cv::Scalar(0, 255, 0), 2);
    cv::line(rows_, cv::Point(textX, rowRect.y), cv::Point(textX, rowRect.y + rowRect.height), cv::Scalar(255, 0, 0), 2);

    return RowPath(index, "read");
}

bool OcrDebugDump::Finish(std::chrono::steady_clock::time_point deadline)
{
    if (!rowsSaved_ || std::chrono::steady_clock::now() >= deadline || !SaveOcrDebugImage(dir_ / "rows_detected.png", rows_) ||
        std::chrono::steady_clock::now() >= deadline)
        return false;

    const auto latest = dir_.parent_path() / "latest";
    std::error_code ec;
    std::filesystem::remove_all(latest, ec);
    if (!ec)
        std::filesystem::rename(dir_, latest, ec);
    if (ec)
    {
        LOG_ERROR("OCR debug publish failed: " + ec.message());
        return false;
    }

    dir_.clear();
    LOG_INFO("OCR debug screenshots: " + PathToUtf8(latest));
    return true;
}

std::filesystem::path OcrDebugDump::RowPath(std::size_t index, const char* suffix) const
{
    std::ostringstream name;
    name << "row_" << std::setw(2) << std::setfill('0') << index << "_" << suffix << ".png";
    return dir_ / name.str();
}
