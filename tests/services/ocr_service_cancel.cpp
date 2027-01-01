#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include "core/ConfigManager.h"
#include "core/Feature.h"
#include "core/OcrService.h"
#include "platform/GameFocus.h"
#include "platform/PlatformPaths.h"
#include "platform/linux/ScreenCapture.h"
#include "platform/linux/ResourceHelper.h"
#include "ocr/OcrDebug.h"
#include "price/PriceService.h"

namespace
{
using namespace std::chrono_literals;

void Require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template <typename Predicate>
void Wait(Predicate predicate, const char* message)
{
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!predicate())
    {
        Require(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(1ms);
    }
}

enum class Reply
{
    Frame,
    Empty,
    Error
};

class ControlledCapture final : public IScreenCapture
{
public:
    cv::Mat CaptureRegion(cv::Rect& region, const std::stop_token& stop) override
    {
        std::unique_lock lock(mutex_);
        ++entered_;
        condition_.notify_all();
        if (!condition_.wait_for(lock, 10s, [this] { return cancelled_ || !replies_.empty(); }))
            throw std::runtime_error("capture reply timed out");

        if (cancelled_)
        {
            returnedAfterCancel_ = stop.stop_requested();
            return lateFrame_ ? cv::Mat(region.size(), CV_8UC1, cv::Scalar(0)) : cv::Mat{};
        }

        auto [reply, image] = std::move(replies_.front());
        replies_.pop_front();
        if (reply == Reply::Error)
            throw std::runtime_error("capture failed");
        if (reply == Reply::Empty)
            return {};
        return image.empty() ? cv::Mat(region.size(), CV_8UC1, cv::Scalar(0)) : image;
    }

    void Suspend() override { ++suspends; }

    std::atomic<unsigned> suspends{ 0 };

    void Cancel() override
    {
        std::lock_guard lock(mutex_);
        cancelled_ = true;
        condition_.notify_all();
    }

    void Shutdown() override
    {
        std::lock_guard lock(mutex_);
        cancelled_ = false;
        replies_.clear();
    }

    void Respond(Reply reply, cv::Mat image = {})
    {
        std::lock_guard lock(mutex_);
        replies_.emplace_back(reply, std::move(image));
        condition_.notify_all();
    }

    void WaitForCapture(unsigned count)
    {
        std::unique_lock lock(mutex_);
        Require(condition_.wait_for(lock, 10s, [&] { return entered_ >= count; }), "capture did not start");
    }

    bool HasCaptureWithin(std::chrono::milliseconds duration)
    {
        std::unique_lock lock(mutex_);
        const unsigned count = entered_;
        return condition_.wait_for(lock, duration, [&] { return entered_ != count; });
    }

    unsigned Captures()
    {
        std::lock_guard lock(mutex_);
        return entered_;
    }

    void ReturnFrameAfterCancel()
    {
        std::lock_guard lock(mutex_);
        lateFrame_ = true;
    }

    bool ReturnedAfterCancel()
    {
        std::lock_guard lock(mutex_);
        return returnedAfterCancel_;
    }

private:
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::pair<Reply, cv::Mat>> replies_;
    unsigned entered_ = 0;
    bool cancelled_ = false;
    bool returnedAfterCancel_ = false;
    bool lateFrame_ = false;
};

class FrameMarker final : public Feature
{
public:
    std::string Name() const override { return "Frame marker"; }

    void OnFrame(FrameContext& frame) override
    {
        const std::string marker = std::to_string(++frames);
        if (requireLoot && frame.rows.empty())
            return;
        frame.overlay.texts.push_back({ marker });
        frame.debug.lines.push_back({ marker, {}, {} });
    }

    std::atomic<unsigned> frames = 0;
    bool requireLoot = false;
};

struct Fixture
{
    ConfigManager config;
    FeatureRegistry features;
    PriceService prices;
    ControlledCapture* capture = nullptr;
    FrameMarker* marker = nullptr;
    std::unique_ptr<OcrService> service;

