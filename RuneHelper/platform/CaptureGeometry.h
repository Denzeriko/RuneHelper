#pragma once

#include <opencv2/core.hpp>

#include <cstdint>

inline bool OutputCoversRegion(const cv::Rect& bounds, const cv::Rect& region)
{
    return !region.empty() && region.x >= bounds.x && region.y >= bounds.y &&
           static_cast<std::int64_t>(region.x) + region.width <= static_cast<std::int64_t>(bounds.x) + bounds.width &&
           static_cast<std::int64_t>(region.y) + region.height <= static_cast<std::int64_t>(bounds.y) + bounds.height;
}

inline cv::Rect CapturedRegion(const cv::Rect& region, const cv::Point& origin, const cv::Size& logicalSize)
{
    return region & cv::Rect(origin, logicalSize);
}
