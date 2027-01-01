#include "DesktopDuplication.h"

#include <windows.h>

#include <dxgi1_2.h>

#include <cmath>

#include <opencv2/imgproc.hpp>

#include "common/Logger.h"
#include "platform/CaptureGeometry.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kFrameWaitMs = 16;

void LogFailure(const char* what, HRESULT hr)
{
    char buffer[128];
    sprintf_s(buffer, "%s failed: 0x%08X", what, static_cast<unsigned>(hr));
    LOG_ERROR(buffer);
}

bool OutputContains(const cv::Rect& region, const RECT& rc)
{
    return OutputCoversRegion(cv::Rect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top), region);
}

bool IsRecoverableDxgiError(HRESULT hr)
{
    return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_ACCESS_LOST ||
           hr == DXGI_ERROR_INVALID_CALL;
}

cv::Rect ToTexturePixels(const cv::Rect& local, int outputWidth, int outputHeight, const D3D11_TEXTURE2D_DESC& texture)
{
    const int textureWidth = static_cast<int>(texture.Width);
    const int textureHeight = static_cast<int>(texture.Height);

    if (textureWidth == outputWidth && textureHeight == outputHeight)
        return local;

    const double scaleX = static_cast<double>(textureWidth) / outputWidth;
    const double scaleY = static_cast<double>(textureHeight) / outputHeight;

    const int left = static_cast<int>(std::floor(local.x * scaleX));
    const int top = static_cast<int>(std::floor(local.y * scaleY));
    const int right = static_cast<int>(std::ceil((local.x + local.width) * scaleX));
    const int bottom = static_cast<int>(std::ceil((local.y + local.height) * scaleY));

    return cv::Rect(left, top, right - left, bottom - top) & cv::Rect(0, 0, textureWidth, textureHeight);
}
}

bool DesktopDuplication::HasCachedFrame(const cv::Rect& region) const
{
    return !lastFrame_.empty() && lastFrameRegion_ == region;
}

bool DesktopDuplication::CoversRegion(const cv::Rect& region) const
{
    return initialized_ &&
           OutputCoversRegion({ outputLeft_, outputTop_, outputRight_ - outputLeft_, outputBottom_ - outputTop_ }, region);
}

bool DesktopDuplication::InitForRegion(const cv::Rect& region)
{
    Shutdown();

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.GetAddressOf()));

    if (FAILED(hr))
    {
        LOG_ERROR("CreateDXGIFactory1 failed");
        return false;
    }

    ComPtr<IDXGIAdapter1> selectedAdapter;
    ComPtr<IDXGIOutput> selectedOutput;

    LOG_INFO(
        "InitForRegion region: x=" + std::to_string(region.x) + " y=" + std::to_string(region.y) +
        " w=" + std::to_string(region.width) + " h=" + std::to_string(region.height)
    );

    for (UINT adapterIndex = 0;; ++adapterIndex)
    {
        ComPtr<IDXGIAdapter1> adapter;
        hr = factory->EnumAdapters1(adapterIndex, &adapter);

        if (hr == DXGI_ERROR_NOT_FOUND)
            break;

        if (FAILED(hr))
            continue;

        DXGI_ADAPTER_DESC1 adapterDesc{};
        adapter->GetDesc1(&adapterDesc);

        if (adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            continue;

        for (UINT outputIndex = 0;; ++outputIndex)
        {
            ComPtr<IDXGIOutput> output;
            hr = adapter->EnumOutputs(outputIndex, &output);

            if (hr == DXGI_ERROR_NOT_FOUND)
                break;

            if (FAILED(hr))
                continue;

            DXGI_OUTPUT_DESC outputDesc{};
            output->GetDesc(&outputDesc);

            RECT rc = outputDesc.DesktopCoordinates;

            LOG_INFO(
                "Output: left=" + std::to_string(rc.left) + " top=" + std::to_string(rc.top) + " right=" + std::to_string(rc.right) +
                " bottom=" + std::to_string(rc.bottom)
            );

            if (!OutputContains(region, rc))
                continue;

            selectedAdapter = adapter;
            selectedOutput = output;

            outputLeft_ = rc.left;
            outputTop_ = rc.top;
            outputRight_ = rc.right;
            outputBottom_ = rc.bottom;

            break;
        }

        if (selectedAdapter && selectedOutput)
            break;
    }

    if (!selectedAdapter || !selectedOutput)
    {
        LOG_ERROR("No matching output found for region");
        return false;
    }

    D3D_FEATURE_LEVEL featureLevel{};

    hr = D3D11CreateDevice(
        selectedAdapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        flags,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &device_,
        &featureLevel,
        &context_
    );

    if (FAILED(hr))
    {
        LOG_ERROR("D3D11CreateDevice failed");
        return false;
    }

    ComPtr<IDXGIOutput1> output1;
    hr = selectedOutput.As(&output1);

    if (FAILED(hr))
    {
        LOG_ERROR("IDXGIOutput1 query failed");
        return false;
    }

    hr = output1->DuplicateOutput(device_.Get(), &duplication_);

    if (FAILED(hr))
    {
        LogFailure("DuplicateOutput", hr);
        return false;
    }

    initialized_ = true;

    LOG_INFO("Desktop Duplication initialized");

    return true;
}

