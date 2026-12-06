#include "voice.h"

#include <windows.h>
#include <mmreg.h>
#include <xaudio2.h>
#include <wrl/client.h>
#include <json.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace zzz {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Bytes = std::span<const std::uint8_t>;
constexpr std::array<std::string_view, 7> triggerNames{"head", "drag", "place",
    "idle.campus", "idle.relaxed", "idle.thinking", "idle.curious"};
constexpr auto firstIdle = std::size_t(VoiceTrigger::campus);

struct WaveClip {
    unsigned rate, channels;
    std::vector<float> samples;
};

std::uint32_t unsignedLittleEndian(Bytes bytes)
{
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) value |= std::uint32_t(bytes[i]) << (i * 8);
    return value;
}

bool fourcc(Bytes bytes, const char* name)
{
    return std::memcmp(bytes.data(), name, 4) == 0;
}

WaveClip decodeWave(Bytes fileBytes)
{
    if (fileBytes.size() < 12 || !fourcc(fileBytes, "RIFF") || !fourcc(fileBytes.subspan(8), "WAVE"))
        throw std::runtime_error("Expected a RIFF/WAVE file");
    const auto riffSize = unsignedLittleEndian(fileBytes.subspan(4, 4));
    if (riffSize < 4 || std::uint64_t(riffSize) + 8 > fileBytes.size())
        throw std::runtime_error("Truncated WAV container");
    const auto bytes = fileBytes.first(std::size_t(riffSize) + 8);

    Bytes format, samples;
    for (std::size_t offset = 12; offset + 8 <= bytes.size();) {
        const auto chunk = bytes.subspan(offset);
        const auto size = unsignedLittleEndian(chunk.subspan(4, 4));
        if (size > chunk.size() - 8) throw std::runtime_error("Truncated WAV chunk");
        if (fourcc(chunk, "fmt ")) format = chunk.subspan(8, size);
        if (fourcc(chunk, "data")) samples = chunk.subspan(8, size);
        offset += 8 + std::size_t(size) + (size & 1);
    }
    if (format.size() < 16 || samples.empty()) throw std::runtime_error("Missing WAV format or samples");
    auto kind = unsignedLittleEndian(format.first(2));
    const auto channels = unsignedLittleEndian(format.subspan(2, 2));
    const auto rate = unsignedLittleEndian(format.subspan(4, 4));
    const auto align = unsignedLittleEndian(format.subspan(12, 2));
    const auto bits = unsignedLittleEndian(format.subspan(14, 2));
    if (kind == WAVE_FORMAT_EXTENSIBLE && format.size() >= 40) {
        constexpr std::array<std::uint8_t, 12> waveGuidTail{0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
        if (std::equal(waveGuidTail.begin(), waveGuidTail.end(), format.begin() + 28))
            kind = unsignedLittleEndian(format.subspan(24, 4));
    }
    const auto sampleBytes = bits / 8;
    const bool pcm = kind == WAVE_FORMAT_PCM && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    const bool floats = kind == WAVE_FORMAT_IEEE_FLOAT && bits == 32;
    if ((!pcm && !floats) || channels == 0 || channels > 2 || rate < XAUDIO2_MIN_SAMPLE_RATE ||
        rate > XAUDIO2_MAX_SAMPLE_RATE || align != channels * sampleBytes ||
        samples.size() % align != 0 || samples.size() / sampleBytes > XAUDIO2_MAX_BUFFER_BYTES / sizeof(float))
        throw std::runtime_error("Unsupported WAV format (requires mono or stereo PCM or 32-bit float)");

    WaveClip clip{rate, channels};
    clip.samples.reserve(samples.size() / sampleBytes);
    for (std::size_t i = 0; i < samples.size(); i += sampleBytes) {
        const auto raw = unsignedLittleEndian(samples.subspan(i, sampleBytes));
        float value;
        if (floats) value = std::bit_cast<float>(raw);
        else if (bits == 8) value = (float(raw) - 128.f) / 128.f;
        else {
            const auto expanded = std::bit_cast<std::int32_t>(raw << (32 - bits));
            value = float(double(expanded) / 2147483648.0);
        }
        clip.samples.push_back(std::isfinite(value) ? std::clamp(value, -1.f, 1.f) : 0.f);
    }
    return clip;
}

WaveClip loadWave(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Cannot open a voice WAV: " + path.string());
    const std::streamoff length = file.tellg();
    if (length < 12 || length > XAUDIO2_MAX_BUFFER_BYTES)
        throw std::runtime_error("Invalid voice WAV size");
    std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(data.data()), length))
        throw std::runtime_error("Could not read a voice WAV: " + path.string());
    return decodeWave(data);
}

