#include "core/Feature.h"

#include <algorithm>

#include "common/ExceptionLogging.h"
#include "common/Logger.h"

void FeatureRegistry::Add(std::unique_ptr<Feature> feature)
{
    features_.push_back(std::move(feature));
    panelKeys_.emplace_back();
}

bool FeatureRegistry::InitAll(ConfigManager& configManager)
{
    bool ok = true;

    for (const auto& feature : features_)
    {
        const std::string context = "Feature " + feature->Name() + " init";
        bool initialised = false;

        RunLoggingExceptions(context.c_str(), [&] { initialised = feature->Init(configManager); });

        if (initialised)
            continue;

        LOG_ERROR("Feature failed to initialise: " + feature->Name());
        ok = false;
    }

    return ok;
}

void FeatureRegistry::ShutdownAll()
{
    for (auto it = features_.rbegin(); it != features_.rend(); ++it)
        (*it)->Shutdown();
}

void FeatureRegistry::NotifyRegionChanged()
{
    for (const auto& feature : features_)
        feature->OnRegionChanged();
}

void FeatureRegistry::RunFrame(FrameContext& frame)
{
    for (const auto& feature : features_)
        feature->OnFrame(frame);
}

std::uint64_t FeatureRegistry::FrameRevision() const
{
    std::uint64_t revision = 0;
    for (const auto& feature : features_)
        revision += feature->FrameRevision();
    return revision;
}

bool FeatureRegistry::NeedsFrame() const
{
    return std::any_of(features_.begin(), features_.end(), [](const auto& feature) { return feature->NeedsFrame(); });
}

bool FeatureRegistry::UpdatePanels(const AppConfig& config, std::chrono::steady_clock::time_point now)
{
    bool changed = false;
    for (std::size_t i = 0; i < features_.size(); ++i)
    {
        const auto key = features_[i]->PanelKey(config, now);
        if (panelKeys_[i] != key)
        {
            panelKeys_[i] = key;
            changed = true;
        }
    }

    if (!changed)
        return false;

    panels_.clear();
    for (std::size_t i = 0; i < features_.size(); ++i)
    {
        if (panelKeys_[i])
            panels_.push_back(features_[i]->BuildPanel(*panelKeys_[i], panels_));
    }

    return true;
}
