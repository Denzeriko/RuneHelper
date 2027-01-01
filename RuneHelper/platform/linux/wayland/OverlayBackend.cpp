#include "platform/OverlayBackend.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <opencv2/imgproc.hpp>

#include "WaylandSession.h"
#include "common/Logger.h"
#include "ui/OverlayRenderer.h"
#include "ui/OverlayState.h"

namespace
{
constexpr int kBufferSlots = 2;
constexpr int kDirtyMargin = 2;

class WaylandOverlayBackend final : public OverlayBackend
{
public:
    bool Init(const char* title, int width, int height) override;
    void Shutdown() override;

    bool IsRunning() const override;
    bool NeedsRedraw() const override;
    void PumpEvents() override;
    void Render(const OverlayState& state) override;

    void SetVisible(bool visible) override;
    void SetClickThrough(bool enabled) override;
    void SetAlwaysOnTop(bool enabled) override;
    void BringToTop() override;

private:
    static void HandleConfigure(
        void* data,
        zwlr_layer_surface_v1* surface,
        std::uint32_t serial,
        std::uint32_t width,
        std::uint32_t height
    );
    static void HandleClosed(void* data, zwlr_layer_surface_v1* surface);
    static void HandleBufferRelease(void* data, wl_buffer* buffer);

    bool CreateSurface(const WaylandOutput* output, const cv::Rect& rect);
    void SetGeometry(const WaylandOutput& output, const cv::Rect& rect);
    void DestroySurface();
    void Hide();
    void ApplyInputRegion();
    void EnsureConfigured();
    void Draw();

    const WaylandOutput* CurrentOutput() const;
    cv::Rect ComputeContentRect() const;
    int AcquireBuffer(int width, int height);

    WaylandSession session_;
    wl_surface* surface_ = nullptr;
    zwlr_layer_surface_v1* layerSurface_ = nullptr;
    std::uint32_t outputName_ = 0;
    bool hasOutput_ = false;
    WaylandShmBuffer buffers_[kBufferSlots];
    bool busy_[kBufferSlots] = { false, false };

    OverlayState state_;
    cv::Rect surfaceRect_;
    cv::Rect requestedRect_;
    bool needsRedraw_ = true;

    bool running_ = false;
    bool visible_ = false;
    bool mapped_ = false;
    bool clickThrough_ = true;
    bool alwaysOnTop_ = true;
    bool configured_ = false;
    std::string namespace_ = "runehelper";