    explicit Fixture(bool enabled = true)
    {
        config.Update(
            [&](AppConfig& value)
            {
                value.regionW = 80;
                value.regionH = 80;
                value.ocrEnabled = enabled;
                value.pauseWhenGameInactive = false;
            }
        );
        auto feature = std::make_unique<FrameMarker>();
        marker = feature.get();
        features.Add(std::move(feature));
        auto screen = std::make_unique<ControlledCapture>();
        capture = screen.get();
        service = std::make_unique<OcrService>(config, features, prices, std::move(screen));
    }

    void Start()
    {
        service->Start();
        Wait([&] { return service->Status().state == OcrState::Ready; }, "OCR did not become ready");
    }

    void Frame(unsigned captureNumber, unsigned frameNumber = 1)
    {
        capture->WaitForCapture(captureNumber);
        capture->Respond(Reply::Frame);
        DebugData debug;
        Wait([&] { return service->ConsumeDebugData(debug); }, "frame result was not published");
        Require(debug.lines.size() == 1 && debug.lines.front().ocrText == std::to_string(frameNumber), "wrong debug result");
        OverlayFrame overlay;
        Require(service->ConsumeOverlayFrame(overlay), "overlay was not published");
        Require(overlay.texts.size() == 1 && overlay.texts.front().text == std::to_string(frameNumber), "wrong overlay result");
    }