void DesktopDuplication::Shutdown()
{
    stagingTexture_.Reset();
    stagingWidth_ = 0;
    stagingHeight_ = 0;
    stagingFormat_ = DXGI_FORMAT_UNKNOWN;

    lastFrame_.release();
    lastFrameRegion_ = cv::Rect();

    duplication_.Reset();
    context_.Reset();
    device_.Reset();

    initialized_ = false;

    outputLeft_ = 0;
    outputTop_ = 0;
    outputRight_ = 0;
    outputBottom_ = 0;
}

cv::Mat DesktopDuplication::CaptureRegion(const cv::Rect& region)
{
    if (region.width <= 0 || region.height <= 0)
        return {};

    if (!CoversRegion(region))
    {
        const HMONITOR monitor = MonitorFromPoint({ region.x, region.y }, MONITOR_DEFAULTTONULL);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!monitor || !GetMonitorInfoW(monitor, &info) || !OutputContains(region, info.rcMonitor))
        {
            if (initialized_)
                Shutdown();
            return {};
        }
        if (!InitForRegion(region))
            return {};
    }

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<IDXGIResource> desktopResource;

    const HRESULT hr = duplication_->AcquireNextFrame(kFrameWaitMs, &frameInfo, &desktopResource);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT)
        return HasCachedFrame(region) ? lastFrame_.clone() : cv::Mat();

    if (FAILED(hr))
    {
        LogFailure("AcquireNextFrame", hr);

        if (IsRecoverableDxgiError(hr))
            Shutdown();

        return {};
    }

    if (frameInfo.LastPresentTime.QuadPart == 0 && HasCachedFrame(region))
    {
        duplication_->ReleaseFrame();
        return lastFrame_.clone();
    }

    FrameCopy copy = CopyFrame(region, desktopResource);
    duplication_->ReleaseFrame();

    if (copy.resetDevice)
        Shutdown();

    if (copy.gray.empty())
        return {};

    if (copy.gray.size() != region.size())
        cv::resize(copy.gray, copy.gray, region.size(), 0, 0, cv::INTER_AREA);

    lastFrame_ = copy.gray;
    lastFrameRegion_ = region;

    return copy.gray;
}

