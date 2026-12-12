#include "profile.h"

#include <windows.h>
#include <shlobj.h>
#include <json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace zzz {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr auto windowFile = "desktop-window.json";
constexpr auto hotkeyFile = "hotkeys.json";
constexpr auto legacyHotkeyFile = "chat/hotkeys.json";

fs::path knownFolder(REFKNOWNFOLDERID id)
{
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &value)))
        throw std::runtime_error("Could not find the Windows profile directory");
    const fs::path result(value);
    CoTaskMemFree(value);
    return result;
}

Json readObject(const fs::path& path)
{
    if (path.empty()) return Json::object();
    std::ifstream input(path, std::ios::binary);
    auto value = Json::parse(input, nullptr, false);
    if (!value.is_object()) throw std::runtime_error("Invalid configuration: " + path.string());
    return value;
}

void saveObject(const fs::path& path, const Json& value)
{
    fs::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output << value.dump(4) << '\n';
        output.close();
        if (!output) throw std::runtime_error("Could not write configuration: " + path.string());
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        throw std::runtime_error("Could not replace configuration: " + path.string());
}

Hotkey decode(const Json& value, Hotkey fallback)
{
    if (!value.is_object()) return fallback;
    if (value.value("unbound", false)) return Hotkey::unbound();
    const auto keyField = value.find("key");
    if (keyField != value.end() && keyField->is_number_integer() && keyField->get<int>() == 0)
        return Hotkey::unbound();
    const auto unityKey = value.value("key", 0);
    unsigned key = 0;
    if (unityKey >= 282 && unityKey <= 293) key = VK_F1 + unityKey - 282;
    else if (unityKey >= 'a' && unityKey <= 'z') key = unityKey - 'a' + 'A';
    else if ((unityKey >= '0' && unityKey <= '9') || unityKey == VK_SPACE) key = unityKey;
    const unsigned modifiers = (value.value("ctrl", false) ? MOD_CONTROL : 0) |
        (value.value("alt", false) ? MOD_ALT : 0) | (value.value("shift", false) ? MOD_SHIFT : 0);
    const Hotkey binding{key, modifiers};
    return binding.valid() ? binding : fallback;
}

Json encode(Hotkey binding)
{
    if (binding.empty()) {
        return {{"unbound", true}, {"key", 0}, {"ctrl", false}, {"alt", false}, {"shift", false}};
    }
    auto key = binding.key;
    if (key >= VK_F1 && key <= VK_F12) key = 282 + key - VK_F1;
    else if (key >= 'A' && key <= 'Z') key = key - 'A' + 'a';
    return {{"unbound", false}, {"key", key}, {"ctrl", bool(binding.modifiers & MOD_CONTROL)},
        {"alt", bool(binding.modifiers & MOD_ALT)}, {"shift", bool(binding.modifiers & MOD_SHIFT)}};
}

std::size_t decodeOutfit(const CharacterSpec& character, const Json& window)
{
    const auto saved = window.value("outfit", std::string{});
    if (!saved.empty()) {
        if (const auto index = character.findOutfitIndex(saved)) return *index;
    }
    return character.defaultOutfitIndex;
}

std::string normalizeWorkspacePersonaMode(std::string_view raw)
{
    if (raw == "off" || raw == "light" || raw == "full") return std::string(raw);
    return "light";
}
} // namespace

fs::path ProfilePaths::find(const fs::path& relative) const
{
    if (!native.empty() && fs::is_regular_file(native / relative)) return native / relative;
    return {};
}

fs::path executablePath()
{
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (!length || length == path.size()) throw std::runtime_error("Could not find the executable path");
    path.resize(length);
    return path;
}

