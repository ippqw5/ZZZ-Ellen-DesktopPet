#include "voice_loop.h"
#include "voice.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <stdexcept>
#include <utility>

namespace zzz {
namespace {
namespace fs = std::filesystem;

constexpr std::size_t voiceFrame = Microphone::sampleRate / 50;      // 20 ms
constexpr std::size_t voiceLeadIn = Microphone::sampleRate / 5;      // 200 ms
constexpr std::size_t voicePause = Microphone::sampleRate * 3 / 4;   // 750 ms

std::string normalizeCommandText(std::string_view raw)
{
    std::string s(raw);
    auto stripLeading = [&](std::string_view tok) -> bool {
        if (s.size() >= tok.size() && std::string_view(s).substr(0, tok.size()) == tok) {
            s.erase(0, tok.size());
            return true;
        }
        return false;
    };
    auto stripTrailing = [&](std::string_view tok) -> bool {
        if (s.size() >= tok.size() && std::string_view(s).substr(s.size() - tok.size()) == tok) {
            s.resize(s.size() - tok.size());
            return true;
        }
        return false;
    };

    static constexpr std::string_view tokens[] = {
        " ", "\t", "\r", "\n", ".", ",", "!", "?", "~",
        "。", "，", "！", "？", "、", "～", "…",
    };

    bool changed = true;
    while (changed && !s.empty()) {
        changed = false;
        for (const auto tok : tokens) {
            if (stripLeading(tok)) changed = true;
            if (stripTrailing(tok)) changed = true;
        }
    }
    return s;
}
} // namespace

VoiceLoop::VoiceLoop(const ProfilePaths& profile, const fs::path& assets)
    : profile_(profile), assets_(assets) {}

VoiceLoop::~VoiceLoop()
{
    exitVoiceMode();
}

std::optional<PetAction> VoiceLoop::matchFastVoiceCommand(std::string_view text)
{
    const auto norm = normalizeCommandText(text);
    if (norm.empty()) return std::nullopt;

    if (norm == "坐下" || norm == "坐下休息" || norm == "坐下来" || norm == "坐着" ||
        norm == "歇会儿" || norm == "休息一下") {
        return PetAction{"motion", "seated"};
    }
    if (norm == "站起来" || norm == "站好" || norm == "起身" || norm == "站着") {
        return PetAction{"motion", "stand"};
    }
    if (norm == "换校服" || norm == "穿校服" || norm == "切换校服") {
        return PetAction{"outfit", "school"};
    }
    if (norm == "换女仆装" || norm == "穿女仆装" || norm == "切换女仆装") {
        return PetAction{"outfit", "maid"};
    }
    if (norm == "恢复自动" || norm == "自动轮播") {
        return PetAction{"motion", "auto"};
    }
    return std::nullopt;
}

void VoiceLoop::enterVoiceMode(bool startMuted)
{
    voiceActive_ = true;
    micMuted_ = startMuted;
    if (startMuted) pauseCapture();
    voiceNote_.clear();
    if (!speakerMuted_) {
        try {
            ensureSynthesisWorker();
        } catch (const std::exception& e) {
            synthesis_.stop();
            voiceNote_ = e.what();
        }
    }
}

void VoiceLoop::exitVoiceMode()
{
    voiceActive_ = false;
    pauseCapture();
    transcription_.stop();
    sttBusy_ = false;
    stopPlayback();
    synthesis_.stop();
    ttsInFlight_ = false;
    voiceNote_.clear();
}

void VoiceLoop::toggleMicMute()
{
    if (!voiceActive_) {
        enterVoiceMode(false);
        return;
    }
    micMuted_ = !micMuted_;
    if (micMuted_) {
        pauseCapture();
        voiceNote_ = "麦克风已暂停";
    } else {
        voiceNote_.clear();
    }
}

void VoiceLoop::toggleSpeakerMute()
{
    speakerMuted_ = !speakerMuted_;
    if (speakerMuted_) stopPlayback();
}

void VoiceLoop::pauseCapture()
{
    microphone_.cancel();
    speechDetected_ = false;
    if (speech_) speech_->setRecording(false);
    clearTempRecording();
}

void VoiceLoop::stopPlayback()
{
    ++speechRequest_;
    pendingSynthesis_.clear();
    audioQueue_.clear();
    if (speech_) speech_->stopDialogue();
}

void VoiceLoop::clearTempRecording()
{
    if (!recording_.empty()) {
        std::error_code ec;
        fs::remove(recording_, ec);
        recording_.clear();
    }
}

void VoiceLoop::startCapture()
{
    const auto settings = readVoiceSettings(profile_);
    microphone_.start(wide(settings.value("microphone", "")));
    if (speech_) speech_->setRecording(true);
    scannedSamples_ = lastSpeechSample_ = speechStart_ = 0;
    voicedFrames_ = 0;
    noiseFloorRms_ = 120.0;
    speechDetected_ = false;
    voiceNote_ = "正在听";
}

void VoiceLoop::sendRecording()
{
    const auto samples = microphone_.finish();
    if (speech_) speech_->setRecording(false);
    if (!speechDetected_ || samples.size() <= speechStart_) return;

    clearTempRecording();
    recording_ = temporaryRecording();
    writeRecording(recording_, std::span(samples).subspan(speechStart_));

    if (!transcription_.exists()) {
        transcription_.startAgentWorker(profile_, L"recognize");
        transcription_.write({
            {"op", "recognize"},
            {"persistent", true},
            {"id", ++sttRequestId_},
            {"wav", utf8(recording_.native())},
            {"assets", utf8(fs::absolute(assets_).native())},
        });
    } else {
        transcription_.write({
            {"op", "recognize"},
            {"id", ++sttRequestId_},
            {"wav", utf8(recording_.native())},
        });
    }
    sttBusy_ = true;
    voiceNote_ = "正在转写";
}

void VoiceLoop::ensureSynthesisWorker()
{
    if (synthesis_.exists()) return;
    synthesis_.startAgentWorker(profile_, L"speak");
    synthesis_.write({
        {"op", "speak"},
        {"assets", utf8(fs::absolute(assets_).native())},
    });
    ttsInFlight_ = false;
}

void VoiceLoop::enqueueSpeech(const std::string& text, const std::string& emotion, bool forceOutsideVoice)
{
    if (!speech_ || speakerMuted_ || text.empty()) return;
    if (!forceOutsideVoice && !voiceActive_) return;
    if (speechDetected_) return;

    pendingSynthesis_.push_back(PendingSynthesis{
        speechRequest_,
        ++speechSeq_,
        text,
        emotion.empty() ? std::string("calm") : emotion,
    });
    pumpSynthesis();
}

void VoiceLoop::pumpSynthesis()
{
    if (ttsInFlight_ || pendingSynthesis_.empty() || speakerMuted_ || !speech_) return;
    try {
        ensureSynthesisWorker();
        while (!pendingSynthesis_.empty() && pendingSynthesis_.front().requestId != speechRequest_)
            pendingSynthesis_.pop_front();
        if (pendingSynthesis_.empty()) return;
        const auto next = std::move(pendingSynthesis_.front());
        pendingSynthesis_.pop_front();
        synthesis_.write({
            {"id", next.requestId},
            {"seq", next.seq},
            {"text", next.text},
            {"emotion", next.emotion},
        });
        ttsInFlight_ = true;
    } catch (const std::exception& e) {
        synthesis_.stop();
        ttsInFlight_ = false;
        pendingSynthesis_.clear();
        voiceNote_ = std::string("语音合成异常 · ") + e.what();
    }
}

void VoiceLoop::pumpPlayback()
{
    if (!speech_ || speakerMuted_ || audioQueue_.empty()) return;
    if (speech_->dialoguePlaying()) return;
    if (speechDetected_) {
        audioQueue_.clear();
        return;
    }
    auto wav = std::move(audioQueue_.front());
    audioQueue_.pop_front();
    if (microphone_.recording()) {
        microphone_.cancel();
        speech_->setRecording(false);
    }
    speech_->playDialogue(wav);
    if (voiceActive_) voiceNote_ = "Ellen 正在说话";
}

VoiceTickResult VoiceLoop::tick(bool controlsEnabled)
{
    VoiceTickResult result;

    // 1. Drain TTS synthesis worker events (also works for /v1/control speak outside voice mode)
    if (synthesis_.exists()) {
        try {
            for (const auto& event : synthesis_.drain()) {
                const auto kind = event.value("kind", "");
                if (kind == "audio") {
                    ttsInFlight_ = false;
                    if (event.value("id", std::uint64_t{}) == speechRequest_ && speech_ && !speakerMuted_) {
                        audioQueue_.push_back(audioBytes(event.at("wav").get<std::string>()));
                    }
                } else if (kind == "speechError") {
                    ttsInFlight_ = false;
                    if (event.value("id", std::uint64_t{}) == speechRequest_) {
                        result.error = "Ellen 语音合成失败 · " + event.value("text", "请检查 GPT-SoVITS 设置。");
                    }
                } else if (kind == "finished" || kind == "closed") {
                    ttsInFlight_ = false;
                    synthesis_.stop();
                    if (!pendingSynthesis_.empty()) {
                        result.error = event.value("text", event.value("message", "朗读服务已退出。"));
                        pendingSynthesis_.clear();
                    }
                    break;
                }
            }
        } catch (const std::exception& e) {
            synthesis_.stop();
            ttsInFlight_ = false;
            pendingSynthesis_.clear();
            result.error = e.what();
        }
    }
    pumpSynthesis();
    pumpPlayback();

    // 2. Capture + Adaptive VAD + STT (only in voice mode)
    if (!voiceActive_ || !controlsEnabled) {
        if (microphone_.recording()) pauseCapture();
        return result;
    }

    try {
        const bool speakingNow = (speech_ && speech_->dialoguePlaying()) || !audioQueue_.empty();
        if (!micMuted_ && !sttBusy_ && !microphone_.recording() && !speakingNow) {
            startCapture();
        }
        if (microphone_.recording()) {
            microphone_.read();
            const auto samples = microphone_.samples();
            while (scannedSamples_ + voiceFrame <= samples.size()) {
                double sumSq = 0.0;
                for (const auto sample : samples.subspan(scannedSamples_, voiceFrame)) {
                    const double v = double(sample);
                    sumSq += v * v;
                }
                const double rms = std::sqrt(sumSq / double(voiceFrame));
                const double threshold = std::max(noiseFloorRms_ * 2.8, 320.0);
                scannedSamples_ += voiceFrame;
                if (rms >= threshold) {
                    lastSpeechSample_ = scannedSamples_;
                    if (++voicedFrames_ == 4 && !speechDetected_) {
                        speechDetected_ = true;
                        speechStart_ = scannedSamples_ > voiceLeadIn ? scannedSamples_ - voiceLeadIn : 0;
                        stopPlayback(); // barge-in cancels previous reply playback
                    }
                } else {
                    voicedFrames_ = 0;
                    if (!speechDetected_) {
                        noiseFloorRms_ = std::clamp(noiseFloorRms_ * 0.94 + rms * 0.06, 40.0, 900.0);
                    }
                }
            }
            const bool silence = speechDetected_ && (scannedSamples_ - lastSpeechSample_ >= voicePause);
            const bool full = samples.size() >= std::size_t(Microphone::sampleRate) * Microphone::limitSeconds;
            if (silence || full) sendRecording();
        }

        if (transcription_.exists()) {
            for (const auto& event : transcription_.drain()) {
                const auto kind = event.value("kind", "");
                if (kind == "transcript") {
                    sttBusy_ = false;
                    clearTempRecording();
                    const auto text = event.value("text", "");
                    if (text.empty()) {
                        voiceNote_ = "未识别到语音。";
                    } else if (fastCommandsEnabled_) {
                        if (auto fast = matchFastVoiceCommand(text)) {
                            result.fastAction = std::move(fast);
                            voiceNote_ = "已执行：" + text;
                        } else {
                            result.transcript = text;
                            voiceNote_ = "正在思考";
                        }
                    } else {
                        result.transcript = text;
                        voiceNote_ = "正在思考";
                    }
                    break;
                } else if (kind == "transcriptError") {
                    sttBusy_ = false;
                    clearTempRecording();
                    voiceNote_ = event.value("text", "语音识别失败。");
                    break;
                } else if (kind == "finished" || kind == "closed") {
                    sttBusy_ = false;
                    clearTempRecording();
                    transcription_.stop();
                    throw std::runtime_error(event.value("text", event.value("message", "转写服务已退出。")));
                }
            }
        }
    } catch (const std::exception& e) {
        pauseCapture();
        transcription_.stop();
        sttBusy_ = false;
        micMuted_ = true;
        voiceNote_ = e.what();
    }

    return result;
}

} // namespace zzz
