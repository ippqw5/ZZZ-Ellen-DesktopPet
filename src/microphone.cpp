#include "microphone.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace zzz {
namespace {
using Microsoft::WRL::ComPtr;

void checked(HRESULT result, const char* operation)
{
    if (FAILED(result)) throw std::runtime_error(std::string(operation) + " (" + std::to_string(result) + ")");
}

ComPtr<IMMDevice> inputDevice(std::wstring_view name)
{
    ComPtr<IMMDeviceEnumerator> enumerator;
    checked(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&enumerator)), "Could not open Windows audio devices");
    if (name.empty()) {
        ComPtr<IMMDevice> device;
        checked(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device), "Could not open the Windows default microphone");
        return device;
    }
    ComPtr<IMMDeviceCollection> inputs;
    checked(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &inputs), "Could not enumerate microphones");
    UINT count = 0;
    checked(inputs->GetCount(&count), "Could not count microphones");
    if (!count) throw std::runtime_error("没有可用的 Windows 麦克风。");
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        checked(inputs->Item(index, &device), "Could not read a microphone device");
        ComPtr<IPropertyStore> properties;
        if (FAILED(device->OpenPropertyStore(STGM_READ, &properties))) continue;
        PROPVARIANT value{};
        const auto result = properties->GetValue(PKEY_Device_FriendlyName, &value);
        const bool matches = SUCCEEDED(result) && value.vt == VT_LPWSTR && value.pwszVal && name == value.pwszVal;
        PropVariantClear(&value);
        if (matches) return device;
    }
    throw std::runtime_error("找不到 stt.json 中指定的麦克风。");
}
}

struct Microphone::Capture {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> reader;
    std::vector<std::int16_t> samples;
    bool initialized = false, started = false;

    ~Capture()
    {
        if (started) client->Stop();
        reader.Reset();
        client.Reset();
        if (initialized) CoUninitialize();
    }
};

Microphone::Microphone() = default;
Microphone::~Microphone() = default;
bool Microphone::recording() const { return bool(capture_); }

std::span<const std::int16_t> Microphone::samples() const
{
    return capture_ ? std::span<const std::int16_t>(capture_->samples) : std::span<const std::int16_t>{};
}

void Microphone::start(std::wstring_view name)
{
    if (capture_) throw std::logic_error("A microphone capture is already running");
    auto capture = std::make_unique<Capture>();
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (com != RPC_E_CHANGED_MODE) checked(com, "Could not initialize microphone COM");
    capture->initialized = SUCCEEDED(com);
    const auto device = inputDevice(name);
    checked(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
        reinterpret_cast<void**>(capture->client.GetAddressOf())), "Could not activate the microphone");
    const WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, sampleRate, sampleRate * 2, 2, 16, 0};
    checked(capture->client->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 10000000, 0, &format, nullptr),
        "无法打开麦克风。请检查 Windows 麦克风权限");
    checked(capture->client->GetService(IID_PPV_ARGS(&capture->reader)), "Could not open the microphone capture stream");
    capture->samples.reserve(std::size_t(sampleRate) * limitSeconds);
    checked(capture->client->Start(), "Could not start the microphone");
    capture->started = true;
    capture_ = std::move(capture);
}

void Microphone::read()
{
    if (!capture_) return;
    auto& buffer = capture_->samples;
    constexpr std::size_t limit = sampleRate * limitSeconds;
    for (;;) {
        UINT32 frames = 0;
        checked(capture_->reader->GetNextPacketSize(&frames), "Could not read microphone packet size");
        if (!frames) return;
        BYTE* data = nullptr;
        DWORD flags = 0;
        checked(capture_->reader->GetBuffer(&data, &frames, &flags, nullptr, nullptr),
            "Could not read microphone samples");
        const auto count = std::min<std::size_t>(frames, limit - buffer.size());
        const auto offset = buffer.size();
        buffer.resize(offset + count);
        if (count && !(flags & AUDCLNT_BUFFERFLAGS_SILENT))
            std::memcpy(buffer.data() + offset, data, count * sizeof(std::int16_t));
        checked(capture_->reader->ReleaseBuffer(frames), "Could not release microphone samples");
    }
}

std::vector<std::int16_t> Microphone::finish()
{
    if (!capture_) return {};
    read();
    auto samples = std::move(capture_->samples);
    cancel();
    return samples;
}

void Microphone::cancel() { capture_.reset(); }

void writeRecording(const std::filesystem::path& path, std::span<const std::int16_t> samples)
{
    const auto bytes = std::uint32_t(samples.size_bytes());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    const auto word = [&](std::uint16_t value) { output.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const auto dword = [&](std::uint32_t value) { output.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
    output.write("RIFF", 4);
    dword(bytes + 36);
    output.write("WAVEfmt ", 8);
    dword(16);
    word(1);
    word(1);
    dword(Microphone::sampleRate);
    dword(Microphone::sampleRate * 2);
    word(2);
    word(16);
    output.write("data", 4);
    dword(bytes);
    output.write(reinterpret_cast<const char*>(samples.data()), bytes);
    output.close();
    if (!output) throw std::runtime_error("无法保存临时录音。");
}
}
