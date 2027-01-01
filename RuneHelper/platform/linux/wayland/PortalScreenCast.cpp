#include "PortalScreenCast.h"

#include "PortalVideoFormat.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <utility>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>

#include <unistd.h>

#include <dbus/dbus.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/utils/result.h>

#include <opencv2/imgproc.hpp>
#include <opencv2/core.hpp>

#include "common/ExceptionLogging.h"
#include "common/Logger.h"

namespace
{
constexpr long long kFrameWantedWindowMs = 1000;
constexpr long long kFrameIntervalMs = 1000 / PortalVideoFormat::kMaxProcessingFrameRate;

long long NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr const char* kPortalService = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kScreenCastInterface = "org.freedesktop.portal.ScreenCast";
constexpr const char* kRequestInterface = "org.freedesktop.portal.Request";

constexpr dbus_uint32_t kSourceTypeMonitor = 1;
constexpr dbus_uint32_t kCursorModeHidden = 1;
constexpr dbus_uint32_t kPersistUntilRevoked = 2;

constexpr int kCreateSessionTimeoutMs = 30000;
constexpr int kSelectSourcesTimeoutMs = 120000;
constexpr int kStartTimeoutMs = 300000;
constexpr int kOpenRemoteTimeoutMs = 30000;
constexpr int kDispatchWaitMs = 100;

std::string RandomToken()
{
    static std::mt19937 engine(std::random_device{}());
    std::uniform_int_distribution<int> distribution(0, 0x7fffffff);

    return "runehelper" + std::to_string(distribution(engine));
}

std::string RequestPath(const std::string& sender, const std::string& token)
{
    return std::string(kPortalPath) + "/request/" + sender + "/" + token;
}

std::string SenderPart(DBusConnection* connection)
{
    const char* unique = dbus_bus_get_unique_name(connection);

    if (!unique)
        return {};

    std::string sender(unique[0] == ':' ? unique + 1 : unique);

    for (char& ch : sender)
    {
        if (ch == '.')
            ch = '_';
    }

    return sender;
}

void AppendVariantString(DBusMessageIter* dict, const char* key, const char* value)
{
    DBusMessageIter entry;
    DBusMessageIter variant;

    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, DBUS_TYPE_STRING_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

void AppendVariantUint(DBusMessageIter* dict, const char* key, dbus_uint32_t value)
{
    DBusMessageIter entry;
    DBusMessageIter variant;

    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, DBUS_TYPE_UINT32_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

void AppendVariantBool(DBusMessageIter* dict, const char* key, dbus_bool_t value)
{
    DBusMessageIter entry;
    DBusMessageIter variant;

    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, DBUS_TYPE_BOOLEAN_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

struct PortalResponse
{
    bool received = false;
    dbus_uint32_t code = 1;
    std::string sessionHandle;
    std::string restoreToken;
    dbus_uint32_t nodeId = 0;
    bool hasNode = false;
    cv::Point position{ 0, 0 };
    bool hasPosition = false;
    cv::Size size;
};

void ParseStreamProperties(DBusMessageIter* props, PortalResponse& response)
{
    DBusMessageIter dict;

    for (dbus_message_iter_recurse(props, &dict); dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY;
         dbus_message_iter_next(&dict))
    {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&dict, &entry);

        const char* key = nullptr;
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);

        const bool isPosition = key && std::strcmp(key, "position") == 0;
        const bool isSize = key && std::strcmp(key, "size") == 0;

        if (!isPosition && !isSize)
            continue;

        DBusMessageIter value;
        dbus_message_iter_recurse(&entry, &value);

        if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_STRUCT)
            continue;

        DBusMessageIter pair;
        dbus_message_iter_recurse(&value, &pair);

        dbus_int32_t first = 0;
        dbus_int32_t second = 0;

        dbus_message_iter_get_basic(&pair, &first);
        dbus_message_iter_next(&pair);
        dbus_message_iter_get_basic(&pair, &second);

        if (isPosition)
        {
            response.position = cv::Point(static_cast<int>(first), static_cast<int>(second));
            response.hasPosition = true;
        }
        else
        {
            response.size = cv::Size(static_cast<int>(first), static_cast<int>(second));
        }
    }
}

void ParseResults(DBusMessageIter* results, PortalResponse& response)
{
    DBusMessageIter dict;

    for (dbus_message_iter_recurse(results, &dict); dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY;
         dbus_message_iter_next(&dict))
    {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&dict, &entry);

        const char* key = nullptr;
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);