    void RequireCleared()
    {
        const OcrStatus status = service->Status();
        Require(status.state == OcrState::Stopped && !status.captureFailing && !status.waitingForGame, "status was not reset");
        DebugData debug;
        OverlayFrame overlay;
        Require(!service->ConsumeDebugData(debug), "stale debug result after stop");
        Require(!service->ConsumeOverlayFrame(overlay), "stale overlay after stop");
    }
};

void TestRestart()
{
    Fixture fixture;
    fixture.Start();
    fixture.capture->WaitForCapture(1);
    fixture.capture->Respond(Reply::Frame);
    fixture.capture->WaitForCapture(2);
    Require(fixture.marker->frames == 1, "frame was not processed");
    fixture.service->RequestSingleSnapshot();
    auto interrupted = fixture.service->RequestDebugDump();
    fixture.service->Stop();
    Require(!interrupted.get(), "cancelled debug dump reported success");
    fixture.RequireCleared();

    fixture.config.Update([](AppConfig& value) { value.ocrEnabled = false; });
    fixture.service->RequestSingleSnapshot();
    fixture.service->RequestDebugDump();
    fixture.Start();
    Require(!fixture.capture->HasCaptureWithin(300ms) && fixture.capture->Captures() == 2, "old commands survived restart");
    DebugData debug;
    OverlayFrame overlay;
    Require(!fixture.service->ConsumeDebugData(debug), "old debug data survived restart");
    Require(!fixture.service->ConsumeOverlayFrame(overlay), "old overlay survived restart");
    fixture.service->RequestSingleSnapshot();
    fixture.Frame(3, 2);
    Require(!std::filesystem::exists(GetUserDataDir() / "ocr_debug/latest/source.png"), "old dump command survived restart");
}

void TestRecovery()
{
    Fixture fixture;
    fixture.Start();
    for (unsigned attempt = 1; attempt <= 3; ++attempt)
    {
        fixture.capture->WaitForCapture(attempt);
        fixture.capture->Respond(Reply::Empty);
    }
    fixture.capture->WaitForCapture(4);
    Require(fixture.service->Status().captureFailing, "missing capture failure status");
    fixture.Frame(4);
    Require(!fixture.service->Status().captureFailing, "capture failure status did not clear");
    fixture.capture->WaitForCapture(5);
    fixture.capture->Respond(Reply::Error);
    fixture.Frame(6, 2);
    Require(fixture.marker->frames == 2, "failed captures reached features");
}

void TestStaleOverlay(Reply failure)
{
    Fixture fixture;
    fixture.Start();
    fixture.Frame(1);
    OverlayFrame frame;
    for (unsigned i = 2; i <= 4; ++i)
    {
        fixture.capture->WaitForCapture(i);
        Require(!fixture.service->ConsumeOverlayFrame(frame), "transient capture error cleared overlay");
        fixture.capture->Respond(failure);
    }
    fixture.capture->WaitForCapture(5);
    Require(fixture.service->Status().captureFailing, "no warning for repeated failures");
    Require(fixture.service->ConsumeOverlayFrame(frame) && frame.Empty(), "failed capture left stale overlay");
    fixture.Frame(5, 2);
    Require(!fixture.service->Status().captureFailing, "capture did not recover");

    fixture.capture->WaitForCapture(6);
    fixture.config.Update([](AppConfig& config) { config.regionW = 0; });
    fixture.capture->Respond(Reply::Frame);
    Wait([&] { return fixture.service->ConsumeOverlayFrame(frame) && frame.Empty(); }, "invalid region left stale overlay");
}

void TestQuantityChange(const char* imagePath)
{
    const cv::Mat panel = cv::imread(imagePath, cv::IMREAD_GRAYSCALE);
    Require(panel.cols >= 530 && panel.rows >= 703, "unexpected panel dimensions");
    cv::Mat edited = panel.clone();
    panel(cv::Rect(508, 683, 13, 20)).copyTo(edited(cv::Rect(516, 368, 13, 20)));
    Require(SimilarImages(panel, edited), "expected a change smaller than the global threshold");

    Fixture fixture;
    fixture.config.Update(
        [&](AppConfig& config)
        {
            config.regionW = panel.cols;
            config.regionH = panel.rows;
        }
    );
    fixture.Start();
    fixture.capture->WaitForCapture(1);
    fixture.capture->Respond(Reply::Frame, panel);
    fixture.capture->WaitForCapture(2);
    DebugData debug;
    Require(fixture.service->ConsumeDebugData(debug) && debug.lines.at(4).ocrText == "1x Swift Alloy", "wrong initial quantity");
    for (unsigned i = 2; i <= 20; ++i)
    {
        fixture.capture->Respond(Reply::Frame, edited);
        fixture.capture->WaitForCapture(i + 1);
        if (fixture.service->ConsumeDebugData(debug))
            break;
    }
    Require(debug.lines.at(4).ocrText == "2x Swift Alloy", "small quantity change not detected automatically");
}

void TestDisabledCommands()
{
    Fixture fixture(false);
    fixture.Start();
    Require(!fixture.capture->HasCaptureWithin(200ms) && fixture.capture->Captures() == 0, "disabled OCR captured a frame");
    Require(fixture.capture->suspends > 0, "disabled OCR did not suspend capture");
    fixture.service->RequestSingleSnapshot();
    fixture.Frame(1);
    Require(!std::filesystem::exists(GetUserDataDir() / "ocr_debug/latest/source.png"), "snapshot created a debug dump");
    fixture.capture->WaitForCapture(2);
    std::this_thread::sleep_for(2100ms);
    fixture.capture->Respond(Reply::Empty);
    Require(!fixture.capture->HasCaptureWithin(300ms) && fixture.capture->Captures() == 2, "snapshot window did not expire");
    const auto folder = GetUserDataDir() / "ocr_debug";
    std::ofstream(folder) << "unwritable";
    auto failed = fixture.service->RequestDebugDump();
    fixture.Frame(3, 2);
    Require(!failed.get(), "failed debug dump reported success");
    std::filesystem::remove(folder);
    auto done = fixture.service->RequestDebugDump();
    fixture.capture->WaitForCapture(4);
    fixture.capture->Respond(Reply::Frame);
    fixture.capture->WaitForCapture(5);
    fixture.capture->Respond(Reply::Frame);
    Require(done.get(), "debug dump was not processed");
    Require(std::filesystem::exists(GetUserDataDir() / "ocr_debug/latest/source.png"), "debug image was not saved");
}

void TestDumpDeadline()
{
    const auto folder = GetUserDataDir() / "ocr_debug";
    const auto marker = folder / "latest/marker";
    std::filesystem::create_directories(marker.parent_path());
    std::ofstream(marker) << "previous";

    Fixture fixture(false);
    fixture.Start();
    const auto deadline = std::chrono::steady_clock::now() + 300ms;
    auto active = fixture.service->RequestDebugDump(deadline);
    fixture.capture->WaitForCapture(1);
    auto queued = fixture.service->RequestDebugDump(deadline);
    std::this_thread::sleep_until(deadline);
    fixture.capture->Respond(Reply::Frame);
    Require(active.wait_for(3s) == std::future_status::ready && !active.get(), "late capture produced a debug dump");
    Require(queued.wait_for(3s) == std::future_status::ready && !queued.get(), "expired queued request survived");
    fixture.service->Stop();
    {
        OcrDebugDump dump;
        cv::Mat image(40, 40, CV_8UC1, cv::Scalar(1));
        Require(dump.Start(image, image, false), "cannot stage debug dump");
        Require(!dump.Finish(deadline), "expired dump replaced previous files");
    }
    Require(std::filesystem::exists(marker) && !std::filesystem::exists(folder / "pending"), "expired dump left files behind");
}

void TestFreshReads(const char* imagePath)
{
    const cv::Mat panel = cv::imread(imagePath, cv::IMREAD_GRAYSCALE);
    const auto blend = [&](double amount)
    {
        cv::Mat edited = panel.clone();
        const cv::Rect target(516, 368, 13, 20);
        cv::addWeighted(panel(cv::Rect(508, 683, 13, 20)), amount, panel(target), 1.0 - amount, 0, edited(target));
        return edited;
    };
    const auto first = blend(0.58);
    const auto second = blend(0.59);
    Require(SimilarImages(first, second), "expected a sub-threshold edit");
    OCR ocr;
    Require(ocr.Init(EmbeddedTextModel("en")), "text model missing");
    OcrRowCache cache;
    const auto initial = ocr.RecognizeLoot(first, &cache).at(4).text;
    const auto fresh = ocr.RecognizeLoot(second).at(4).text;
    bool saved = false;
    Require(ocr.RecognizeLoot(second, &cache, &saved).at(4).text == fresh && saved, "debug OCR reused an old quantity");
    Require(ocr.RecognizeLoot(second, &cache).at(4).text == fresh, "debug OCR did not refresh cached rows");

    Fixture fixture;
    fixture.config.Update(
        [&](AppConfig& config)
        {
            config.regionW = panel.cols;
            config.regionH = panel.rows;
        }
    );
    fixture.Start();
    fixture.capture->WaitForCapture(1);
    fixture.capture->Respond(Reply::Frame, first);
    fixture.capture->WaitForCapture(2);
    DebugData debug;
    Require(fixture.service->ConsumeDebugData(debug) && debug.lines.at(4).ocrText == initial, "wrong first read");
    fixture.service->RequestSingleSnapshot();
    fixture.capture->Respond(Reply::Frame, first);
    fixture.capture->WaitForCapture(3);
    fixture.capture->Respond(Reply::Frame, second);
    fixture.capture->WaitForCapture(4);
    Require(fixture.service->ConsumeDebugData(debug) && debug.lines.at(4).ocrText == fresh, "snapshot reused old rows");
    std::this_thread::sleep_for(5050ms);
    fixture.capture->Respond(Reply::Frame, first);
    fixture.capture->WaitForCapture(5);
    Require(fixture.service->ConsumeDebugData(debug) && debug.lines.at(4).ocrText == initial, "periodic read reused old rows");
}

void TestUnchangedFrames()
{
    Fixture fixture;
    fixture.Start();
    fixture.Frame(1);
    for (unsigned capture = 2; capture <= 4; ++capture)
    {
        fixture.capture->WaitForCapture(capture);
        fixture.capture->Respond(Reply::Frame);
    }
    fixture.capture->WaitForCapture(5);
    Require(fixture.marker->frames == 1, "unchanged frames were rebuilt");
    fixture.config.Update([](AppConfig& config) { ++config.overlayOffsetX; });
    fixture.capture->Respond(Reply::Frame);
    fixture.Frame(6, 2);
}

void TestMenuClose(const char* imagePath)
{
    const cv::Mat panel = cv::imread(imagePath, cv::IMREAD_GRAYSCALE);
    Require(!panel.empty(), "test panel did not load");
    Fixture fixture;
    fixture.marker->requireLoot = true;
    fixture.config.Update(
        [&](AppConfig& value)
        {
            value.regionW = panel.cols;
            value.regionH = panel.rows;
        }
    );
    fixture.Start();
    fixture.capture->WaitForCapture(1);
    fixture.capture->Respond(Reply::Frame, panel);
    fixture.capture->WaitForCapture(2);
    OverlayFrame overlay;
    Require(fixture.service->ConsumeOverlayFrame(overlay) && !overlay.Empty(), "loot overlay was not shown");

    const auto closedAt = std::chrono::steady_clock::now();
    fixture.capture->Respond(Reply::Frame);
    fixture.capture->WaitForCapture(3);
    if (fixture.service->ConsumeOverlayFrame(overlay))
        Require(!overlay.Empty(), "one transient frame hid the overlay");

    fixture.capture->Respond(Reply::Frame, cv::Mat(panel.size(), CV_8UC1, cv::Scalar(30)));
    Wait([&] { return fixture.service->ConsumeOverlayFrame(overlay) && overlay.Empty(); }, "closed menu kept a stale overlay");
    std::printf(
        "menu clear after first closed frame: %.1f ms\n",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - closedAt).count()
    );

