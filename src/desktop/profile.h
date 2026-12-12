#pragma once

#include "characters/character.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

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
    unsigned key = 0, modifiers = 0;
    bool operator==(const Hotkey&) const = default;
    bool empty() const { return key == 0; }
    bool valid() const;
    static constexpr Hotkey unbound() { return {0, 0}; }
};

struct DesktopSettings {
    static constexpr int minFrameRate = 15;
    static constexpr int maxFrameRate = 240;
    static constexpr float minAvatarScale = .5f;
    static constexpr float maxAvatarScale = 1.5f;

    bool topmost = true, clickThrough = false;
    Hotkey menu, voice, clickThroughHotkey;
    std::size_t outfit = 0;
    int frameRateLimit = 30;
    float avatarScale = 1.f;
    bool showFps = false;
    bool avatarPerspective = true;
    bool watermelonHelmet = false;
    bool agentEnabled = true;
    std::string workspacePersonaMode = "light"; // "off" | "light" | "full"
    bool fastVoiceCommands = true;
    bool allowScreenCapture = true;
};

DesktopSettings loadDesktopSettings(const CharacterSpec& character, const ProfilePaths& profile);
void saveWindowSettings(const CharacterSpec& character, const ProfilePaths& profile, const DesktopSettings& settings);
void saveHotkeys(const ProfilePaths& profile, const DesktopSettings& settings);
} // namespace zzz