        DBusMessageIter value;
        dbus_message_iter_recurse(&entry, &value);

        if (!key)
            continue;

        if (std::strcmp(key, "session_handle") == 0 && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING)
        {
            const char* handle = nullptr;
            dbus_message_iter_get_basic(&value, &handle);

            if (handle)
                response.sessionHandle = handle;
        }
        else if (std::strcmp(key, "restore_token") == 0 && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING)
        {
            const char* token = nullptr;
            dbus_message_iter_get_basic(&value, &token);

            if (token)
                response.restoreToken = token;
        }
        else if (std::strcmp(key, "streams") == 0 && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_ARRAY)
        {
            DBusMessageIter streams;
            dbus_message_iter_recurse(&value, &streams);

            if (dbus_message_iter_get_arg_type(&streams) == DBUS_TYPE_STRUCT)
            {
                DBusMessageIter stream;
                dbus_message_iter_recurse(&streams, &stream);
                dbus_message_iter_get_basic(&stream, &response.nodeId);
                response.hasNode = true;

                dbus_message_iter_next(&stream);

                if (dbus_message_iter_get_arg_type(&stream) == DBUS_TYPE_ARRAY)
                    ParseStreamProperties(&stream, response);
            }
        }
    }
}

DBusHandlerResult HandleResponseSignal(DBusConnection*, DBusMessage* message, void* data)
{
    if (!dbus_message_is_signal(message, kRequestInterface, "Response"))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    auto* response = static_cast<PortalResponse*>(data);

    DBusMessageIter iter;

    if (!dbus_message_iter_init(message, &iter))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    dbus_message_iter_get_basic(&iter, &response->code);
    dbus_message_iter_next(&iter);

    if (dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY)
        ParseResults(&iter, *response);

    response->received = true;
    return DBUS_HANDLER_RESULT_HANDLED;
}

bool WaitForResponse(DBusConnection* connection, PortalResponse& response, int timeoutMs, const std::atomic<bool>& cancelled)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

    while (!response.received)
    {
        if (cancelled.load())
        {
            LOG_INFO("Portal screencast: stopped waiting for the portal because RuneHelper is shutting down");
            return false;
        }

        if (!dbus_connection_read_write_dispatch(connection, kDispatchWaitMs))
            return false;

        if (std::chrono::steady_clock::now() > deadline)
        {
            LOG_ERROR("Portal screencast: timed out waiting for a portal response");
            return false;
        }
    }

    return response.code == 0;
}

bool HoldsFrame(const spa_data& data, int width, int height, int stride)
{
    if (!data.data || !data.chunk || data.chunk->size == 0 || (data.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) != 0)
        return false;

    if (stride < width * 4)
        return false;

    const std::uint64_t end = static_cast<std::uint64_t>(data.chunk->offset) + static_cast<std::uint64_t>(stride) * height;

    return end <= data.maxsize;
}
}

struct PortalScreenCast::Impl
{
    DBusConnection* connection = nullptr;
    std::string sessionHandle;

    pw_thread_loop* loop = nullptr;
    pw_context* context = nullptr;
    pw_core* core = nullptr;
    pw_stream* stream = nullptr;
    spa_hook streamListener{};

    int pipewireFd = -1;
    std::atomic<bool> running{ false };
    std::atomic<bool> cancelled{ false };
    std::atomic<bool> streamFailed{ false };
    std::atomic<bool> streaming{ false };

    std::mutex frameMutex;
    std::atomic<long long> frameWantedAtMs{ 0 };
    long long lastFrameAtMs = 0;
    PortalFrame frame;
    PortalFrameRequest request;
    std::uint64_t requestVersion = 0;
    bool active = true;
    cv::Point position{ 0, 0 };
    bool hasPosition = false;
    cv::Size logicalSize;
    spa_video_info format{};

    bool ConnectBus();
    bool CreateSession(const std::string& sender);
    bool SelectSources(const std::string& sender, const std::string& restoreToken);
    std::optional<dbus_uint32_t> StartStream(const std::string& sender, std::string& restoreToken);
    bool OpenPipeWireRemote();
    bool ConnectStream(dbus_uint32_t nodeId);
    void SetActive(bool enabled);
    void AppendSessionHandle(DBusMessageIter* args) const;

