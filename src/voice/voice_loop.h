#pragma once

#include "agent/chat_process.h"
#include "microphone.h"
#include "desktop/profile.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zzz {

class VoiceReactions;

struct ReplyBubbleState {
    std::wstring text;
    std::uint64_t revision = 0;
    float alpha = 1.f;
};

struct PetAction {
    std::string type;
    std::string value;
};

struct VoiceTickResult {
    std::string transcript;
    std::optional<PetAction> fastAction;
    std::string error;
};

struct SttRuntimeInfo {
    enum class State { unloaded, loading, ready, error };
    State state = State::unloaded;
    std::string model;
    std::string device;
    std::string computeType;
    int beamSize = 0;
    double vramMb = 0.0;
    double ramMb = 0.0;
    double loadSeconds = 0.0;
    double lastTranscribeSeconds = 0.0;
    std::string statusText;
};

struct TtsRuntimeInfo {
    enum class State { unloaded, loading, ready, error };
    State state = State::unloaded;
    std::string backend;
    std::string device;
    double vramMb = 0.0;
    double ramMb = 0.0;
    double loadSeconds = 0.0;
    double lastSynthesizeSeconds = 0.0;
    std::string statusText;
};

class VoiceLoop {
public:
    VoiceLoop(const ProfilePaths& profile, const std::filesystem::path& assets);
    ~VoiceLoop();

    void setSpeech(VoiceReactions* speech) { speech_ = speech; }
    void setFastCommandsEnabled(bool enabled) { fastCommandsEnabled_ = enabled; }
    bool fastCommandsEnabled() const { return fastCommandsEnabled_; }

    void enterVoiceMode(bool startMuted = false);
    void exitVoiceMode();
    void shutdownWorkers();
    void toggleMicMute();
    void toggleSpeakerMute();
    void pauseCapture();
    void stopPlayback();
    void warmupTranscription();
    void restartTranscription();
    void warmupSynthesis();
    void unloadSynthesis();
    const SttRuntimeInfo& sttInfo() const { return sttInfo_; }
    const TtsRuntimeInfo& ttsInfo() const { return ttsInfo_; }
    bool ttsRunning() const { return synthesis_.exists(); }
    bool ttsBusy() const { return ttsInFlight_; }
    double lastTtsSeconds() const { return lastTtsSeconds_; }
    HANDLE sttJobHandle() const { return transcription_.jobHandle(); }
    HANDLE ttsJobHandle() const { return synthesis_.jobHandle(); }

    void enqueueSpeech(const std::string& text, const std::string& emotion = "calm", bool forceOutsideVoice = false);
    VoiceTickResult tick(bool controlsEnabled);

    bool active() const { return voiceActive_; }
    bool micMuted() const { return micMuted_; }
    bool speakerMuted() const { return speakerMuted_; }
    bool recording() const { return microphone_.recording(); }
    const std::string& note() const { return voiceNote_; }
    void clearNote() { voiceNote_.clear(); }

    static std::optional<PetAction> matchFastVoiceCommand(std::string_view text);

private:
    struct PendingSynthesis {
        std::uint64_t requestId = 0;
        std::uint64_t seq = 0;
        std::string text;
        std::string emotion;
    };

    void startCapture();
    void sendRecording();
    void clearTempRecording();
    void ensureSynthesisWorker();
    void pumpSynthesis();
    void pumpPlayback();

    const ProfilePaths& profile_;
    const std::filesystem::path& assets_;
    VoiceReactions* speech_ = nullptr;
    Microphone microphone_;
    ChatProcess transcription_;
    ChatProcess synthesis_;

    std::filesystem::path recording_;
    std::string voiceNote_;
    std::uint64_t sttRequestId_ = 0;
    std::uint64_t speechRequest_ = 0;
    std::uint64_t speechSeq_ = 0;
    bool sttBusy_ = false;
    bool ttsInFlight_ = false;

    std::deque<PendingSynthesis> pendingSynthesis_;
    std::deque<std::vector<std::uint8_t>> audioQueue_;

    // Adaptive noise-floor VAD state
    std::size_t scannedSamples_ = 0;
    std::size_t lastSpeechSample_ = 0;
    std::size_t speechStart_ = 0;
    int voicedFrames_ = 0;
    double noiseFloorRms_ = 120.0;
    bool speechDetected_ = false;

    bool voiceActive_ = false;
    bool micMuted_ = false;
    bool speakerMuted_ = false;
    bool fastCommandsEnabled_ = true;
    SttRuntimeInfo sttInfo_;
    TtsRuntimeInfo ttsInfo_;
    std::chrono::steady_clock::time_point ttsStartedAt_{};
    double lastTtsSeconds_ = 0.0;
};

} // namespace zzz