MouthPose mouthAt(const WaveClip& clip, std::uint64_t cursor)
{
    // Windowed energy controls the opening. Broad frequency bands blend the
    // open, spread and rounded shapes without a transcript.
    const auto frames = clip.samples.size() / clip.channels;
    const auto radius = clip.rate / 65;
    const auto begin = std::size_t(cursor > radius ? cursor - radius : 0);
    const auto end = std::size_t(std::min<std::uint64_t>(cursor + radius, frames));
    if (begin >= end) return {};
    const float a = 1.f - std::exp(-2.f * std::numbers::pi_v<float> * 590.f / clip.rate);
    const float b = 1.f - std::exp(-2.f * std::numbers::pi_v<float> * 1700.f / clip.rate);
    float low = 0, mid = 0, energy = 0, lowPower = 0, middlePower = 0, highPower = 0;
    for (auto i = begin; i < end; ++i) {
        const auto* sample = &clip.samples[i * clip.channels];
        const auto signal = clip.channels == 2 ? (sample[0] + sample[1]) * .5f : sample[0];
        low += a * (signal - low);
        mid += b * (signal - mid);
        energy += signal * signal;
        lowPower += low * low;
        middlePower += (mid - low) * (mid - low);
        highPower += (signal - mid) * (signal - mid);
    }
    const float rms = std::sqrt(energy / float(end - begin));
    const float strength = std::clamp((rms - .009f) * 6.f, 0.f, 1.f);
    if (strength == 0) return {};
    const float body = std::sqrt(lowPower), center = std::sqrt(middlePower), bright = std::sqrt(highPower);
    const float total = body + center + bright;
    const float opened = std::clamp(center * 2.2f / total + strength * .38f, 0.f, 1.f);
    const float spread = std::clamp((bright + center * .6f) * 1.8f / total, 0.f, 1.f);
    return {strength * opened * .82f, strength * (1.f - opened) * spread,
        strength * (1.f - opened) * (1.f - spread), strength * opened * spread * .18f,
        strength * opened * (1.f - spread) * .18f};
}

void checkAudio(HRESULT result, const char* message)
{
    if (FAILED(result)) throw std::runtime_error(std::string(message) + " (" + std::to_string(result) + ")");
}

class Speaker {
public:
    ~Speaker()
    {
        stop();
        if (master_) master_->DestroyVoice();
        engine_.Reset();
        if (comInitialized_) CoUninitialize();
    }

    void play(const WaveClip& clip)
    {
        stop();
        if (!comInitialized_) {
            const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (result != RPC_E_CHANGED_MODE) checkAudio(result, "Initialize audio COM");
            comInitialized_ = SUCCEEDED(result);
        }
        if (!engine_) checkAudio(XAudio2Create(engine_.ReleaseAndGetAddressOf()), "Create XAudio2");
        if (!master_) checkAudio(engine_->CreateMasteringVoice(&master_), "Open the default audio output");
        const auto align = WORD(clip.channels * sizeof(float));
        const WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, WORD(clip.channels), clip.rate,
            clip.rate * align, align, 32, 0};
        checkAudio(engine_->CreateSourceVoice(&voice_, &format), "Create the Ellen speech channel");
        XAUDIO2_BUFFER buffer{};
        buffer.Flags = XAUDIO2_END_OF_STREAM;
        buffer.AudioBytes = UINT32(clip.samples.size() * sizeof(float));
        buffer.pAudioData = reinterpret_cast<const BYTE*>(clip.samples.data());
        try {
            checkAudio(voice_->SubmitSourceBuffer(&buffer), "Queue the voice WAV");
            checkAudio(voice_->Start(), "Start Ellen speech");
        } catch (...) {
            stop();
            throw;
        }
        clip_ = &clip;
    }

    void stop()
    {
        if (voice_) voice_->DestroyVoice();
        voice_ = nullptr;
        clip_ = nullptr;
    }

    SpeechFrame update()
    {
        if (!voice_) return {};
        XAUDIO2_VOICE_STATE state{};
        voice_->GetState(&state);
        if (state.BuffersQueued == 0) {
            stop();
            return {};
        }
        return {true, mouthAt(*clip_, state.SamplesPlayed)};
    }

    bool playing() const
    {
        if (!voice_) return false;
        XAUDIO2_VOICE_STATE state{};
        voice_->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        return state.BuffersQueued != 0;
    }