    void OnParamChanged(std::uint32_t id, const spa_pod* param);
    void OnProcess();

    static void ParamChanged(void* data, std::uint32_t id, const spa_pod* param);
    static void Process(void* data);
    static void StateChanged(void* data, pw_stream_state old, pw_stream_state state, const char* error);

    static const pw_stream_events kEvents;
};

void PortalScreenCast::Impl::ParamChanged(void* data, std::uint32_t id, const spa_pod* param)
{
    RunLoggingExceptions("Portal screencast param_changed", [&] { static_cast<Impl*>(data)->OnParamChanged(id, param); });
}

void PortalScreenCast::Impl::Process(void* data)
{
    RunLoggingExceptions("Portal screencast process", [&] { static_cast<Impl*>(data)->OnProcess(); });
}

void PortalScreenCast::Impl::StateChanged(void* data, pw_stream_state old, pw_stream_state state, const char* error)
{
    auto& self = *static_cast<Impl*>(data);
    self.streaming = state == PW_STREAM_STATE_STREAMING;
    if (state == PW_STREAM_STATE_ERROR || (state == PW_STREAM_STATE_UNCONNECTED && old != PW_STREAM_STATE_UNCONNECTED))
        self.streamFailed = true;

    RunLoggingExceptions(
        "Portal screencast state_changed",
        [&]
        {
            LOG_INFO(
                std::string("Portal screencast: stream state ") + pw_stream_state_as_string(old) + " -> " +
                pw_stream_state_as_string(state) + (error ? std::string(" (") + error + ")" : std::string())
            );
        }
    );
}

const pw_stream_events PortalScreenCast::Impl::kEvents = []() noexcept
{
    pw_stream_events events{};
    events.version = PW_VERSION_STREAM_EVENTS;
    events.state_changed = &PortalScreenCast::Impl::StateChanged;
    events.param_changed = &PortalScreenCast::Impl::ParamChanged;
    events.process = &PortalScreenCast::Impl::Process;
    return events;
}();

void PortalScreenCast::Impl::OnParamChanged(std::uint32_t id, const spa_pod* param)
{
    if (!param || id != SPA_PARAM_Format)
        return;

    spa_video_info info{};

    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0)
        return;

    if (info.media_type != SPA_MEDIA_TYPE_video || info.media_subtype != SPA_MEDIA_SUBTYPE_raw)
        return;

    if (spa_format_video_raw_parse(param, &info.info.raw) < 0)
        return;

    {
        std::lock_guard lock(frameMutex);
        frame = {};
        ++requestVersion;
    }
    lastFrameAtMs = 0;
    format = info;

    LOG_INFO(
        "Portal screencast: negotiated " + std::to_string(info.info.raw.size.width) + "x" + std::to_string(info.info.raw.size.height) +
        " format " + std::to_string(static_cast<int>(info.info.raw.format)) + ", frame rate " +
        std::to_string(info.info.raw.framerate.num) + "/" + std::to_string(info.info.raw.framerate.denom)
    );
}

namespace
{
cv::Rect ToFramePixels(const cv::Rect& logicalRect, const cv::Size& logical, const cv::Size& frame)
{
    if (logical == frame)
        return logicalRect;

    const double scaleX = static_cast<double>(frame.width) / logical.width;
    const double scaleY = static_cast<double>(frame.height) / logical.height;
    const int left = static_cast<int>(std::floor(logicalRect.x * scaleX));
    const int top = static_cast<int>(std::floor(logicalRect.y * scaleY));
    const int right = static_cast<int>(std::ceil((logicalRect.x + logicalRect.width) * scaleX));
    const int bottom = static_cast<int>(std::ceil((logicalRect.y + logicalRect.height) * scaleY));
    return cv::Rect(left, top, right - left, bottom - top) & cv::Rect(0, 0, frame.width, frame.height);
}
}

