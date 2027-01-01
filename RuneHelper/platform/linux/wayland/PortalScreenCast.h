#pragma once

#include <memory>
#include <string>

#include <opencv2/core.hpp>

struct PortalFrameRequest
{
    cv::Rect region;
    cv::Size logicalSize;
    cv::Size fallbackPhysicalSize;
    cv::Size fallbackLogicalSize;

    bool operator==(const PortalFrameRequest&) const = default;
};

struct PortalFrame
{
    cv::Mat gray;
    cv::Size logicalSize;
    cv::Size pixelSize;
    long long receivedAtMs = 0;
    bool variableRate = false;

    bool Expired(long long nowMs, bool streaming) const
    {
        return receivedAtMs > 0 && !(variableRate && streaming) && nowMs - receivedAtMs >= 10000;
    }
};

class PortalScreenCast
{
public:
    PortalScreenCast();
    ~PortalScreenCast();

    PortalScreenCast(const PortalScreenCast&) = delete;
    PortalScreenCast& operator=(const PortalScreenCast&) = delete;

    bool Start(std::string& restoreToken);
    void Stop();
    bool IsRunning() const;
    bool IsStreaming() const;
    bool HasFailed() const;

    void Cancel();
    bool Cancelled() const;

    void Suspend();
    PortalFrame LatestFrame(const PortalFrameRequest& request);
    cv::Point FramePosition() const;
    bool HasFramePosition() const;
    cv::Size FrameLogicalSize() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
