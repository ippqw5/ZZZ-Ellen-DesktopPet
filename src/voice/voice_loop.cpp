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
    shutdownWorkers();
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
    stopPlayback();
    voiceNote_.clear();
}

void VoiceLoop::shutdownWorkers()
{
    pauseCapture();
    transcription_.stop();
    sttBusy_ = false;
    sttInfo_ = SttRuntimeInfo{};
    stopPlayback();
    synthesis_.stop();
    ttsInFlight_ = false;
    ttsInfo_ = TtsRuntimeInfo{};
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

void VoiceLoop::warmupTranscription()
{
    if (sttInfo_.state == SttRuntimeInfo::State::loading) return;
    if (transcription_.exists() && sttInfo_.state == SttRuntimeInfo::State::ready) return;
    try {
        transcription_.stop();
        sttInfo_ = SttRuntimeInfo{};
        sttInfo_.state = SttRuntimeInfo::State::loading;
        sttInfo_.statusText = "正在加载/下载语音模型…";
        transcription_.startAgentWorker(profile_, L"recognize");
        transcription_.write({
            {"op", "warmup"},
            {"persistent", true},
            {"id", ++sttRequestId_},
            {"assets", utf8(fs::absolute(assets_).native())},
        });
    } catch (const std::exception& e) {
        transcription_.stop();
        sttInfo_ = SttRuntimeInfo{};
        sttInfo_.state = SttRuntimeInfo::State::error;
        sttInfo_.statusText = e.what();
    }
}

void VoiceLoop::restartTranscription()
{
    transcription_.stop();
    sttBusy_ = false;
    sttInfo_ = SttRuntimeInfo{};
    clearTempRecording();
    if (voiceNote_ == "正在转写" || voiceNote_.starts_with("正在加载")) {
        voiceNote_ = micMuted_ ? "麦克风已暂停" : "";
    }
}

void VoiceLoop::warmupSynthesis()
{
    if (ttsInfo_.state == TtsRuntimeInfo::State::loading) return;
    if (synthesis_.exists() && ttsInfo_.state == TtsRuntimeInfo::State::ready) return;
    try {
        ensureSynthesisWorker();
    } catch (const std::exception& e) {
        synthesis_.stop();
        ttsInFlight_ = false;
        ttsInfo_ = TtsRuntimeInfo{};
        ttsInfo_.state = TtsRuntimeInfo::State::error;
        ttsInfo_.statusText = e.what();
    }
}

void VoiceLoop::unloadSynthesis()
{
    stopPlayback();
    synthesis_.stop();
    ttsInFlight_ = false;
    ttsInfo_ = TtsRuntimeInfo{};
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
        sttInfo_ = SttRuntimeInfo{};
        sttInfo_.state = SttRuntimeInfo::State::loading;
        sttInfo_.statusText = "正在加载/下载语音模型…";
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
    ttsInfo_ = TtsRuntimeInfo{};
    ttsInfo_.state = TtsRuntimeInfo::State::loading;
    ttsInfo_.statusText = "正在加载 GPT-SoVITS 模型…";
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
        ttsStartedAt_ = std::chrono::steady_clock::now();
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
                if (kind == "ttsStatus") {
                    ttsInfo_.state = TtsRuntimeInfo::State::loading;
                    ttsInfo_.statusText = event.value("text", "正在加载 GPT-SoVITS 模型…");
                } else if (kind == "ttsReady") {
                    ttsInfo_.state = TtsRuntimeInfo::State::ready;
                    ttsInfo_.backend = event.value("backend", "gpt_sovits");
                    ttsInfo_.device = event.value("device", "cuda");
                    ttsInfo_.vramMb = event.value("vramMb", 0.0);
                    ttsInfo_.ramMb = event.value("ramMb", 0.0);
                    ttsInfo_.loadSeconds = event.value("loadSeconds", 0.0);
                    ttsInfo_.statusText.clear();
                } else if (kind == "ttsError") {
                    ttsInfo_.state = TtsRuntimeInfo::State::error;
                    ttsInfo_.statusText = event.value("text", "TTS 预热失败。");
                } else if (kind == "audio") {
                    ttsInFlight_ = false;
                    const double reportedSec = event.value("seconds", 0.0);
                    if (reportedSec > 0.0) {
                        lastTtsSeconds_ = reportedSec;
                    } else if (ttsStartedAt_ != std::chrono::steady_clock::time_point{}) {
                        lastTtsSeconds_ = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - ttsStartedAt_).count();
                    }
                    ttsInfo_.lastSynthesizeSeconds = lastTtsSeconds_;
                    if (const double v = event.value("vramMb", 0.0); v > 0.0) ttsInfo_.vramMb = v;
                    if (const double r = event.value("ramMb", 0.0); r > 0.0) ttsInfo_.ramMb = r;
                    if (ttsInfo_.state != TtsRuntimeInfo::State::ready) {
                        ttsInfo_.state = TtsRuntimeInfo::State::ready;
                        if (ttsInfo_.backend.empty()) ttsInfo_.backend = "gpt_sovits";
                        if (ttsInfo_.device.empty()) ttsInfo_.device = ttsInfo_.vramMb > 0.0 ? "cuda" : "cpu";
                    }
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
                    ttsInfo_ = TtsRuntimeInfo{};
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
            ttsInfo_ = TtsRuntimeInfo{};
            ttsInfo_.state = TtsRuntimeInfo::State::error;
            ttsInfo_.statusText = e.what();
            pendingSynthesis_.clear();
            result.error = e.what();
        }
    } else if (ttsInfo_.state == TtsRuntimeInfo::State::loading || ttsInfo_.state == TtsRuntimeInfo::State::ready) {
        ttsInfo_ = TtsRuntimeInfo{};
    }
    pumpSynthesis();
    pumpPlayback();

    // 2. Always drain any in-flight STT worker events (even while Settings is open)
    if (transcription_.exists()) {
        try {
            for (const auto& event : transcription_.drain()) {
                const auto kind = event.value("kind", "");
                if (kind == "sttStatus") {
                    const auto txt = event.value("text", "正在转写");
                    if (voiceActive_) voiceNote_ = txt;
                    if (txt.starts_with("正在加载")) {
                        sttInfo_.state = SttRuntimeInfo::State::loading;
                        sttInfo_.statusText = txt;
                    }
                } else if (kind == "sttReady") {
                    sttInfo_.state = SttRuntimeInfo::State::ready;
                    sttInfo_.model = event.value("model", "");
                    sttInfo_.device = event.value("device", "");
                    sttInfo_.computeType = event.value("computeType", "");
                    sttInfo_.beamSize = event.value("beamSize", 0);
                    sttInfo_.vramMb = event.value("vramMb", 0.0);
                    sttInfo_.ramMb = event.value("ramMb", 0.0);
                    sttInfo_.loadSeconds = event.value("loadSeconds", 0.0);
                    sttInfo_.statusText.clear();
                } else if (kind == "transcript") {
                    sttBusy_ = false;
                    clearTempRecording();
                    const double sec = event.value("seconds", 0.0);
                    if (sec > 0.0) sttInfo_.lastTranscribeSeconds = sec;
                    const double ram = event.value("ramMb", 0.0);
                    if (ram > 0.0) sttInfo_.ramMb = ram;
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
                    const auto errTxt = event.value("text", "语音识别失败。");
                    voiceNote_ = errTxt;
                    if (sttInfo_.state != SttRuntimeInfo::State::ready) {
                        sttInfo_.state = SttRuntimeInfo::State::error;
                        sttInfo_.statusText = errTxt;
                    }
                    break;
                } else if (kind == "finished" || kind == "closed") {
                    sttBusy_ = false;
                    clearTempRecording();
                    transcription_.stop();
                    const auto msg = event.value("text", event.value("message", "转写服务已退出。"));
                    voiceNote_ = msg;
                    sttInfo_ = SttRuntimeInfo{};
                    break;
                }
            }
        } catch (const std::exception& e) {
            transcription_.stop();
            sttBusy_ = false;
            clearTempRecording();
            voiceNote_ = e.what();
            sttInfo_ = SttRuntimeInfo{};
            sttInfo_.state = SttRuntimeInfo::State::error;
            sttInfo_.statusText = e.what();
        }
    } else if (sttBusy_) {
        sttBusy_ = false;
        clearTempRecording();
        if (voiceNote_ == "正在转写" || voiceNote_.starts_with("正在加载")) {
            voiceNote_ = micMuted_ ? "麦克风已暂停" : "";
        }
    } else if (sttInfo_.state == SttRuntimeInfo::State::loading || sttInfo_.state == SttRuntimeInfo::State::ready) {
        sttInfo_ = SttRuntimeInfo{};
    }

    // 3. Capture + Adaptive VAD (only in voice mode when controls are active)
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
