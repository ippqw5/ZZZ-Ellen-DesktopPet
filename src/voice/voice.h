#pragma once

#include "desktop/profile.h"
#include "scene/scene.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace zzz {
struct SpeechFrame {
    bool speaking = false;
    MouthPose mouth{};
};

struct VoiceCatalogEntry {
    std::string id;
    std::string file;
    std::string text;
    double seconds = 0.0;
    std::string sourceName;
    std::string wwiseId;
    std::string sha256;
};

struct VoiceTriggerConfig {
    std::string trigger;
    bool enabled = true;
    double cooldownSeconds = 0.0;
    double chance = 1.0;
    std::vector<std::string> voices;
};

struct VoiceConfigSnapshot {
    bool enabled = true;
    double idleCooldownSeconds = 120.0;
    std::vector<VoiceCatalogEntry> catalog;
    std::array<VoiceTriggerConfig, 7> triggers;
    std::filesystem::path libraryDir;
    std::filesystem::path userVoicesDir;
    bool usingDefaults = true;
};

class VoiceReactions {
public:
    VoiceReactions(ProfilePaths profile, std::filesystem::path library);
    ~VoiceReactions();
    bool react(VoiceTrigger trigger, double seconds);
    void observeIdle(std::size_t slot, double seconds);
    void outfitChanged();
    SpeechFrame update(double seconds);
    void playDialogue(std::span<const std::uint8_t> wav);
    bool dialoguePlaying() const;
    void stopDialogue();
    void setRecording(bool recording);

    VoiceConfigSnapshot inspectConfig() const;
    void saveConfig(const VoiceConfigSnapshot& config);
    VoiceConfigSnapshot resetToDefaults();
    bool previewVoice(const std::string& id, const std::string& fileHint = {});
    void stopPreview();
    VoiceCatalogEntry importCustomWav(const std::filesystem::path& sourceWav, const std::string& displayText);

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