DesktopDuplication::FrameCopy DesktopDuplication::CopyFrame(const cv::Rect& region, const ComPtr<IDXGIResource>& desktopResource)
{
    ComPtr<ID3D11Texture2D> desktopTexture;

    if (FAILED(desktopResource.As(&desktopTexture)))
        return {};

    D3D11_TEXTURE2D_DESC desktopDesc{};
    desktopTexture->GetDesc(&desktopDesc);

    const int localX = region.x - outputLeft_;
    const int localY = region.y - outputTop_;

    const int outputWidth = outputRight_ - outputLeft_;
    const int outputHeight = outputBottom_ - outputTop_;

    if (localX < 0 || localY < 0 || localX + region.width > outputWidth || localY + region.height > outputHeight)
    {
        LOG_ERROR(
            "Capture region is outside selected output: "
            "region x=" +
            std::to_string(region.x) + " y=" + std::to_string(region.y) + " w=" + std::to_string(region.width) +
            " h=" + std::to_string(region.height) + " output left=" + std::to_string(outputLeft_) +
            " top=" + std::to_string(outputTop_) + " right=" + std::to_string(outputRight_) +
            " bottom=" + std::to_string(outputBottom_) + " localX=" + std::to_string(localX) + " localY=" + std::to_string(localY)
        );

        return { {}, true };
    }

    const cv::Rect source =
        ToTexturePixels(cv::Rect(localX, localY, region.width, region.height), outputWidth, outputHeight, desktopDesc);

    if (source.empty())
        return {};

    if (source.size() != region.size() && !loggedScaledDesktop_)
    {
        loggedScaledDesktop_ = true;

        LOG_INFO(
            "Desktop Duplication: the output image is " + std::to_string(desktopDesc.Width) + "x" +
            std::to_string(desktopDesc.Height) + " but Windows reports the output as " + std::to_string(outputWidth) + "x" +
            std::to_string(outputHeight) + ", so the region is mapped to the image pixels"
        );
    }

    const HRESULT staging = EnsureStagingTexture(source.size(), desktopDesc.Format);

    if (FAILED(staging))
        return { {}, IsRecoverableDxgiError(staging) };

    D3D11_BOX srcBox{};
    srcBox.left = static_cast<UINT>(source.x);
    srcBox.top = static_cast<UINT>(source.y);
    srcBox.right = static_cast<UINT>(source.x + source.width);
    srcBox.bottom = static_cast<UINT>(source.y + source.height);
    srcBox.front = 0;
    srcBox.back = 1;

    context_->CopySubresourceRegion(stagingTexture_.Get(), 0, 0, 0, 0, desktopTexture.Get(), 0, &srcBox);

    D3D11_MAPPED_SUBRESOURCE mapped{};

    const HRESULT mapResult = context_->Map(stagingTexture_.Get(), 0, D3D11_MAP_READ, 0, &mapped);

    if (FAILED(mapResult))
    {
        LogFailure("Map", mapResult);
        return { {}, IsRecoverableDxgiError(mapResult) };
    }

    FrameCopy copy;

    cv::Mat bgra(source.height, source.width, CV_8UC4, mapped.pData, mapped.RowPitch);
    cv::cvtColor(bgra, copy.gray, cv::COLOR_BGRA2GRAY);

    context_->Unmap(stagingTexture_.Get(), 0);

    return copy;
}

HRESULT DesktopDuplication::EnsureStagingTexture(const cv::Size& size, DXGI_FORMAT format)
{
    D3D11_TEXTURE2D_DESC stagingDesc{};
    stagingDesc.Width = static_cast<UINT>(size.width);
    stagingDesc.Height = static_cast<UINT>(size.height);
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    stagingDesc.Format = format;
    stagingDesc.SampleDesc.Count = 1;
    stagingDesc.SampleDesc.Quality = 0;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;

    if (stagingTexture_ && stagingWidth_ == stagingDesc.Width && stagingHeight_ == stagingDesc.Height &&
        stagingFormat_ == stagingDesc.Format)
        return S_OK;

    stagingTexture_.Reset();

    const HRESULT hr = device_->CreateTexture2D(&stagingDesc, nullptr, &stagingTexture_);

    if (FAILED(hr))
    {
        char buf[256];
        sprintf_s(
            buf,
            "CreateTexture2D failed: hr=0x%08X w=%u h=%u format=%u",
            static_cast<unsigned>(hr),
            stagingDesc.Width,
            stagingDesc.Height,
            stagingDesc.Format
        );

        LOG_ERROR(buf);

        char reason[128];
        sprintf_s(reason, "Device removed reason: 0x%08X", static_cast<unsigned>(device_->GetDeviceRemovedReason()));
        LOG_ERROR(reason);

        return hr;
    }

    stagingWidth_ = stagingDesc.Width;
    stagingHeight_ = stagingDesc.Height;
    stagingFormat_ = stagingDesc.Format;

    return S_OK;
}