void PortalScreenCast::Impl::OnProcess()
{
    pw_buffer* buffer = pw_stream_dequeue_buffer(stream);
    if (!buffer)
        return;

    struct Requeue
    {
        pw_stream* stream;
        pw_buffer* buffer;

        ~Requeue() { pw_stream_queue_buffer(stream, buffer); }
    } requeue{ stream, buffer };

    const long long now = NowMs();
    const spa_fraction rate = format.info.raw.framerate;
    const bool highRate =
        rate.denom != 0 && rate.num > static_cast<std::uint64_t>(rate.denom) * PortalVideoFormat::kMaxProcessingFrameRate;
    if (now - frameWantedAtMs.load() > kFrameWantedWindowMs || (highRate && now - lastFrameAtMs < kFrameIntervalMs))
        return;

    spa_buffer* spaBuffer = buffer->buffer;
    if (spaBuffer->n_datas == 0)
        return;

    const spa_data& data = spaBuffer->datas[0];
    const int width = static_cast<int>(format.info.raw.size.width);
    const int height = static_cast<int>(format.info.raw.size.height);
    const int stride = data.chunk && data.chunk->stride > 0 ? data.chunk->stride : width * 4;
    if (width <= 0 || height <= 0 || !HoldsFrame(data, width, height, stride))
        return;

    PortalFrameRequest requested;
    std::uint64_t version;
    {
        std::lock_guard lock(frameMutex);
        requested = request;
        version = requestVersion;
    }

    PortalFrame converted;
    converted.pixelSize = cv::Size(width, height);
    converted.receivedAtMs = now;
    converted.variableRate = rate.num == 0 || rate.denom == 0;
    converted.logicalSize = requested.logicalSize;
    if (converted.logicalSize.empty() && converted.pixelSize == requested.fallbackPhysicalSize)
        converted.logicalSize = requested.fallbackLogicalSize;
    if (converted.logicalSize.empty())
        converted.logicalSize = converted.pixelSize;

    const cv::Rect clipped = requested.region & cv::Rect(cv::Point(), converted.logicalSize);
    if (!clipped.empty())
    {
        const cv::Rect pixels = ToFramePixels(clipped, converted.logicalSize, converted.pixelSize);
        if (pixels.empty())
            return;

        unsigned char* pixelsData = static_cast<unsigned char*>(data.data) + data.chunk->offset;
        const cv::Mat wrapped(height, width, CV_8UC4, pixelsData, static_cast<std::size_t>(stride));
        switch (format.info.raw.format)
        {
        case SPA_VIDEO_FORMAT_BGRx:
        case SPA_VIDEO_FORMAT_BGRA: cv::cvtColor(wrapped(pixels), converted.gray, cv::COLOR_BGRA2GRAY); break;
        case SPA_VIDEO_FORMAT_RGBx:
        case SPA_VIDEO_FORMAT_RGBA: cv::cvtColor(wrapped(pixels), converted.gray, cv::COLOR_RGBA2GRAY); break;
        default: return;
        }
        if (converted.gray.size() != clipped.size())
            cv::resize(converted.gray, converted.gray, clipped.size(), 0, 0, cv::INTER_AREA);
    }

    std::lock_guard lock(frameMutex);
    if (requestVersion == version && frameWantedAtMs.load() != 0)
    {
        frame = std::move(converted);
        lastFrameAtMs = now;
    }
}

void PortalScreenCast::Impl::SetActive(bool enabled)
{
    if (active == enabled || !loop || !stream)
        return;

    pw_thread_loop_lock(loop);
    const int result = pw_stream_set_active(stream, enabled);
    pw_thread_loop_unlock(loop);
    if (result < 0)
        streamFailed = true;
    else
        active = enabled;
}

PortalScreenCast::PortalScreenCast() : impl_(std::make_unique<Impl>()) {}

PortalScreenCast::~PortalScreenCast()
{
    Stop();
}

bool PortalScreenCast::IsRunning() const
{
    return impl_->running.load();
}

bool PortalScreenCast::IsStreaming() const
{
    return impl_->streaming.load();
}

bool PortalScreenCast::HasFailed() const
{
    return impl_->streamFailed.load();
}

void PortalScreenCast::Cancel()
{
    impl_->cancelled = true;
}

bool PortalScreenCast::Cancelled() const
{
    return impl_->cancelled.load();
}

void PortalScreenCast::Suspend()
{
    if (!impl_->running.load())
        return;

    if (impl_->active)
    {
        impl_->frameWantedAtMs = 0;
        impl_->SetActive(false);
        std::lock_guard lock(impl_->frameMutex);
        impl_->frame = {};
        ++impl_->requestVersion;
    }
}

