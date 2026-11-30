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
constexpr auto hotkeyFile = "CodexChat/hotkeys.json";
constexpr auto providerFile = "CodexChat/provider.json";

fs::path knownFolder(REFKNOWNFOLDERID id)
{
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &value)))
        throw std::runtime_error("Could not find the Windows profile directory");
    const fs::path result(value);
    CoTaskMemFree(value);
    return result;
}

std::string trimCopy(std::string_view text)
{
    std::size_t begin = 0, end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' || text[begin] == '\n'))
        ++begin;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
        --end;
    return std::string(text.substr(begin, end - begin));
}

std::string defaultCodexModelFromCliConfig()
{
    try {
        const auto cfgPath = knownFolder(FOLDERID_Profile) / ".codex" / "config.toml";
        std::ifstream input(cfgPath, std::ios::binary);
        if (!input) return {};
        std::string line;
        while (std::getline(input, line)) {
            const auto trimmed = trimCopy(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;
            if (trimmed[0] == '[') break; // stop at first table header
            if (trimmed.rfind("model", 0) == 0) {
                const auto eq = trimmed.find('=');
                if (eq == std::string::npos) continue;
                if (trimCopy(std::string_view(trimmed).substr(0, eq)) != "model") continue;
                auto val = trimCopy(std::string_view(trimmed).substr(eq + 1));
                if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') || (val.front() == '\'' && val.back() == '\'')))
                    return val.substr(1, val.size() - 2);
            }
        }
    } catch (...) {}
    return {};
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
    auto key = binding.key;
    if (key >= VK_F1 && key <= VK_F12) key = 282 + key - VK_F1;
    else if (key >= 'A' && key <= 'Z') key = key - 'A' + 'a';
    return {{"key", key}, {"ctrl", bool(binding.modifiers & MOD_CONTROL)},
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
}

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