private:
    Microsoft::WRL::ComPtr<IXAudio2> engine_;
    IXAudio2MasteringVoice* master_ = nullptr;
    IXAudio2SourceVoice* voice_ = nullptr;
    const WaveClip* clip_ = nullptr;
    bool comInitialized_ = false;
};

struct Trigger {
    bool enabled;
    double cooldown, chance;
    std::vector<std::string> voices;
};

struct Bindings {
    std::unordered_map<std::string, fs::path> files;
    std::array<std::optional<Trigger>, triggerNames.size()> triggers;
    bool enabled = false;
    double idleCooldown = 120;
};

Json readJson(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Could not load " + path.string());
    return Json::parse(stream);
}

void writeJsonAtomic(const fs::path& path, const Json& value)
{
    fs::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << value.dump(2) << '\n';
        out.close();
        if (!out) throw std::runtime_error("Could not write " + path.string());
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::error_code ec;
        fs::remove(temporary, ec);
        throw std::runtime_error("Could not replace " + path.string());
    }
}

std::string pathToUtf8(const fs::path& p)
{
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path utf8ToPath(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string sanitizeVoiceId(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') out.push_back(char(ch));
        else if (ch >= 'A' && ch <= 'Z') out.push_back(char(ch - 'A' + 'a'));
        else if (ch == ' ' || ch == '.') out.push_back('_');
    }
    while (!out.empty() && out.front() == '_') out.erase(out.begin());
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.empty()) out = "custom_voice";
    return out;
}

VoiceConfigSnapshot loadSnapshotFromFiles(const fs::path& catalogPath, const fs::path& mappingPath,
    const fs::path& libraryDir, const fs::path& userVoicesDir, bool usingDefaults)
{
    VoiceConfigSnapshot snap;
    snap.libraryDir = libraryDir;
    snap.userVoicesDir = userVoicesDir;
    snap.usingDefaults = usingDefaults;
    for (std::size_t i = 0; i < triggerNames.size(); ++i) {
        snap.triggers[i].trigger = std::string(triggerNames[i]);
        snap.triggers[i].enabled = false;
        snap.triggers[i].cooldownSeconds = i >= firstIdle ? 180.0 : 1.0;
        snap.triggers[i].chance = i >= firstIdle ? 0.5 : 1.0;
    }

    std::unordered_set<std::string> validIds;
    if (fs::is_regular_file(catalogPath)) {
        const auto voicesDoc = readJson(catalogPath);
        if (voicesDoc.contains("voices") && voicesDoc["voices"].is_array()) {
            for (const auto& entry : voicesDoc["voices"]) {
                VoiceCatalogEntry item;
                item.id = entry.value("id", std::string{});
                item.file = entry.value("file", std::string{});
                item.text = entry.value("text", std::string{});
                item.seconds = entry.value("seconds", 0.0);
                item.sourceName = entry.value("source_name", std::string{});
                item.wwiseId = entry.value("wwise_id", std::string{});
                item.sha256 = entry.value("sha256", std::string{});
                if (!item.id.empty() && !item.file.empty() && validIds.insert(item.id).second)
                    snap.catalog.push_back(std::move(item));
            }
        }
    }

    if (fs::is_regular_file(mappingPath)) {
        const auto mapDoc = readJson(mappingPath);
        snap.enabled = mapDoc.value("enabled", true);
        snap.idleCooldownSeconds = std::max(0.0, mapDoc.value("idleCooldownSeconds", 120.0));
        if (mapDoc.contains("triggers") && mapDoc["triggers"].is_array()) {
            for (const auto& entry : mapDoc["triggers"]) {
                const auto name = entry.value("trigger", std::string{});
                const auto found = std::find(triggerNames.begin(), triggerNames.end(), name);
                if (found == triggerNames.end()) continue;
                auto& dst = snap.triggers[found - triggerNames.begin()];
                dst.enabled = entry.value("enabled", true);
                dst.cooldownSeconds = std::max(0.0, entry.value("cooldownSeconds", 0.0));
                dst.chance = std::clamp(entry.value("chance", 1.0), 0.0, 1.0);
                dst.voices.clear();
                if (entry.contains("voices") && entry["voices"].is_array()) {
                    std::unordered_set<std::string> seen;
                    for (const auto& v : entry["voices"]) {
                        auto id = v.get<std::string>();
                        if (validIds.contains(id) && seen.insert(id).second) dst.voices.push_back(std::move(id));
                    }
                }
            }
        }
    }
    return snap;
}

