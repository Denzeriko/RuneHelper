#include <cstdlib>
#include <iostream>

#include <spa/pod/filter.h>

#include "platform/linux/wayland/PortalVideoFormat.h"

namespace
{
int failures = 0;

void Check(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << message << '\n';
        ++failures;
    }
}

const spa_pod* SourceFormat(spa_pod_builder* builder, std::uint32_t rate, std::uint32_t pixelFormat)
{
    spa_rectangle size{ 2560, 1440 };
    spa_fraction framerate{ rate, 1 };

    return static_cast<const spa_pod*>(spa_pod_builder_add_object(
        builder,
        SPA_TYPE_OBJECT_Format,
        SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType,
        SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype,
        SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format,
        SPA_POD_Id(pixelFormat),
        SPA_FORMAT_VIDEO_size,
        SPA_POD_Rectangle(&size),
        SPA_FORMAT_VIDEO_framerate,
        SPA_POD_Fraction(&framerate)
    ));
}

bool Compatible(const spa_pod* source, const spa_pod* sink)
{
    std::uint8_t result[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(result, sizeof(result));
    return spa_pod_filter(&builder, nullptr, source, sink) >= 0;
}

void CheckRate(std::uint32_t rate, bool preferred)
{
    std::uint8_t sinkBuffer[1024];
    spa_pod_builder sinkBuilder = SPA_POD_BUILDER_INIT(sinkBuffer, sizeof(sinkBuffer));
    const auto params = PortalVideoFormat::BuildParams(&sinkBuilder);

    for (const auto pixelFormat : { SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBA })
    {
        std::uint8_t sourceBuffer[1024];
        spa_pod_builder sourceBuilder = SPA_POD_BUILDER_INIT(sourceBuffer, sizeof(sourceBuffer));
        const auto* source = SourceFormat(&sourceBuilder, rate, pixelFormat);
        Check(Compatible(source, params[0]) == preferred, "Unexpected compatibility of the original low-rate offer");
        Check(Compatible(source, params[1]), "The fallback must accept the compositor's frame rate");
    }

    std::uint8_t sourceBuffer[1024];
    spa_pod_builder sourceBuilder = SPA_POD_BUILDER_INIT(sourceBuffer, sizeof(sourceBuffer));
    const auto* unsupported = SourceFormat(&sourceBuilder, rate, SPA_VIDEO_FORMAT_NV12);
    Check(!Compatible(unsupported, params[0]) && !Compatible(unsupported, params[1]), "Unsupported pixel formats must stay excluded");
}
}

int main()
{
    CheckRate(0, true);
    CheckRate(10, true);
    CheckRate(15, true);
    CheckRate(60, false);
    CheckRate(144, false);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