    fixture.capture->WaitForCapture(4);
    fixture.capture->Respond(Reply::Frame);
    fixture.capture->WaitForCapture(5);
    if (fixture.service->ConsumeOverlayFrame(overlay))
        Require(overlay.Empty(), "stale overlay reappeared over the game");

    bool reopened = false;
    for (unsigned capture = 5; capture < 17 && !reopened; ++capture)
    {
        fixture.capture->Respond(Reply::Frame, panel);
        fixture.capture->WaitForCapture(capture + 1);
        reopened = fixture.service->ConsumeOverlayFrame(overlay) && !overlay.Empty();
    }
    Require(reopened, "overlay did not return when the menu reopened");
}

void TestLateFrame()
{
    Fixture fixture;
    fixture.capture->ReturnFrameAfterCancel();
    fixture.Start();
    fixture.capture->WaitForCapture(1);
    fixture.service->Stop();
    Require(fixture.capture->ReturnedAfterCancel(), "capture was not cancelled");
    Require(fixture.marker->frames == 0, "cancelled capture reached frame processing");
    fixture.RequireCleared();
}
}

GameFocus QueryGameFocus()
{
    return GameFocus::Unknown;
}

bool GameFocusSupported()
{
    return false;
}

cv::Mat CaptureRegion(cv::Rect&, const std::stop_token&)
{
    return {};
}