Bindings loadBindings(const fs::path& catalog, const fs::path& mapping)
{
    Bindings result;
    const auto voices = readJson(catalog);
    for (const auto& entry : voices.at("voices").get_ref<const Json::array_t&>()) {
        auto id = entry.at("id").get<std::string>();
        const auto name = entry.at("file").get<std::string>();
        if (id.find_first_not_of(" \r\n\t") == id.npos || name.find_first_not_of(" \r\n\t") == name.npos ||
            !result.files.emplace(std::move(id), fs::path(std::u8string(name.begin(), name.end()))).second)
            throw std::runtime_error("Voice IDs must be unique and have a WAV file");
    }
    const auto config = readJson(mapping);
    result.enabled = config.value("enabled", true);
    result.idleCooldown = std::max(0., config.value("idleCooldownSeconds", 120.));
    for (const auto& entry : config.at("triggers").get_ref<const Json::array_t&>()) {
        const auto name = entry.at("trigger").get<std::string>();
        const auto found = std::find(triggerNames.begin(), triggerNames.end(), name);
        if (found == triggerNames.end() || result.triggers[found - triggerNames.begin()])
            throw std::runtime_error("Unknown or duplicate voice trigger: " + name);
        Trigger trigger{entry.value("enabled", true), std::max(0., entry.value("cooldownSeconds", 0.)),
            std::clamp(entry.value("chance", 1.), 0., 1.)};
        if (const auto pool = entry.find("voices"); pool != entry.end() && !pool->is_null()) {
            std::unordered_set<std::string> seen;
            for (const auto& value : pool->get_ref<const Json::array_t&>()) {
                auto id = value.get<std::string>();
                if (!result.files.contains(id)) throw std::runtime_error("Unknown voice ID " + id + " in " + name);
                if (seen.insert(id).second) trigger.voices.push_back(std::move(id));
            }
        }
        result.triggers[found - triggerNames.begin()] = std::move(trigger);
    }
    return result;
}

struct BindingFile {
    fs::path path;
    fs::file_time_type modified;
    std::uintmax_t size = 0;
    bool operator==(const BindingFile&) const = default;
};
}

struct VoiceReactions::State {
    ProfilePaths profile;
    fs::path library;
    Bindings bindings;
    std::array<BindingFile, 2> files{};
    double nextScan = 0;
    struct Playback {
        std::string id;
        double at = -std::numeric_limits<double>::infinity();
    };
    std::array<Playback, triggerNames.size()> previous{};
    double lastIdleAt = -std::numeric_limits<double>::infinity();
    std::optional<std::size_t> idleSlot;
    std::mt19937 random{std::random_device{}()};
    std::unordered_map<fs::path, WaveClip> clips;
    std::optional<WaveClip> dialogue;
    bool recording = false;
    Speaker speaker;

    State(ProfilePaths profile, fs::path library) : profile(std::move(profile)), library(std::move(library)) {}

    BindingFile findBinding(const char* name) const
    {
        auto file = profile.find(fs::path("Voices") / name);
        if (file.empty()) file = library / name;
        std::error_code error;
        const auto time = fs::last_write_time(file, error);
        error.clear();
        const auto size = fs::file_size(file, error);
        return {std::move(file), time, error ? 0 : size};
    }

    void refresh(double seconds, bool force = false)
    {
        if (!force && seconds < nextScan) return;
        nextScan = seconds + 1;
        try {
            std::array next{findBinding("catalog.json"), findBinding("mapping.json")};
            if (!force && next == files) return;
            files = std::move(next);
            try {
                bindings = loadBindings(files[0].path, files[1].path);
            } catch (...) {
                if (bindings.files.empty())
                    bindings = loadBindings(library / "catalog.json", library / "mapping.json");
                throw;
            }
            std::printf("Ellen voices: loaded %zu entries\n", bindings.files.size());
        } catch (const std::exception& error) {
            std::fprintf(stderr, "Ellen voices: retained bindings: %s\n", error.what());
        }
    }

    fs::path resolveAudioPath(const fs::path& file) const
    {
        if (file.is_absolute()) return file.lexically_normal();
        auto path = profile.find(fs::path("Voices") / file);
        if (path.empty()) path = library / file;
        return path.lexically_normal();
    }
};