ProfilePaths desktopProfile(const CharacterSpec& character, fs::path native)
{
    if (native.empty()) {
        const auto appRoot = knownFolder(FOLDERID_LocalAppData) / "ZZZ-Ellen-DesktopPet";
        native = appRoot / character.profileDirName;
        if (!character.previousProfileDirName.empty()) {
            const auto previousNative = appRoot / character.previousProfileDirName;
            std::error_code ec;
            if (!fs::exists(native, ec) && fs::is_directory(previousNative, ec)) {
                fs::create_directories(native.parent_path(), ec);
                fs::copy(previousNative, native, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
            }
        }
    }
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
    result.classroomBackground = window.value("classroomBackground", false);
    result.avatarPerspective = window.value("avatarPerspective", true);
    result.chatEnabled = window.value("chatEnabled", false);
    result.voiceInputEnabled = window.value("voiceInputEnabled", false);
    result.voiceReplyEnabled = window.value("voiceReplyEnabled", false);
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
    const auto camDist = window.find("classroomCameraDistance");
    if (camDist != window.end() && camDist->is_number()) {
        const auto value = camDist->get<float>();
        if (value >= DesktopSettings::minClassroomCameraDistance &&
            value <= DesktopSettings::maxClassroomCameraDistance)
            result.classroomCameraDistance = value;
    }
    const auto hotkeys = readObject(profile.find(hotkeyFile));
    result.menu = decode(hotkeys.value("menu", Json{}), result.menu);
    result.voice = decode(hotkeys.value("voice", Json{}), result.voice);
    return result;
}

void saveWindowSettings(const CharacterSpec& character, const ProfilePaths& profile, const DesktopSettings& settings)
{
    if (!profile.native.empty()) saveObject(profile.native / windowFile,
        {{"topmost", settings.topmost}, {"mousePassthrough", settings.clickThrough},
         {"outfit", std::string(character.outfit(settings.outfit).id)},
         {"frameRateLimit", settings.frameRateLimit}, {"avatarScale", settings.avatarScale},
         {"classroomCameraDistance", settings.classroomCameraDistance},
         {"showFps", settings.showFps}, {"classroomBackground", settings.classroomBackground},
         {"avatarPerspective", settings.avatarPerspective},
         {"chatEnabled", settings.chatEnabled},
         {"voiceInputEnabled", settings.voiceInputEnabled},
         {"voiceReplyEnabled", settings.voiceReplyEnabled}});
}

void saveHotkeys(const ProfilePaths& profile, const DesktopSettings& settings)
{
    if (!profile.native.empty()) saveObject(profile.native / hotkeyFile,
        {{"menu", encode(settings.menu)}, {"voice", encode(settings.voice)}});
}

std::vector<AgentModelOption> availableAgentModels(std::string_view provider)
{
    if (provider == "codex") {
        std::vector<std::pair<int, AgentModelOption>> discovered;
        try {
            const auto cachePath = knownFolder(FOLDERID_Profile) / ".codex" / "models_cache.json";
            if (fs::is_regular_file(cachePath)) {
                const auto root = readObject(cachePath);
                if (const auto it = root.find("models"); it != root.end() && it->is_array()) {
                    for (const auto& entry : *it) {
                        if (!entry.is_object()) continue;
                        if (entry.value("visibility", "list") != "list") continue;
                        const auto slug = trimCopy(entry.value("slug", std::string{}));
                        if (slug.empty()) continue;
                        const auto display = trimCopy(entry.value("display_name", std::string{}));
                        const std::string label = (!display.empty() && display != slug)
                            ? (display + " (" + slug + ")")
                            : slug;
                        discovered.push_back({entry.value("priority", 999), {slug, label}});
                    }
                }
            }
        } catch (...) {}
        if (!discovered.empty()) {
            std::stable_sort(discovered.begin(), discovered.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
            std::vector<AgentModelOption> result;
            result.reserve(discovered.size());
            for (auto& item : discovered) result.push_back(std::move(item.second));
            return result;
        }
        return {
            {"gpt-6.2-sol", "GPT-6.2-Sol (gpt-6.2-sol)"},
            {"gpt-6.2-astra", "GPT-6.2-Astra (gpt-6.2-astra)"},
            {"gpt-6.1-terra", "GPT-6.1 Terra (gpt-6.1-terra)"},
            {"gpt-6.1-sol", "GPT-6.1-Sol (gpt-6.1-sol)"},
            {"gpt-6-astra", "GPT-6-Astra (gpt-6-astra)"},
            {"gpt-6-sol", "GPT-6-Sol (gpt-6-sol)"},
            {"gpt-6-luna", "GPT-6-Luna (gpt-6-luna)"},
        };
    }
    return {
        {"deepseek-flash", "DeepSeek-V4.1-Flash (deepseek-flash)"},
        {"deepseek-v4-pro", "DeepSeek-V4-Pro (deepseek-v4-pro)"},
        {"deepseek-v4-flash", "DeepSeek-V4-Flash (deepseek-v4-flash)"},
    };
}

ChatProviderSettings loadChatProviderSettings(const ProfilePaths& profile)
{
    ChatProviderSettings result;
    if (const auto cliDefault = defaultCodexModelFromCliConfig(); !cliDefault.empty())
        result.codexModel = cliDefault;
    else if (const auto models = availableAgentModels("codex"); !models.empty())
        result.codexModel = models.front().id;

    try {
        const auto root = readObject(profile.find(providerFile));
        const auto rawProvider = trimCopy(root.value("provider", std::string{"dsh"}));
        if (rawProvider == "codex") result.provider = "codex";
        else result.provider = "dsh";

        if (const auto it = root.find("providers"); it != root.end() && it->is_object()) {
            auto readModel = [&](const char* key) -> std::string {
                const auto pIt = it->find(key);
                if (pIt != it->end() && pIt->is_object())
                    return trimCopy(pIt->value("model", std::string{}));
                return {};
            };
            if (const auto m = readModel("dsh"); !m.empty()) result.dshModel = m;
            else if (const auto legacy = readModel("deepseek"); !legacy.empty()) result.dshModel = legacy;
            if (const auto m = readModel("codex"); !m.empty()) result.codexModel = m;
        }
    } catch (...) {}
    return result;
}

void saveChatProviderSettings(const ProfilePaths& profile, const ChatProviderSettings& settings)
{
    if (profile.native.empty()) return;
    Json root = Json::object();
    try {
        if (const auto existing = profile.find(providerFile); !existing.empty())
            root = readObject(existing);
    } catch (...) {
        root = Json::object();
    }
    const std::string provider = settings.provider == "codex" ? "codex" : "dsh";
    root["provider"] = provider;
    if (!root.contains("providers") || !root["providers"].is_object())
        root["providers"] = Json::object();
    auto& providers = root["providers"];
    if (!providers.contains("dsh") || !providers["dsh"].is_object())
        providers["dsh"] = Json::object();
    const std::string dshModel = trimCopy(settings.dshModel);
    providers["dsh"]["model"] = dshModel.empty() ? "deepseek-flash" : dshModel;
    if (!providers["dsh"].contains("apiKeyEnv"))
        providers["dsh"]["apiKeyEnv"] = "DEEPSEEK_API_KEY";

    if (!providers.contains("codex") || !providers["codex"].is_object())
        providers["codex"] = Json::object();
    const std::string codexModel = trimCopy(settings.codexModel);
    if (!codexModel.empty()) providers["codex"]["model"] = codexModel;

    saveObject(profile.native / providerFile, root);
}
}