void SuspendCapture() {}

void CancelCapture() {}

void ShutdownCapture() {}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 1;

    cv::setNumThreads(1);

    std::string temporary = (std::filesystem::temp_directory_path() / "runehelper-ocr-service-XXXXXX").string();
    if (!mkdtemp(temporary.data()))
        return 1;
    if (setenv("XDG_CONFIG_HOME", temporary.c_str(), 1) != 0)
        return 1;

    int failures = 0;
    const auto run = [&](const char* name, auto test)
    {
        try
        {
            test();
            std::printf("PASS %s\n", name);
        }
        catch (const std::exception& error)
        {
            ++failures;
            std::fprintf(stderr, "FAIL %s: %s\n", name, error.what());
        }
    };
    run("cancel active capture and discard late frame", TestLateFrame);
    run("restart clears commands and results", TestRestart);
    run("capture recovery", TestRecovery);
    run("overlay after empty capture", [] { TestStaleOverlay(Reply::Empty); });
    run("overlay after capture exception", [] { TestStaleOverlay(Reply::Error); });
    run("quantity change within a row", [&] { TestQuantityChange(argv[1]); });
    run("unchanged frames only rebuild on changes", TestUnchangedFrames);
    run("close and reopen loot menu", [&] { TestMenuClose(argv[1]); });
    run("snapshot and debug dump with disabled OCR", TestDisabledCommands);
    run("expired debug requests", TestDumpDeadline);
    run("forced, periodic and debug reads refresh cached quantities", [&] { TestFreshReads(argv[1]); });
    std::filesystem::remove_all(temporary);
    return failures == 0 ? 0 : 1;
}