PortalFrame PortalScreenCast::LatestFrame(const PortalFrameRequest& request)
{
    const long long now = NowMs();
    PortalFrame frame;
    bool restart = false;
    {
        std::lock_guard lock(impl_->frameMutex);
        const long long previous = impl_->frameWantedAtMs.exchange(now);
        restart = impl_->frame.Expired(now, IsStreaming());
        if (restart || request != impl_->request || previous == 0 || now - previous > kFrameWantedWindowMs)
        {
            impl_->request = request;
            ++impl_->requestVersion;
            impl_->frame = {};
        }
        frame = impl_->frame;
    }
    if (restart)
        impl_->SetActive(false);
    impl_->SetActive(true);
    return frame;
}

cv::Point PortalScreenCast::FramePosition() const
{
    return impl_->position;
}

bool PortalScreenCast::HasFramePosition() const
{
    return impl_->hasPosition;
}

cv::Size PortalScreenCast::FrameLogicalSize() const
{
    return impl_->logicalSize;
}

namespace
{
bool CallAndWait(
    DBusConnection* connection,
    DBusMessage* message,
    const std::string& requestPath,
    PortalResponse& response,
    int timeoutMs,
    const std::atomic<bool>& cancelled
)
{
    const std::string match = "type='signal',interface='" + std::string(kRequestInterface) + "',path='" + requestPath + "'";

    DBusError error;
    dbus_error_init(&error);

    dbus_bus_add_match(connection, match.c_str(), &error);
    dbus_connection_flush(connection);

    if (dbus_error_is_set(&error))
    {
        LOG_ERROR(std::string("Portal screencast: add_match failed: ") + error.message);
        dbus_error_free(&error);
        dbus_message_unref(message);
        return false;
    }

    dbus_connection_add_filter(connection, HandleResponseSignal, &response, nullptr);

    DBusMessage* reply = dbus_connection_send_with_reply_and_block(connection, message, timeoutMs, &error);
    dbus_message_unref(message);

    bool ok = false;

    if (!reply)
    {
        LOG_ERROR(std::string("Portal screencast: call failed: ") + (error.message ? error.message : "unknown"));
        dbus_error_free(&error);
    }
    else
    {
        dbus_message_unref(reply);
        ok = WaitForResponse(connection, response, timeoutMs, cancelled);
    }

    dbus_connection_remove_filter(connection, HandleResponseSignal, &response);
    dbus_bus_remove_match(connection, match.c_str(), nullptr);
    return ok;
}

DBusMessage* NewScreenCastCall(const char* method)
{
    return dbus_message_new_method_call(kPortalService, kPortalPath, kScreenCastInterface, method);
}
}

bool PortalScreenCast::Impl::ConnectBus()
{
    DBusError error;
    dbus_error_init(&error);

    connection = dbus_bus_get(DBUS_BUS_SESSION, &error);

    if (!connection)
    {
        LOG_ERROR(std::string("Portal screencast: no session bus: ") + (error.message ? error.message : "unknown"));
        dbus_error_free(&error);
        return false;
    }

    dbus_connection_set_exit_on_disconnect(connection, FALSE);
    return true;
}

void PortalScreenCast::Impl::AppendSessionHandle(DBusMessageIter* args) const
{
    const char* session = sessionHandle.c_str();
    dbus_message_iter_append_basic(args, DBUS_TYPE_OBJECT_PATH, &session);
}

