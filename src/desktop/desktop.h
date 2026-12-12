#pragma once

#include "characters/character.h"
#include "profile.h"
#include "render/renderer.h"

namespace zzz {
enum class DesktopCheck { none, window, voice, seat, agent };
int showDesktop(const CharacterSpec& character, Renderer& renderer, Scene scene, const std::filesystem::path& assets,
    const std::filesystem::path& standingAssets, bool seated, const ProfilePaths& profile,
    DesktopSettings settings, DesktopCheck smoke,
    const std::filesystem::path& unifiedAssets = {});
} // namespace zzz