VoiceReactions::VoiceReactions(ProfilePaths profile, fs::path library)
    : state_(std::make_unique<State>(std::move(profile), std::move(library))) {}

VoiceReactions::~VoiceReactions() = default;

bool VoiceReactions::react(VoiceTrigger trigger, double seconds)
{
    auto& state = *state_;
    state.refresh(seconds);
    const auto index = std::size_t(trigger);
    const auto& settings = state.bindings.triggers.at(index);
    if (state.recording || !state.bindings.enabled || !settings || !settings->enabled || settings->voices.empty() ||
        state.speaker.update().speaking) return false;
    auto& previous = state.previous[index];
    const bool idle = index >= firstIdle;
    if (seconds - previous.at < settings->cooldown || (idle && seconds - state.lastIdleAt < state.bindings.idleCooldown) ||
        std::uniform_real_distribution<double>(0, 1)(state.random) >= settings->chance) return false;
    const auto& pool = settings->voices;
    const auto same = std::find(pool.begin(), pool.end(), previous.id);
    const bool exclude = same != pool.end() && pool.size() > 1;
    auto choice = std::uniform_int_distribution<std::size_t>(0, pool.size() - 1 - exclude)(state.random);
    if (exclude && choice >= std::size_t(same - pool.begin())) ++choice;
    const auto& id = pool[choice];
    try {
        const auto& file = state.bindings.files.at(id);
        auto path = file.is_absolute() ? file : state.profile.find(fs::path("Voices") / file);
        if (path.empty()) path = state.library / file;
        path = path.lexically_normal();
        auto clip = state.clips.find(path);
        if (clip == state.clips.end()) clip = state.clips.emplace(path, loadWave(path)).first;
        state.dialogue.reset();
        state.speaker.play(clip->second);
        previous = {id, seconds};
        if (idle) state.lastIdleAt = seconds;
        std::printf("Ellen voices: %.*s -> %s\n", int(triggerNames[index].size()), triggerNames[index].data(), id.c_str());
        return true;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Ellen voice playback: %s\n", error.what());
        return false;
    }
}

void VoiceReactions::observeIdle(std::size_t slot, double seconds)
{
    const auto previous = std::exchange(state_->idleSlot, slot);
    if (previous && *previous != slot) react(VoiceTrigger(firstIdle + slot), seconds);
}

void VoiceReactions::outfitChanged()
{
    state_->speaker.stop();
    state_->dialogue.reset();
    state_->idleSlot.reset();
}

SpeechFrame VoiceReactions::update(double seconds)
{
    state_->refresh(seconds);
    const auto frame = state_->speaker.update();
    if (!frame.speaking) state_->dialogue.reset();
    return frame;
}

void VoiceReactions::playDialogue(std::span<const std::uint8_t> wav)
{
    auto clip = decodeWave(wav);
    state_->speaker.stop();
    state_->dialogue.emplace(std::move(clip));
    state_->speaker.play(*state_->dialogue);
}

bool VoiceReactions::dialoguePlaying() const
{
    return state_->dialogue.has_value() && state_->speaker.playing();
}

void VoiceReactions::stopDialogue()
{
    if (!state_->dialogue) return;
    state_->speaker.stop();
    state_->dialogue.reset();
}

void VoiceReactions::setRecording(bool recording)
{
    state_->recording = recording;
    if (recording) {
        state_->speaker.stop();
        state_->dialogue.reset();
    }
}

VoiceConfigSnapshot VoiceReactions::inspectConfig() const
{
    const auto& st = *state_;
    const auto userDir = st.profile.native.empty() ? fs::path{} : (st.profile.native / "Voices");
    const auto catFound = st.profile.find(fs::path("Voices") / "catalog.json");
    const auto mapFound = st.profile.find(fs::path("Voices") / "mapping.json");
    const bool usingDefaults = catFound.empty() && mapFound.empty();
    const auto catPath = catFound.empty() ? (st.library / "catalog.json") : catFound;
    const auto mapPath = mapFound.empty() ? (st.library / "mapping.json") : mapFound;
    return loadSnapshotFromFiles(catPath, mapPath, st.library, userDir, usingDefaults);
}

