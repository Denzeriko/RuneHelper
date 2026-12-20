#pragma once

#include <array>
#include <cstdint>

#include <spa/param/video/format-utils.h>

namespace PortalVideoFormat
{
constexpr std::uint32_t kMaxProcessingFrameRate = 15;

inline const spa_pod* RawVideoFormat(spa_pod_builder* builder, std::uint32_t maxFrameRate)
{
    spa_rectangle sizeDefault{ 1920, 1080 };
    spa_rectangle sizeMin{ 1, 1 };
    spa_rectangle sizeMax{ 8192, 8192 };
    spa_fraction rateDefault{ 10, 1 };
    spa_fraction rateMin{ 0, 1 };
    spa_fraction rateMax{ maxFrameRate, 1 };

    return static_cast<const spa_pod*>(spa_pod_builder_add_object(
        builder,
        SPA_TYPE_OBJECT_Format,
        SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType,
        SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype,
        SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format,
        SPA_POD_CHOICE_ENUM_Id(
            5,
            SPA_VIDEO_FORMAT_BGRx,
            SPA_VIDEO_FORMAT_BGRx,
            SPA_VIDEO_FORMAT_RGBx,
            SPA_VIDEO_FORMAT_BGRA,
            SPA_VIDEO_FORMAT_RGBA
        ),
        SPA_FORMAT_VIDEO_size,
        SPA_POD_CHOICE_RANGE_Rectangle(&sizeDefault, &sizeMin, &sizeMax),
        SPA_FORMAT_VIDEO_framerate,
        SPA_POD_CHOICE_RANGE_Fraction(&rateDefault, &rateMin, &rateMax)
    ));
}

inline std::array<const spa_pod*, 2> BuildParams(spa_pod_builder* builder)
{
    // Keep the original low-rate offer first. Some compositors (COSMIC in particular)
    // advertise a fixed frame rate, so also accept higher rates and sample them locally.
    return { RawVideoFormat(builder, kMaxProcessingFrameRate), RawVideoFormat(builder, 1000) };
}
}
