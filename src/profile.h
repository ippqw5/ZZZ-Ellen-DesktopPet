#pragma once

#include "character.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace zzz {
struct ProfilePaths {
    std::filesystem::path native;

    std::filesystem::path find(const std::filesystem::path& relative) const;
};

ProfilePaths desktopProfile(const CharacterSpec& character, std::filesystem::path native);
std::filesystem::path executablePath();

struct WindowSize {
    int width = 480, height = 600;
    bool operator==(const WindowSize&) const = default;
};

struct Hotkey {
    unsigned key, modifiers;
    bool operator==(const Hotkey&) const = default;
    bool valid() const;
};

struct DesktopSettings {
    static constexpr int minFrameRate = 15;
    static constexpr int maxFrameRate = 240;
    static constexpr float minAvatarScale = .5f;
    static constexpr float maxAvatarScale = 1.5f;
    static constexpr float minClassroomCameraDistance = .55f;
    static constexpr float maxClassroomCameraDistance = 1.25f;

    bool topmost = true, clickThrough = false;
    Hotkey menu, voice;
    std::size_t outfit = 0;
    int frameRateLimit = 30;
    float avatarScale = 1.f;
    float classroomCameraDistance = .78f;
    bool showFps = false;
    bool classroomBackground = false;
    bool avatarPerspective = true;
    bool chatEnabled = false;
    bool voiceInputEnabled = false;
    bool voiceReplyEnabled = false;
};

struct AgentModelOption {
    std::string id;
    std::string label;
};

struct ChatProviderSettings {
    std::string provider = "dsh";
    std::string dshModel = "deepseek-flash";
    std::string codexModel = "gpt-6.2-sol";

    bool operator==(const ChatProviderSettings&) const = default;
    std::string& modelFor(std::string_view name) { return name == "codex" ? codexModel : dshModel; }
    const std::string& modelFor(std::string_view name) const { return name == "codex" ? codexModel : dshModel; }
};

DesktopSettings loadDesktopSettings(const CharacterSpec& character, const ProfilePaths& profile);
void saveWindowSettings(const CharacterSpec& character, const ProfilePaths& profile, const DesktopSettings& settings);
void saveHotkeys(const ProfilePaths& profile, const DesktopSettings& settings);
std::vector<AgentModelOption> availableAgentModels(std::string_view provider);
ChatProviderSettings loadChatProviderSettings(const ProfilePaths& profile);
void saveChatProviderSettings(const ProfilePaths& profile, const ChatProviderSettings& settings);
}