bool PortalScreenCast::Impl::CreateSession(const std::string& sender)
{
    const std::string handleToken = RandomToken();
    const std::string sessionToken = RandomToken();

    DBusMessage* message = NewScreenCastCall("CreateSession");
    DBusMessageIter args;
    DBusMessageIter options;

    dbus_message_iter_init_append(message, &args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
    AppendVariantString(&options, "handle_token", handleToken.c_str());
    AppendVariantString(&options, "session_handle_token", sessionToken.c_str());
    dbus_message_iter_close_container(&args, &options);

    PortalResponse response;

    if (!CallAndWait(connection, message, RequestPath(sender, handleToken), response, kCreateSessionTimeoutMs, cancelled))
    {
        LOG_ERROR("Portal screencast: CreateSession failed");
        return false;
    }

    sessionHandle = response.sessionHandle;

    if (sessionHandle.empty())
    {
        LOG_ERROR("Portal screencast: portal returned no session handle");
        return false;
    }

    return true;
}

bool PortalScreenCast::Impl::SelectSources(const std::string& sender, const std::string& restoreToken)
{
    const std::string handleToken = RandomToken();

    DBusMessage* message = NewScreenCastCall("SelectSources");
    DBusMessageIter args;
    DBusMessageIter options;

    dbus_message_iter_init_append(message, &args);
    AppendSessionHandle(&args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
    AppendVariantString(&options, "handle_token", handleToken.c_str());
    AppendVariantUint(&options, "types", kSourceTypeMonitor);
    AppendVariantBool(&options, "multiple", FALSE);
    AppendVariantUint(&options, "cursor_mode", kCursorModeHidden);
    AppendVariantUint(&options, "persist_mode", kPersistUntilRevoked);

    if (!restoreToken.empty())
        AppendVariantString(&options, "restore_token", restoreToken.c_str());

    dbus_message_iter_close_container(&args, &options);

    PortalResponse response;

    if (!CallAndWait(connection, message, RequestPath(sender, handleToken), response, kSelectSourcesTimeoutMs, cancelled))
    {
        LOG_ERROR("Portal screencast: SelectSources failed");
        return false;
    }

    return true;
}

std::optional<dbus_uint32_t> PortalScreenCast::Impl::StartStream(const std::string& sender, std::string& restoreToken)
{
    const std::string handleToken = RandomToken();

    DBusMessage* message = NewScreenCastCall("Start");
    DBusMessageIter args;
    DBusMessageIter options;

    const char* parent = "";

    dbus_message_iter_init_append(message, &args);
    AppendSessionHandle(&args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &parent);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
    AppendVariantString(&options, "handle_token", handleToken.c_str());
    dbus_message_iter_close_container(&args, &options);

    PortalResponse response;

    if (!CallAndWait(connection, message, RequestPath(sender, handleToken), response, kStartTimeoutMs, cancelled))
    {
        LOG_ERROR("Portal screencast: Start failed or was denied");
        return std::nullopt;
    }

    if (!response.hasNode)
    {
        LOG_ERROR("Portal screencast: portal returned no stream");
        return std::nullopt;
    }

    if (response.hasPosition)
    {
        position = response.position;
        hasPosition = true;
    }

    logicalSize = response.size;

    if (!response.restoreToken.empty())
        restoreToken = response.restoreToken;

    return response.nodeId;
}

bool PortalScreenCast::Impl::OpenPipeWireRemote()
{
    DBusError error;
    dbus_error_init(&error);

    DBusMessage* message = NewScreenCastCall("OpenPipeWireRemote");
    DBusMessageIter args;
    DBusMessageIter options;

    dbus_message_iter_init_append(message, &args);
    AppendSessionHandle(&args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
    dbus_message_iter_close_container(&args, &options);

    DBusMessage* reply = dbus_connection_send_with_reply_and_block(connection, message, kOpenRemoteTimeoutMs, &error);
    dbus_message_unref(message);

    if (!reply)
    {
        LOG_ERROR(std::string("Portal screencast: OpenPipeWireRemote failed: ") + (error.message ? error.message : "unknown"));
        dbus_error_free(&error);
        return false;
    }

    const bool received = dbus_message_get_args(reply, &error, DBUS_TYPE_UNIX_FD, &pipewireFd, DBUS_TYPE_INVALID);
    dbus_message_unref(reply);

    if (!received)
    {
        LOG_ERROR("Portal screencast: portal returned no pipewire fd");
        dbus_error_free(&error);
        return false;
    }

    return true;
}

bool PortalScreenCast::Impl::ConnectStream(dbus_uint32_t nodeId)
{
    pw_init(nullptr, nullptr);

    loop = pw_thread_loop_new("runehelper-capture", nullptr);

    if (!loop)
    {
        LOG_ERROR("Portal screencast: pw_thread_loop_new failed");
        return false;
    }

    pw_thread_loop_lock(loop);

    context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);

    if (context)
    {
        core = pw_context_connect_fd(context, pipewireFd, nullptr, 0);
        pipewireFd = -1;
    }

    if (!core)
    {
        LOG_ERROR("Portal screencast: could not connect to the pipewire remote");
        pw_thread_loop_unlock(loop);
        return false;
    }

    stream = pw_stream_new(
        core,
        "runehelper-capture",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", nullptr)
    );

    if (!stream)
    {
        LOG_ERROR("Portal screencast: pw_stream_new failed");
        pw_thread_loop_unlock(loop);
        return false;
    }

    pw_stream_add_listener(stream, &streamListener, &kEvents, this);

    std::uint8_t podBuffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));

    auto params = PortalVideoFormat::BuildParams(&builder);

    const int connectResult = pw_stream_connect(
        stream,
        PW_DIRECTION_INPUT,
        nodeId,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
        params.data(),
        static_cast<std::uint32_t>(params.size())
    );

    pw_thread_loop_unlock(loop);

    if (connectResult < 0)
    {
        LOG_ERROR("Portal screencast: pw_stream_connect failed: " + std::string(spa_strerror(connectResult)));
        return false;
    }

    if (pw_thread_loop_start(loop) < 0)
    {
        LOG_ERROR("Portal screencast: pw_thread_loop_start failed");
        return false;
    }

    return true;
}