    static const zwlr_layer_surface_v1_listener kLayerSurfaceListener;
    static const wl_buffer_listener kBufferListener;
};

const zwlr_layer_surface_v1_listener WaylandOverlayBackend::kLayerSurfaceListener = { &WaylandOverlayBackend::HandleConfigure,
                                                                                      &WaylandOverlayBackend::HandleClosed };

const wl_buffer_listener WaylandOverlayBackend::kBufferListener = { &WaylandOverlayBackend::HandleBufferRelease };

void WaylandOverlayBackend::HandleConfigure(
    void* data,
    zwlr_layer_surface_v1* surface,
    std::uint32_t serial,
    std::uint32_t width,
    std::uint32_t height
)
{
    auto* backend = static_cast<WaylandOverlayBackend*>(data);
    zwlr_layer_surface_v1_ack_configure(surface, serial);

    if (width > 0 && height > 0)
    {
        backend->surfaceRect_.width = static_cast<int>(width);
        backend->surfaceRect_.height = static_cast<int>(height);
    }

    backend->configured_ = true;
    backend->needsRedraw_ = true;
}

void WaylandOverlayBackend::HandleClosed(void* data, zwlr_layer_surface_v1*)
{
    auto* backend = static_cast<WaylandOverlayBackend*>(data);
    backend->DestroySurface();
}

void WaylandOverlayBackend::HandleBufferRelease(void* data, wl_buffer* buffer)
{
    auto* backend = static_cast<WaylandOverlayBackend*>(data);

    for (int i = 0; i < kBufferSlots; ++i)
    {
        if (backend->buffers_[i].Buffer() == buffer)
            backend->busy_[i] = false;
    }
}

bool WaylandOverlayBackend::Init(const char* title, int, int)
{
    if (title && *title)
        namespace_ = title;

    if (!session_.Connect())
        return false;

    if (!session_.LayerShell())
    {
        LOG_ERROR("Wayland overlay requires zwlr_layer_shell_v1, which this compositor does not support");
        return false;
    }

    running_ = true;
    visible_ = true;
    LOG_INFO("Wayland layer-shell overlay backend initialized");
    return true;
}

bool WaylandOverlayBackend::CreateSurface(const WaylandOutput* output, const cv::Rect& rect)
{
    if (!output)
        return false;

    surface_ = wl_compositor_create_surface(session_.Compositor());

    if (!surface_)
    {
        LOG_ERROR("Wayland overlay failed to create a surface");
        return false;
    }

    layerSurface_ = zwlr_layer_shell_v1_get_layer_surface(
        session_.LayerShell(),
        surface_,
        output->output,
        alwaysOnTop_ ? ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY : ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        namespace_.c_str()
    );

    if (!layerSurface_)
    {
        LOG_ERROR("Wayland overlay failed to create a layer surface");
        wl_surface_destroy(surface_);
        surface_ = nullptr;
        return false;
    }

    outputName_ = output->globalName;
    hasOutput_ = true;
    configured_ = false;
    mapped_ = false;
    needsRedraw_ = true;

    zwlr_layer_surface_v1_add_listener(layerSurface_, &kLayerSurfaceListener, this);
    zwlr_layer_surface_v1_set_anchor(layerSurface_, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    SetGeometry(*output, rect);
    zwlr_layer_surface_v1_set_keyboard_interactivity(layerSurface_, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(layerSurface_, -1);

    ApplyInputRegion();
    return true;
}

void WaylandOverlayBackend::SetGeometry(const WaylandOutput& output, const cv::Rect& rect)
{
    if (requestedRect_ == rect)
        return;

    const bool sizeChanged = requestedRect_.size() != rect.size();
    requestedRect_ = rect;
    surfaceRect_.x = rect.x;
    surfaceRect_.y = rect.y;
    zwlr_layer_surface_v1_set_margin(layerSurface_, rect.y - output.y, 0, 0, rect.x - output.x);
    if (sizeChanged)
    {
        surfaceRect_.width = rect.width;
        surfaceRect_.height = rect.height;
        zwlr_layer_surface_v1_set_size(layerSurface_, static_cast<unsigned int>(rect.width), static_cast<unsigned int>(rect.height));
    }
}

void WaylandOverlayBackend::DestroySurface()
{
    for (int i = 0; i < kBufferSlots; ++i)
    {
        buffers_[i].Destroy();
        busy_[i] = false;
    }

    if (layerSurface_)
    {
        zwlr_layer_surface_v1_destroy(layerSurface_);
        layerSurface_ = nullptr;
    }

    if (surface_)
    {
        wl_surface_destroy(surface_);
        surface_ = nullptr;
    }

    session_.Flush();

    configured_ = false;
    mapped_ = false;
    outputName_ = 0;
    hasOutput_ = false;
    surfaceRect_ = cv::Rect();
    requestedRect_ = cv::Rect();
    needsRedraw_ = true;
}

void WaylandOverlayBackend::Shutdown()
{
    running_ = false;
    visible_ = false;

    DestroySurface();
    session_.Disconnect();
}

bool WaylandOverlayBackend::IsRunning() const
{
    return running_;
}

bool WaylandOverlayBackend::NeedsRedraw() const
{
    return needsRedraw_;
}

void WaylandOverlayBackend::PumpEvents()
{
    if (!running_)
        return;

    session_.DispatchNonBlocking();
    session_.Flush();
}

void WaylandOverlayBackend::Hide()
{
    if (surface_)
        DestroySurface();
    needsRedraw_ = false;
}

void WaylandOverlayBackend::ApplyInputRegion()
{
    if (!surface_)
        return;

    if (clickThrough_)
    {
        wl_region* region = wl_compositor_create_region(session_.Compositor());
        wl_surface_set_input_region(surface_, region);
        wl_region_destroy(region);
    }
    else
    {
        wl_surface_set_input_region(surface_, nullptr);
    }
}

void WaylandOverlayBackend::EnsureConfigured()
{
    if (!layerSurface_ || !surface_ || configured_)
        return;

    wl_surface_commit(surface_);
    session_.Roundtrip();
}

const WaylandOutput* WaylandOverlayBackend::CurrentOutput() const
{
    if (!hasOutput_)
        return nullptr;

    return session_.OutputByName(outputName_);
}

cv::Rect WaylandOverlayBackend::ComputeContentRect() const
{
    return OverlayRenderer::ContentBounds(state_);
}

int WaylandOverlayBackend::AcquireBuffer(int width, int height)
{
    const int stride = width * 4;

    for (int i = 0; i < kBufferSlots; ++i)
    {
        if (busy_[i])
            continue;

        WaylandShmBuffer& buffer = buffers_[i];

        if (buffer.IsValid() && buffer.Width() == width && buffer.Height() == height)
            return i;

        if (!buffer.Create(session_.Shm(), width, height, stride, WL_SHM_FORMAT_ARGB8888))
            return -1;

        wl_buffer_add_listener(buffer.Buffer(), &kBufferListener, this);

        return i;
    }

    return -1;
}

void WaylandOverlayBackend::Draw()
{
    if (!surface_ || !configured_ || surfaceRect_.empty())
        return;

    const int slot = AcquireBuffer(surfaceRect_.width, surfaceRect_.height);

    if (slot < 0)
    {
        needsRedraw_ = true;
        return;
    }

    WaylandShmBuffer& buffer = buffers_[slot];
    cv::Mat canvas(surfaceRect_.height, surfaceRect_.width, CV_8UC4, buffer.Data(), static_cast<std::size_t>(buffer.Stride()));
    canvas.setTo(cv::Scalar(0, 0, 0, 0));
    OverlayRenderer::Paint(canvas, surfaceRect_.tl(), state_);

    busy_[slot] = true;
    wl_surface_attach(surface_, buffer.Buffer(), 0, 0);
    wl_surface_damage_buffer(surface_, 0, 0, canvas.cols, canvas.rows);
    wl_surface_commit(surface_);
    session_.Flush();

    mapped_ = true;
    needsRedraw_ = false;
}

void WaylandOverlayBackend::Render(const OverlayState& state)
{
    if (!running_ || !session_.LayerShell())
        return;

    if (!visible_)
    {
        state_ = state;
        Hide();
        return;
    }

    state_ = state;

    cv::Rect content = ComputeContentRect();
    if (content.empty())
    {
        Hide();
        return;
    }
    content = cv::Rect(
        content.x - kDirtyMargin,
        content.y - kDirtyMargin,
        content.width + 2 * kDirtyMargin,
        content.height + 2 * kDirtyMargin
    );

    const WaylandOutput* current = CurrentOutput();
    const WaylandOutput* target = nullptr;

    if (current && !(content & cv::Rect(current->x, current->y, current->LogicalWidth(), current->LogicalHeight())).empty())
    {
        target = current;
    }

    if (!target)
        target = session_.OutputAt(content.x, content.y);

    if (!target)
        target = session_.PrimaryOutput();

    if (!target)
    {
        Hide();
        return;
    }

    content &= cv::Rect(target->x, target->y, target->LogicalWidth(), target->LogicalHeight());
    if (content.empty())
    {
        Hide();
        return;
    }

    if (!surface_ || current != target)
    {
        DestroySurface();

        if (!CreateSurface(target, content))
            return;
    }
    else
        SetGeometry(*target, content);

    if (!mapped_)
        EnsureConfigured();

    Draw();
}

void WaylandOverlayBackend::SetVisible(bool visible)
{
    if (visible_ == visible)
        return;

    visible_ = visible;

    if (!visible_)
        Hide();
    else
        needsRedraw_ = true;
}

void WaylandOverlayBackend::SetClickThrough(bool enabled)
{
    if (clickThrough_ == enabled)
        return;

    clickThrough_ = enabled;
    ApplyInputRegion();

    if (surface_)
    {
        wl_surface_commit(surface_);
        session_.Flush();
    }
}

void WaylandOverlayBackend::SetAlwaysOnTop(bool enabled)
{
    if (alwaysOnTop_ == enabled)
        return;

    alwaysOnTop_ = enabled;

    if (!layerSurface_)
        return;

    if (zwlr_layer_surface_v1_get_version(layerSurface_) >= ZWLR_LAYER_SURFACE_V1_SET_LAYER_SINCE_VERSION)
    {
        zwlr_layer_surface_v1_set_layer(
            layerSurface_,
            alwaysOnTop_ ? ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY : ZWLR_LAYER_SHELL_V1_LAYER_TOP
        );

        wl_surface_commit(surface_);
        session_.Flush();
        return;
    }

    DestroySurface();
}

void WaylandOverlayBackend::BringToTop()
{
    if (!surface_ || !mapped_)
        return;

    wl_surface_commit(surface_);
    session_.Flush();
}
}

std::unique_ptr<OverlayBackend> CreateOverlayBackend()
{
    return std::make_unique<WaylandOverlayBackend>();
}
