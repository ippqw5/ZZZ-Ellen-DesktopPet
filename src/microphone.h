#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace zzz {
class Microphone {
public:
    static constexpr int sampleRate = 16000;
    static constexpr int limitSeconds = 29;

    Microphone();
    ~Microphone();
    bool recording() const;
    void start(std::wstring_view name);
    void read();
    std::span<const std::int16_t> samples() const;
    std::vector<std::int16_t> finish();
    void cancel();

private:
    struct Capture;
    std::unique_ptr<Capture> capture_;
};

void writeRecording(const std::filesystem::path& path, std::span<const std::int16_t> samples);
}
