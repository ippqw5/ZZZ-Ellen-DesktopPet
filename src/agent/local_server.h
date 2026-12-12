#pragma once

#include "desktop/profile.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace zzz {

struct MemoryItem {
    std::string id;
    std::string category;
    std::string key;
    std::string value;
    std::string source;
    std::string updatedAt;
};

struct LocalControlCommand {
    std::string pose;
    std::string outfit;
    std::string speakText;
    std::string speakEmotion;
    std::string bubble;
};

struct ObservedSessionEvent {
    std::string agent;
    std::string externalId;
    std::string title;
    std::string state;
    std::string workspace;
    std::string openUrl;
    std::uint32_t pid = 0;
    std::int64_t ttlMs = 600000;
    std::int64_t updatedMs = 0;
};

class LocalServer {
public:
    LocalServer(const ProfilePaths& profile, bool smokeTest = false);
    ~LocalServer();

    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    std::uint16_t port() const { return port_; }
    const std::string& token() const { return token_; }
    const std::filesystem::path& runtimePath() const { return primaryRuntimePath_; }
    bool running() const { return port_ != 0; }

    void setScreenCaptureAllowed(bool allowed) { screenCaptureAllowed_.store(allowed, std::memory_order_release); }
    bool screenCaptureAllowed() const { return screenCaptureAllowed_.load(std::memory_order_acquire); }

    std::vector<LocalControlCommand> drainControls();
    std::vector<ObservedSessionEvent> drainEvents();

    std::vector<MemoryItem> listMemory();
    MemoryItem upsertMemory(std::string key, std::string value,
        std::string category = "preference", std::string source = "ui");
    bool deleteMemory(std::string_view keyOrId);

    static bool isProcessAlive(std::uint32_t pid);

private:
    void start();
    void stop();
    void serveLoop();
    void handleClient(std::uintptr_t clientSocket);
    void writeRuntimeFiles();
    void removeRuntimeFiles();
    std::vector<MemoryItem> loadMemoryUnlocked();
    void saveMemoryUnlocked(const std::vector<MemoryItem>& items);

    ProfilePaths profile_;
    bool smokeTest_ = false;
    std::uint16_t port_ = 0;
    std::string token_;
    std::filesystem::path primaryRuntimePath_;
    std::vector<std::filesystem::path> runtimePaths_;

    std::atomic<std::uintptr_t> listenSocket_{~std::uintptr_t{0}};
    bool wsaInitialized_ = false;
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> screenCaptureAllowed_{true};
    std::thread serverThread_;

    std::mutex controlMutex_;
    std::vector<LocalControlCommand> controls_;

    std::mutex eventMutex_;
    std::vector<ObservedSessionEvent> events_;

    std::mutex memoryMutex_;
};

} // namespace zzz
