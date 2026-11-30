#pragma once

#include "character.h"
#include "profile.h"
#include "renderer.h"

namespace zzz {
enum class DesktopCheck { none, window, voice, chat, microphone, classroom };
int showDesktop(const CharacterSpec& character, Renderer& renderer, Scene scene, const std::filesystem::path& assets,
    const std::filesystem::path& standingAssets, bool seated, const ProfilePaths& profile,
    DesktopSettings settings, DesktopCheck smoke,
    const std::filesystem::path& classroomAssets = {}, bool startInClassroom = false);
}