bool PortalScreenCast::Start(std::string& restoreToken)
{
    if (impl_->running.load())
        return true;

    if (impl_->cancelled.load())
        return false;

    if (!impl_->ConnectBus())
        return false;

    const std::string sender = SenderPart(impl_->connection);

    if (!impl_->CreateSession(sender) || !impl_->SelectSources(sender, restoreToken))
        return false;

    const std::optional<dbus_uint32_t> nodeId = impl_->StartStream(sender, restoreToken);

    if (!nodeId || !impl_->OpenPipeWireRemote())
        return false;

    if (!impl_->ConnectStream(*nodeId))
    {
        Stop();
        return false;
    }

    impl_->running = true;

    LOG_INFO(
        "Portal screencast: capture stream started on node " + std::to_string(*nodeId) +
        (impl_->hasPosition ? " at " + std::to_string(impl_->position.x) + "," + std::to_string(impl_->position.y)
                            : " without a reported position") +
        (impl_->logicalSize.empty()
             ? ", no logical size"
             : ", logical size " + std::to_string(impl_->logicalSize.width) + "x" + std::to_string(impl_->logicalSize.height))
    );
    return true;
}

void PortalScreenCast::Stop()
{
    impl_->running = false;

    if (impl_->loop)
        pw_thread_loop_stop(impl_->loop);

    if (impl_->stream)
    {
        pw_stream_destroy(impl_->stream);
        impl_->stream = nullptr;
    }

    if (impl_->core)
    {
        pw_core_disconnect(impl_->core);
        impl_->core = nullptr;
    }

    if (impl_->context)
    {
        pw_context_destroy(impl_->context);
        impl_->context = nullptr;
    }

    if (impl_->loop)
    {
        pw_thread_loop_destroy(impl_->loop);
        impl_->loop = nullptr;
    }

    if (impl_->pipewireFd >= 0)
    {
        close(impl_->pipewireFd);
        impl_->pipewireFd = -1;
    }

    if (impl_->connection)
    {
        if (!impl_->sessionHandle.empty())
        {
            DBusMessage* message =
                dbus_message_new_method_call(kPortalService, impl_->sessionHandle.c_str(), "org.freedesktop.portal.Session", "Close");

            if (message)
            {
                dbus_connection_send(impl_->connection, message, nullptr);
                dbus_connection_flush(impl_->connection);
                dbus_message_unref(message);
            }

            impl_->sessionHandle.clear();
        }

        dbus_connection_unref(impl_->connection);
        impl_->connection = nullptr;
    }

    {
        std::lock_guard lock(impl_->frameMutex);
        impl_->frame = {};
        impl_->request = {};
        ++impl_->requestVersion;
    }

    impl_->frameWantedAtMs = 0;
    impl_->lastFrameAtMs = 0;
    impl_->streamFailed = false;
    impl_->streaming = false;
    impl_->active = true;
    impl_->position = {};
    impl_->hasPosition = false;
    impl_->logicalSize = {};
    impl_->format = {};
    impl_->cancelled = false;
}
