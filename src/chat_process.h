#pragma once

#include "profile.h"

#include <windows.h>
#include <json.hpp>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace zzz {
using Json = nlohmann::json;

std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);
std::wstring commandArgument(std::wstring_view value);
std::vector<std::uint8_t> audioBytes(const std::string& encoded);
Json readVoiceSettings(const ProfilePaths& profile);
std::filesystem::path temporaryRecording();

struct CloseHandleOnExit {
    void operator()(void* handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

class ChatProcess {
public:
    ~ChatProcess();

    void startAgent(const ProfilePaths& profile, const std::filesystem::path& assets,
        const std::filesystem::path& runtimeJson = {});
    void startAgentWorker(const ProfilePaths& profile, std::wstring_view workerKind);
    void stop();
    bool exists() const { return bool(process_); }
    HANDLE processHandle() const { return process_.get(); }
    HANDLE jobHandle() const { return job_.get(); }
    void write(const Json& message);
    std::deque<Json> drain();

private:
    void launch(const ProfilePaths& profile, const std::filesystem::path& script, std::wstring extraArguments);
    void read(HANDLE pipe);

    Handle process_, job_, input_;
    std::thread reader_;
    std::mutex mutex_;
    std::deque<Json> messages_;
};

} // namespace zzz