void migrateLegacyChatLayout(const fs::path& native)
{
    std::error_code ec;
    const auto oldChat = native / "CodexChat";
    const auto newChat = native / "chat";
    if (fs::is_directory(oldChat, ec) && !fs::exists(newChat, ec)) {
        fs::rename(oldChat, newChat, ec);
        if (ec) {
            ec.clear();
            fs::create_directories(newChat, ec);
            fs::copy(oldChat, newChat, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
        }
    }
    const auto rootHotkeys = native / hotkeyFile;
    const auto chatHotkeys = native / legacyHotkeyFile;
    if (!fs::is_regular_file(rootHotkeys, ec) && fs::is_regular_file(chatHotkeys, ec)) {
        fs::rename(chatHotkeys, rootHotkeys, ec);
        if (ec) {
            ec.clear();
            fs::copy_file(chatHotkeys, rootHotkeys, fs::copy_options::skip_existing, ec);
        }
    }
}

ProfilePaths desktopProfile(const CharacterSpec& character, fs::path native)
{
    if (native.empty()) {
        native = executablePath().parent_path() / "config" / character.profileDirName;
        std::error_code ec;
        if (!fs::exists(native, ec)) {
            const auto legacyRoot = knownFolder(FOLDERID_LocalAppData) / "ZZZ-Ellen-DesktopPet" / character.profileDirName;
            if (fs::is_directory(legacyRoot, ec)) {
                fs::create_directories(native.parent_path(), ec);
                fs::copy(legacyRoot, native, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
            }
        }
    }
    migrateLegacyChatLayout(native);
    return {std::move(native)};
}

bool Hotkey::valid() const
{
    return (modifiers & ~(MOD_CONTROL | MOD_ALT | MOD_SHIFT)) == 0 &&
        ((key >= VK_F1 && key <= VK_F12) || (key >= 'A' && key <= 'Z') ||
            (key >= '0' && key <= '9') || key == VK_SPACE);
}

DesktopSettings loadDesktopSettings(const CharacterSpec& character, const ProfilePaths& profile)
{
    DesktopSettings result{.menu = {VK_F1, 0}, .voice = {'V', MOD_CONTROL | MOD_ALT},
        .outfit = character.defaultOutfitIndex};
    const auto window = readObject(profile.find(windowFile));
    result.topmost = window.value("topmost", true);
    result.clickThrough = window.value("mousePassthrough", false);
    result.showFps = window.value("showFps", false);
    result.avatarPerspective = window.value("avatarPerspective", true);
    result.watermelonHelmet = window.value("watermelonHelmet", false);
    result.agentEnabled = window.value("agentEnabled", true);
    result.workspacePersonaMode = normalizeWorkspacePersonaMode(window.value("workspacePersonaMode", std::string{"light"}));
    result.fastVoiceCommands = window.value("fastVoiceCommands", true);
    result.allowScreenCapture = window.value("allowScreenCapture", true);
    result.outfit = decodeOutfit(character, window);
    const auto limit = window.find("frameRateLimit");
    if (limit != window.end() && limit->is_number_integer() &&
        *limit >= DesktopSettings::minFrameRate && *limit <= DesktopSettings::maxFrameRate)
        result.frameRateLimit = limit->get<int>();
    const auto scale = window.find("avatarScale");
    if (scale != window.end() && scale->is_number()) {
        const auto value = scale->get<float>();
        if (value >= DesktopSettings::minAvatarScale && value <= DesktopSettings::maxAvatarScale)
            result.avatarScale = value;
    }
    auto hotkeyPath = profile.find(hotkeyFile);
    if (hotkeyPath.empty()) hotkeyPath = profile.find(legacyHotkeyFile);
    const auto hotkeys = readObject(hotkeyPath);
    result.menu = decode(hotkeys.value("menu", Json{}), result.menu);
    result.voice = decode(hotkeys.value("voice", Json{}), result.voice);
    result.clickThroughHotkey = decode(hotkeys.value("mousePassthrough", Json{}), result.clickThroughHotkey);
    return result;
}

void saveWindowSettings(const CharacterSpec& character, const ProfilePaths& profile, const DesktopSettings& settings)
{
    if (!profile.native.empty()) saveObject(profile.native / windowFile,
        {{"topmost", settings.topmost}, {"mousePassthrough", settings.clickThrough},
         {"outfit", std::string(character.outfit(settings.outfit).id)},
         {"frameRateLimit", settings.frameRateLimit}, {"avatarScale", settings.avatarScale},
         {"showFps", settings.showFps},
         {"avatarPerspective", settings.avatarPerspective},
         {"watermelonHelmet", settings.watermelonHelmet},
         {"agentEnabled", settings.agentEnabled},
         {"workspacePersonaMode", normalizeWorkspacePersonaMode(settings.workspacePersonaMode)},
         {"fastVoiceCommands", settings.fastVoiceCommands},
         {"allowScreenCapture", settings.allowScreenCapture}});
}

void saveHotkeys(const ProfilePaths& profile, const DesktopSettings& settings)
{
    if (!profile.native.empty()) saveObject(profile.native / hotkeyFile,
        {{"menu", encode(settings.menu)}, {"voice", encode(settings.voice)},
         {"mousePassthrough", encode(settings.clickThroughHotkey)}});
}

} // namespace zzz