void VoiceReactions::saveConfig(const VoiceConfigSnapshot& config)
{
    auto& st = *state_;
    if (st.profile.native.empty()) throw std::runtime_error("Profile directory is unavailable");
    const auto voicesDir = st.profile.native / "Voices";
    fs::create_directories(voicesDir);

    Json voicesArr = Json::array();
    for (const auto& entry : config.catalog) {
        Json item = {
            {"id", entry.id},
            {"file", entry.file},
            {"text", entry.text},
            {"seconds", entry.seconds},
        };
        if (!entry.sourceName.empty()) item["source_name"] = entry.sourceName;
        if (!entry.wwiseId.empty()) item["wwise_id"] = entry.wwiseId;
        if (!entry.sha256.empty()) item["sha256"] = entry.sha256;
        voicesArr.push_back(std::move(item));
    }
    writeJsonAtomic(voicesDir / "catalog.json", Json{{"voices", std::move(voicesArr)}});

    Json triggersArr = Json::array();
    for (const auto& trig : config.triggers) {
        triggersArr.push_back({
            {"trigger", trig.trigger},
            {"enabled", trig.enabled},
            {"cooldownSeconds", std::max(0.0, trig.cooldownSeconds)},
            {"chance", std::clamp(trig.chance, 0.0, 1.0)},
            {"voices", trig.voices},
        });
    }
    writeJsonAtomic(voicesDir / "mapping.json", Json{
        {"enabled", config.enabled},
        {"idleCooldownSeconds", std::max(0.0, config.idleCooldownSeconds)},
        {"triggers", std::move(triggersArr)},
    });

    st.clips.clear();
    st.refresh(0.0, true);
}

VoiceConfigSnapshot VoiceReactions::resetToDefaults()
{
    auto& st = *state_;
    const auto defCatalog = st.library / "catalog.json";
    const auto defMapping = st.library / "mapping.json";
    if (!fs::is_regular_file(defCatalog) || !fs::is_regular_file(defMapping))
        throw std::runtime_error("Default game voice library was not found");
    const auto userDir = st.profile.native.empty() ? fs::path{} : (st.profile.native / "Voices");
    auto snap = loadSnapshotFromFiles(defCatalog, defMapping, st.library, userDir, false);
    if (!st.profile.native.empty()) saveConfig(snap);
    return snap;
}

bool VoiceReactions::previewVoice(const std::string& id, const std::string& fileHint)
{
    auto& st = *state_;
    if (st.recording) return false;
    try {
        fs::path file;
        if (!fileHint.empty()) {
            file = utf8ToPath(fileHint);
        } else {
            st.refresh(0.0);
            const auto found = st.bindings.files.find(id);
            if (found == st.bindings.files.end()) return false;
            file = found->second;
        }
        const auto path = st.resolveAudioPath(file);
        auto clip = st.clips.find(path);
        if (clip == st.clips.end()) clip = st.clips.emplace(path, loadWave(path)).first;
        st.dialogue.reset();
        st.speaker.play(clip->second);
        return true;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Ellen voice preview: %s\n", error.what());
        return false;
    }
}

void VoiceReactions::stopPreview()
{
    if (!state_->dialogue) state_->speaker.stop();
}

VoiceCatalogEntry VoiceReactions::importCustomWav(const fs::path& sourceWav, const std::string& displayText)
{
    auto& st = *state_;
    if (st.profile.native.empty()) throw std::runtime_error("Profile directory is unavailable");
    const WaveClip decoded = loadWave(sourceWav);
    const double seconds = decoded.channels > 0 && decoded.rate > 0
        ? double(decoded.samples.size() / decoded.channels) / double(decoded.rate)
        : 0.0;

    const auto audioDir = st.profile.native / "Voices/Audio";
    fs::create_directories(audioDir);
    fs::path filename = sourceWav.filename();
    fs::path dest = audioDir / filename;
    int suffix = 1;
    std::error_code ec;
    while (fs::exists(dest, ec) && !fs::equivalent(sourceWav, dest, ec)) {
        dest = audioDir / (sourceWav.stem().wstring() + L"_" + std::to_wstring(suffix++) + sourceWav.extension().wstring());
    }
    if (!fs::exists(dest, ec) || !fs::equivalent(sourceWav, dest, ec)) {
        fs::copy_file(sourceWav, dest, fs::copy_options::overwrite_existing);
    }

    const std::string stemUtf8 = pathToUtf8(dest.stem());
    VoiceCatalogEntry entry;
    entry.id = sanitizeVoiceId(stemUtf8);
    entry.file = "Audio/" + pathToUtf8(dest.filename());
    entry.text = displayText.empty() ? stemUtf8 : displayText;
    entry.seconds = std::round(seconds * 1000.0) / 1000.0;
    entry.sourceName = "Custom";
    return entry;
}
}
