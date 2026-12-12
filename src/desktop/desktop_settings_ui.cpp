#include "desktop_internal.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <commdlg.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string_view>

namespace zzz {
namespace {
constexpr std::array<const char*, 3> personaModeIds{"off", "light", "full"};
constexpr std::array<const char*, 3> personaModeLabels{"关闭", "轻量口吻（默认）", "完整人设"};

constexpr std::array<const char*, 7> triggerLabels{
    "摸头 (head)",
    "拎起 (drag)",
    "放下 (place)",
    "待机 · 常规 (idle.campus)",
    "待机 · 放松 (idle.relaxed)",
    "待机 · 思考 (idle.thinking)",
    "待机 · 好奇 (idle.curious)",
};

int personaModeIndex(std::string_view mode)
{
    if (mode == "off") return 0;
    if (mode == "full") return 2;
    return 1;
}

std::string lowerAscii(std::string_view text)
{
    std::string out(text);
    for (char& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    return out;
}

bool containsCI(std::string_view haystack, std::string_view needle)
{
    if (needle.empty()) return true;
    return lowerAscii(haystack).find(lowerAscii(needle)) != std::string::npos;
}

double processWorkingSetMb(HANDLE proc)
{
    if (!proc) return 0.0;
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (!K32GetProcessMemoryInfo(proc, &pmc, sizeof(pmc))) return 0.0;
    return double(pmc.WorkingSetSize) / (1024.0 * 1024.0);
}

struct JobTreeMemory {
    double ramMb = 0.0;
    unsigned processCount = 0;
};

JobTreeMemory jobTreeMemory(HANDLE job)
{
    JobTreeMemory result;
    if (!job) return result;
    alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) std::array<std::byte, 4096> buf{};
    DWORD retLen = 0;
    if (!QueryInformationJobObject(job, JobObjectBasicProcessIdList, buf.data(), DWORD(buf.size()), &retLen)) {
        return result;
    }
    const auto* list = reinterpret_cast<const JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf.data());
    result.processCount = unsigned(list->NumberOfProcessIdsInList);
    for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE,
            DWORD(list->ProcessIdList[i]));
        if (!h) continue;
        result.ramMb += processWorkingSetMb(h);
        CloseHandle(h);
    }
    return result;
}

struct GpuPerfMetrics {
    std::string adapterName;
    double processVramMb = 0.0;
    double budgetVramMb = 0.0;
    double dedicatedTotalMb = 0.0;
    double nvmlUsedMb = 0.0;
    double nvmlTotalMb = 0.0;
};

GpuPerfMetrics queryGpuPerfMetrics(IDXGIFactory2* factory)
{
    GpuPerfMetrics out;
    if (factory) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter1;
        for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter1) != DXGI_ERROR_NOT_FOUND; ++idx) {
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter1->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                adapter1.Reset();
                continue;
            }
            out.adapterName = utf8(desc.Description);
            out.dedicatedTotalMb = double(desc.DedicatedVideoMemory) / (1024.0 * 1024.0);
            Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
            if (SUCCEEDED(adapter1.As(&adapter3))) {
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                    out.processVramMb = double(info.CurrentUsage) / (1024.0 * 1024.0);
                    out.budgetVramMb = double(info.Budget) / (1024.0 * 1024.0);
                }
            }
            break;
        }
    }

    // Optional NVML total/used GPU VRAM (zero hard dependency; gracefully skipped on non-NVIDIA GPUs)
    HMODULE nvml = LoadLibraryW(L"nvml.dll");
    if (nvml) {
        using InitFn = int (*)();
        using ShutdownFn = int (*)();
        using GetHandleFn = int (*)(unsigned int, void**);
        struct NvmlMemInfo { unsigned long long total, free, used; };
        using GetMemFn = int (*)(void*, NvmlMemInfo*);
        auto initFn = reinterpret_cast<InitFn>(GetProcAddress(nvml, "nvmlInit_v2"));
        auto shutdownFn = reinterpret_cast<ShutdownFn>(GetProcAddress(nvml, "nvmlShutdown"));
        auto handleFn = reinterpret_cast<GetHandleFn>(GetProcAddress(nvml, "nvmlDeviceGetHandleByIndex_v2"));
        auto memFn = reinterpret_cast<GetMemFn>(GetProcAddress(nvml, "nvmlDeviceGetMemoryInfo"));
        if (initFn && shutdownFn && handleFn && memFn && initFn() == 0) {
            void* dev = nullptr;
            NvmlMemInfo mem{};
            if (handleFn(0, &dev) == 0 && memFn(dev, &mem) == 0) {
                out.nvmlUsedMb = double(mem.used) / (1024.0 * 1024.0);
                out.nvmlTotalMb = double(mem.total) / (1024.0 * 1024.0);
            }
            shutdownFn();
        }
        FreeLibrary(nvml);
    }
    return out;
}

std::string formatMemMb(double mb)
{
    char buf[64]{};
    if (mb >= 1024.0) std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%.0f MB", mb);
    return buf;
}

std::optional<std::filesystem::path> pickWavFile(HWND owner)
{
    std::wstring buffer(1024, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"WAV 音频 (*.wav)\0*.wav\0所有文件 (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = DWORD(buffer.size());
    ofn.lpstrTitle = L"导入游戏导出语音 (WAV)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return std::nullopt;
    return std::filesystem::path(buffer.c_str());
}

std::string hotkeyLabel(Hotkey hotkey)
{
    if (hotkey.empty()) return "未绑定";
    std::string label;
    if (hotkey.modifiers & MOD_CONTROL) label += "Ctrl + ";
    if (hotkey.modifiers & MOD_ALT) label += "Alt + ";
    if (hotkey.modifiers & MOD_SHIFT) label += "Shift + ";
    if (hotkey.key >= VK_F1 && hotkey.key <= VK_F12) return label + "F" + std::to_string(hotkey.key - VK_F1 + 1);
    if (hotkey.key == VK_SPACE) return label + "Space";
    return label + char(hotkey.key);
}

std::optional<Hotkey> pressedHotkey()
{
    const auto& io = ImGui::GetIO();
    const unsigned modifiers = (io.KeyCtrl ? MOD_CONTROL : 0) | (io.KeyAlt ? MOD_ALT : 0) |
        (io.KeyShift ? MOD_SHIFT : 0);
    for (int i = 0; i < 12; ++i)
        if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_F1 + i), false)) return Hotkey{unsigned(VK_F1 + i), modifiers};
    for (int i = 0; i < 26; ++i)
        if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_A + i), false)) return Hotkey{unsigned('A' + i), modifiers};
    for (int i = 0; i < 10; ++i)
        if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_0 + i), false) || ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_Keypad0 + i), false))
            return Hotkey{unsigned('0' + i), modifiers};
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) return Hotkey{VK_SPACE, modifiers};
    return std::nullopt;
}

Hotkey* shortcutTarget(DesktopSettings& settings, DesktopPlayback::Shortcut type)
{
    switch (type) {
    case DesktopPlayback::Shortcut::menu: return &settings.menu;
    case DesktopPlayback::Shortcut::voice: return &settings.voice;
    case DesktopPlayback::Shortcut::clickThrough: return &settings.clickThroughHotkey;
    case DesktopPlayback::Shortcut::none:
    default: return nullptr;
    }
}
} // namespace

bool DesktopPlayback::hasSettingsDiff() const
{
    const auto& draft = settingsDraft;
    const bool windowDiff =
        draft.frameRateLimit != settings.frameRateLimit ||
        std::abs(draft.avatarScale - settings.avatarScale) > 1e-4f ||
        draft.showFps != settings.showFps ||
        draft.avatarPerspective != settings.avatarPerspective ||
        draft.watermelonHelmet != settings.watermelonHelmet ||
        draft.agentEnabled != settings.agentEnabled ||
        draft.workspacePersonaMode != settings.workspacePersonaMode ||
        draft.fastVoiceCommands != settings.fastVoiceCommands ||
        draft.allowScreenCapture != settings.allowScreenCapture;
    const bool hotkeyDiff =
        draft.menu != settings.menu ||
        draft.voice != settings.voice ||
        draft.clickThroughHotkey != settings.clickThroughHotkey;
    const bool voiceDiff = speech && voiceDraftLoaded && voiceDraftDirty;
    return windowDiff || hotkeyDiff || voiceDiff;
}

void DesktopPlayback::applySettings()
{
    if (!hasSettingsDiff()) return;
    const auto& draft = settingsDraft;
    settingsError.clear();
    if (draft.frameRateLimit < DesktopSettings::minFrameRate || draft.frameRateLimit > DesktopSettings::maxFrameRate)
        settingsError = "帧率上限请输入 15–240 的整数。";
    else if ((!draft.menu.empty() && !draft.menu.valid()) ||
        (!draft.voice.empty() && !draft.voice.valid()) ||
        (!draft.clickThroughHotkey.empty() && !draft.clickThroughHotkey.valid()))
        settingsError = "请选择 F1–F12、字母、数字或空格（可加修饰键），或点击「删除绑定」。";
    else if ((!draft.menu.empty() && !draft.voice.empty() && draft.menu == draft.voice) ||
        (!draft.menu.empty() && !draft.clickThroughHotkey.empty() && draft.menu == draft.clickThroughHotkey) ||
        (!draft.voice.empty() && !draft.clickThroughHotkey.empty() && draft.voice == draft.clickThroughHotkey))
        settingsError = "快捷键之间不能重复。";
    else if (draft.menu != settings.menu || draft.voice != settings.voice ||
        draft.clickThroughHotkey != settings.clickThroughHotkey) {
        const bool menuAvailable = draft.menu.empty() ||
            RegisterHotKey(controls, menuHotkeyId, draft.menu.modifiers | MOD_NOREPEAT, draft.menu.key);
        const bool voiceAvailable = draft.voice.empty() ||
            RegisterHotKey(controls, voiceHotkeyId, draft.voice.modifiers | MOD_NOREPEAT, draft.voice.key);
        const bool clickThroughAvailable = draft.clickThroughHotkey.empty() ||
            RegisterHotKey(controls, clickThroughHotkeyId,
                draft.clickThroughHotkey.modifiers | MOD_NOREPEAT, draft.clickThroughHotkey.key);
        if (!draft.menu.empty() && menuAvailable) UnregisterHotKey(controls, menuHotkeyId);
        if (!draft.voice.empty() && voiceAvailable) UnregisterHotKey(controls, voiceHotkeyId);
        if (!draft.clickThroughHotkey.empty() && clickThroughAvailable) UnregisterHotKey(controls, clickThroughHotkeyId);
        if (!menuAvailable) settingsError = "这个菜单快捷键已被 Windows 或其他程序占用。";
        else if (!voiceAvailable) settingsError = "这个录音快捷键已被 Windows 或其他程序占用。";
        else if (!clickThroughAvailable) settingsError = "这个鼠标穿透快捷键已被 Windows 或其他程序占用。";
    }
    if (!settingsError.empty()) return;
    try {
        if (draft.frameRateLimit != settings.frameRateLimit || draft.avatarScale != settings.avatarScale ||
            draft.showFps != settings.showFps ||
            draft.avatarPerspective != settings.avatarPerspective ||
            draft.watermelonHelmet != settings.watermelonHelmet ||
            draft.agentEnabled != settings.agentEnabled ||
            draft.workspacePersonaMode != settings.workspacePersonaMode ||
            draft.fastVoiceCommands != settings.fastVoiceCommands ||
            draft.allowScreenCapture != settings.allowScreenCapture) {
            auto changed = settings;
            changed.frameRateLimit = draft.frameRateLimit;
            changed.avatarScale = draft.avatarScale;
            changed.showFps = draft.showFps;
            changed.avatarPerspective = draft.avatarPerspective;
            changed.watermelonHelmet = draft.watermelonHelmet;
            changed.agentEnabled = draft.agentEnabled;
            changed.workspacePersonaMode = draft.workspacePersonaMode;
            changed.fastVoiceCommands = draft.fastVoiceCommands;
            changed.allowScreenCapture = draft.allowScreenCapture;
            saveWindowSettings(character, profile, changed);
            const bool perspectiveChanged = settings.avatarPerspective != changed.avatarPerspective;
            const bool helmetChanged = settings.watermelonHelmet != changed.watermelonHelmet;
            const bool agentDisabled = settings.agentEnabled && !changed.agentEnabled;
            const bool agentReenabled = !settings.agentEnabled && changed.agentEnabled;
            settings = changed;
            if (perspectiveChanged) {
                renderer.setAvatarPerspective(settings.avatarPerspective);
                seatedReference.reset();
            }
            if (helmetChanged) {
                renderer.setWatermelonHelmet(settings.watermelonHelmet);
            }
            localServer.setScreenCaptureAllowed(settings.allowScreenCapture);
            agent.applySettings(settings.workspacePersonaMode, settings.fastVoiceCommands);
            if (agentDisabled) {
                agent.shutdown();
                agentTabPrepared = false;
            } else if (agentReenabled) {
                agentTabPrepared = false;
            }
            updateAgentControls(elapsed());
            hitRegionDirty = true;
            placeFpsOverlay();
        }
        if (draft.menu != settings.menu || draft.voice != settings.voice ||
            draft.clickThroughHotkey != settings.clickThroughHotkey) {
            auto changed = settings;
            changed.menu = draft.menu;
            changed.voice = draft.voice;
            changed.clickThroughHotkey = draft.clickThroughHotkey;
            saveHotkeys(profile, changed);
            settings = changed;
        }
        if (speech && voiceDraftLoaded && voiceDraftDirty) {
            speech->saveConfig(voiceDraft);
            voiceDraftDirty = false;
            voiceDraft.usingDefaults = false;
        }
        settingsDraft = settings;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Desktop settings: %s\n", e.what());
        settingsError = "无法保存设置，请检查配置目录。";
    }
}

void DesktopPlayback::showSettings(std::optional<SettingsTab> initialTab)
{
    if (initialTab) pendingSettingsTab = initialTab;
    if (settingsDialog) {
        if (settings.agentEnabled && initialTab && *initialTab == SettingsTab::agent) {
            agent.prepareActivityTab();
            agentTabPrepared = true;
        }
        settingsUi.show();
        agent.setSettingsOpen(true);
        return;
    }
    agentTabPrepared = false;
    if (settings.agentEnabled && initialTab && *initialTab == SettingsTab::agent) {
        agent.prepareActivityTab();
        agentTabPrepared = true;
    }
    const std::wstring title(character.settingsTitle);
    settingsUi.create(avatar, title.c_str(), {660, 620}, {540, 480});
    unregisterHotkeys();
    settingsDraft = settings;
    settingsError.clear();
    voiceStatus.clear();
    voiceSearch.clear();
    voiceOnlySelected = false;
    voiceDraftLoaded = false;
    voiceDraftDirty = false;
    if (speech) {
        try {
            voiceDraft = speech->inspectConfig();
            voiceDraftLoaded = true;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Voice config inspect: %s\n", e.what());
            voiceStatus = std::string("读取语音配置失败：") + e.what();
        }
    }
    shortcutCapture = Shortcut::none;
    settingsDialog = settingsUi.handle();
    agent.setSettingsOpen(true);
    settingsUi.show();
}

void DesktopPlayback::closeSettings()
{
    if (!settingsDialog) return;
    if (speech) speech->stopPreview();
    settingsUi.hide();
    settingsDialog = nullptr;
    agent.setSettingsOpen(false);
    registerHotkeys();
}

void DesktopPlayback::drawSettings()
{
    if (settingsUi.takeCloseRequest()) {
        closeSettings();
        return;
    }
    bool apply = false, cancel = false;
    settingsUi.draw([&] {
        const float scale = settingsUi.scale();
        const bool capturing = shortcutCapture != Shortcut::none;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            if (capturing) shortcutCapture = Shortcut::none;
            else if (!ImGui::GetIO().WantTextInput) cancel = true;
        } else if (capturing) {
            if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
                if (auto* target = shortcutTarget(settingsDraft, shortcutCapture)) *target = Hotkey::unbound();
                shortcutCapture = Shortcut::none;
                settingsError.clear();
            } else if (const auto key = pressedHotkey()) {
                if (auto* target = shortcutTarget(settingsDraft, shortcutCapture)) *target = *key;
                shortcutCapture = Shortcut::none;
                settingsError.clear();
            }
        }

        ImGui::PushFont(nullptr, 23);
        ImGui::TextUnformatted("设置");
        ImGui::PopFont();
        ImGui::Spacing();

        const auto requestedTab = std::exchange(pendingSettingsTab, std::nullopt);
        const auto tabFlags = [&](SettingsTab tab) -> ImGuiTabItemFlags {
            return (requestedTab && *requestedTab == tab) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        };

        if (ImGui::BeginTabBar("##settingsTabs")) {
            if (ImGui::BeginTabItem("常规与窗口", nullptr, tabFlags(SettingsTab::general))) {
                if (ImGui::BeginChild("##generalSettings", {0, -ImGui::GetFrameHeightWithSpacing()},
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                    ImGui::SetNextItemWidth(173 * scale);
                    int percent = int(std::lround(settingsDraft.avatarScale * 100));
                    if (ImGui::SliderInt("人物缩放", &percent, int(DesktopSettings::minAvatarScale * 100),
                            int(std::lround(DesktopSettings::maxAvatarScale * 100)), "%d%%", ImGuiSliderFlags_AlwaysClamp))
                        settingsDraft.avatarScale = percent / 100.f;
                    ImGui::TextDisabled("固定窗口 %d × %d", avatarClientSize.width, avatarClientSize.height);
                    ImGui::Spacing();
                    ImGui::Checkbox("透视镜头（关闭则切为正交）", &settingsDraft.avatarPerspective);
                    ImGui::Checkbox("佩戴西瓜头盔", &settingsDraft.watermelonHelmet);
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextUnformatted("帧率上限");
                    ImGui::SetNextItemWidth(130 * scale);
                    ImGui::InputInt("FPS", &settingsDraft.frameRateLimit);
                    ImGui::SameLine();
                    ImGui::TextDisabled("15–240");
                    ImGui::Checkbox("显示帧率", &settingsDraft.showFps);

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextUnformatted("快捷键");
                    const auto shortcut = [&](const char* label, Shortcut type, Hotkey& binding) {
                        ImGui::PushID(label);
                        const auto caption = (shortcutCapture == type ? std::string("请按组合键…") : hotkeyLabel(binding)) +
                            "###bind";
                        if (ImGui::Button(caption.c_str(), {173 * scale, 0})) shortcutCapture = type;
                        ImGui::SameLine();
                        ImGui::BeginDisabled(binding.empty());
                        if (ImGui::Button("删除绑定")) {
                            binding = Hotkey::unbound();
                            if (shortcutCapture == type) shortcutCapture = Shortcut::none;
                            settingsError.clear();
                        }
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        ImGui::TextUnformatted(label);
                        ImGui::PopID();
                    };
                    shortcut("打开桌宠菜单", Shortcut::menu, settingsDraft.menu);
                    shortcut("打开语音聊天或暂停麦克风", Shortcut::voice, settingsDraft.voice);
                    shortcut("切换鼠标穿透（锁定/解锁操作）", Shortcut::clickThrough, settingsDraft.clickThroughHotkey);
                    if (shortcutCapture != Shortcut::none) ImGui::TextDisabled("按组合键录入 · Backspace/Delete 清除 · Esc 取消");
                    if (!settingsError.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.98f, .65f, .75f, 1));
                        ImGui::TextWrapped("%s", settingsError.c_str());
                        ImGui::PopStyleColor();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("事件语音", nullptr, tabFlags(SettingsTab::voice))) {
                if (ImGui::BeginChild("##voiceSettings", {0, -ImGui::GetFrameHeightWithSpacing()},
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                    if (!speech || !voiceDraftLoaded) {
                        ImGui::TextDisabled("当前未加载事件语音库。请确认 Voices 目录与默认语音包已安装。");
                    } else {
                        if (ImGui::Checkbox("启用游戏事件语音", &voiceDraft.enabled)) voiceDraftDirty = true;
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%zu 条语音 · %s)", voiceDraft.catalog.size(),
                            voiceDraft.usingDefaults ? "默认配置" : "自定义配置");

                        ImGui::SetNextItemWidth(120 * scale);
                        int idleCd = int(std::lround(voiceDraft.idleCooldownSeconds));
                        if (ImGui::InputInt("待机共享冷却 (秒)", &idleCd)) {
                            voiceDraft.idleCooldownSeconds = std::clamp(idleCd, 0, 3600);
                            voiceDraftDirty = true;
                        }

                        if (ImGui::Button("导入 WAV…")) {
                            if (const auto src = pickWavFile(settingsUi.handle())) {
                                try {
                                    auto entry = speech->importCustomWav(*src, {});
                                    std::string uniqueId = entry.id;
                                    int n = 2;
                                    auto idExists = [&](const std::string& candidate) {
                                        return std::any_of(voiceDraft.catalog.begin(), voiceDraft.catalog.end(),
                                            [&](const auto& e) { return e.id == candidate; });
                                    };
                                    while (idExists(uniqueId)) uniqueId = entry.id + "_" + std::to_string(n++);
                                    entry.id = uniqueId;
                                    voiceDraft.catalog.insert(voiceDraft.catalog.begin(), entry);
                                    auto& pool = voiceDraft.triggers[std::size_t(voiceTriggerIndex)].voices;
                                    pool.push_back(entry.id);
                                    voiceDraftDirty = true;
                                    voiceStatus = "已导入 " + entry.file + " 并加入当前触发池，点「应用」保存。";
                                } catch (const std::exception& e) {
                                    voiceStatus = std::string("导入 WAV 失败：") + e.what();
                                }
                            }
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("打开语音目录")) {
                            std::error_code ec;
                            const auto targetDir = !voiceDraft.userVoicesDir.empty() ? voiceDraft.userVoicesDir : voiceDraft.libraryDir;
                            if (!targetDir.empty()) {
                                if (!std::filesystem::exists(targetDir, ec)) {
                                    std::filesystem::create_directories(targetDir, ec);
                                    if (!voiceDraft.usingDefaults || !voiceDraft.catalog.empty()) {
                                        try { speech->saveConfig(voiceDraft); voiceDraft.usingDefaults = false; } catch (...) {}
                                    }
                                }
                                ShellExecuteW(settingsUi.handle(), L"open", targetDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                            }
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("恢复默认配置")) {
                            try {
                                voiceDraft = speech->resetToDefaults();
                                voiceDraftDirty = false;
                                voiceStatus = "已恢复默认 52 条游戏语音与触发配置。";
                            } catch (const std::exception& e) {
                                voiceStatus = std::string("恢复默认失败：") + e.what();
                            }
                        }

                        if (!voiceStatus.empty()) {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.98f, .65f, .75f, 1));
                            ImGui::TextWrapped("%s", voiceStatus.c_str());
                            ImGui::PopStyleColor();
                        }

                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();

                        voiceTriggerIndex = std::clamp(voiceTriggerIndex, 0, int(triggerLabels.size()) - 1);
                        auto& activeTrig = voiceDraft.triggers[std::size_t(voiceTriggerIndex)];
                        const std::string comboPreview = std::string(triggerLabels[std::size_t(voiceTriggerIndex)]) +
                            "  [" + std::to_string(activeTrig.voices.size()) + " 条]";
                        ImGui::SetNextItemWidth(280 * scale);
                        if (ImGui::BeginCombo("触发事件", comboPreview.c_str())) {
                            for (int i = 0; i < int(triggerLabels.size()); ++i) {
                                const std::string itemLabel = std::string(triggerLabels[std::size_t(i)]) +
                                    "  [" + std::to_string(voiceDraft.triggers[std::size_t(i)].voices.size()) + " 条]";
                                if (ImGui::Selectable(itemLabel.c_str(), voiceTriggerIndex == i))
                                    voiceTriggerIndex = i;
                            }
                            ImGui::EndCombo();
                        }

                        if (ImGui::Checkbox("启用此触发", &activeTrig.enabled)) voiceDraftDirty = true;
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(92 * scale);
                        int trigCd = int(std::lround(activeTrig.cooldownSeconds));
                        if (ImGui::InputInt("冷却(秒)", &trigCd)) {
                            activeTrig.cooldownSeconds = std::clamp(trigCd, 0, 3600);
                            voiceDraftDirty = true;
                        }
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(115 * scale);
                        int chancePct = int(std::lround(activeTrig.chance * 100.0));
                        if (ImGui::SliderInt("概率", &chancePct, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                            activeTrig.chance = chancePct / 100.0;
                            voiceDraftDirty = true;
                        }

                        ImGui::Spacing();
                        const float onlyW = 92 * scale;
                        ImGui::SetNextItemWidth(-onlyW - ImGui::GetStyle().ItemSpacing.x);
                        ImGui::InputTextWithHint("##voiceSearch", "搜索台词或语音 ID…", &voiceSearch);
                        ImGui::SameLine();
                        ImGui::Checkbox("仅看已选", &voiceOnlySelected);

                        const float voiceListH = std::max(ImGui::GetContentRegionAvail().y, 220.f * scale);
                        if (ImGui::BeginChild("##voicePoolList", {0, voiceListH},
                                ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                                ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                            for (std::size_t i = 0; i < voiceDraft.catalog.size(); ++i) {
                                const auto& entry = voiceDraft.catalog[i];
                                auto it = std::find(activeTrig.voices.begin(), activeTrig.voices.end(), entry.id);
                                bool selected = it != activeTrig.voices.end();
                                if (voiceOnlySelected && !selected) continue;
                                if (!containsCI(entry.text, voiceSearch) && !containsCI(entry.id, voiceSearch) &&
                                    !containsCI(entry.file, voiceSearch)) continue;

                                ImGui::PushID(int(i));
                                if (ImGui::Checkbox("##use", &selected)) {
                                    if (selected && it == activeTrig.voices.end()) activeTrig.voices.push_back(entry.id);
                                    else if (!selected && it != activeTrig.voices.end()) activeTrig.voices.erase(it);
                                    voiceDraftDirty = true;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton("试听")) {
                                    if (!speech->previewVoice(entry.id, entry.file))
                                        voiceStatus = "无法播放语音：" + entry.file;
                                    else
                                        voiceStatus.clear();
                                }
                                ImGui::SameLine();
                                const std::string line = (!entry.text.empty() ? entry.text : entry.id) +
                                    "  (" + entry.id + ")";
                                ImGui::TextWrapped("%s", line.c_str());
                                ImGui::PopID();
                            }
                        }
                        ImGui::EndChild();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            const std::string agentTabLabel = (settings.agentEnabled && agent.hasPendingAttention())
                ? "● Agent###agentTab"
                : "Agent###agentTab";
            if (ImGui::BeginTabItem(agentTabLabel.c_str(), nullptr, tabFlags(SettingsTab::agent))) {
                if (settings.agentEnabled && !agentTabPrepared) {
                    agent.prepareActivityTab();
                    agentTabPrepared = true;
                }
                if (ImGui::BeginChild("##agentTabChild", {0, -ImGui::GetFrameHeightWithSpacing()},
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                    ImGui::Checkbox("启用 Agent 交互（显示底部胶囊）", &settingsDraft.agentEnabled);
                    if (!settingsDraft.agentEnabled) {
                        ImGui::TextDisabled("关闭后将隐藏底部胶囊并停止后台 Agent 进程，适合未安装 Agent 的纯 3D 桌宠模式（点「应用」生效）。");
                    }
                    ImGui::Separator();
                    ImGui::Spacing();

                    if (!settings.agentEnabled) {
                        if (settingsDraft.agentEnabled) {
                            ImGui::TextDisabled("点击右下角「应用」后启用 Agent 对话、语音、任务与长期记忆功能。");
                        } else {
                            ImGui::TextDisabled("当前处于纯桌宠模式。勾选上方「启用 Agent 交互」并点「应用」即可使用对话、语音、任务与长期记忆功能。");
                        }
                    } else {
                        ImGui::BeginDisabled(!settingsDraft.agentEnabled);
                        if (ImGui::BeginTabBar("##agentSubTabs")) {
                            if (ImGui::BeginTabItem("会话与配置")) {
                                ImGui::Spacing();
                                int personaIdx = personaModeIndex(settingsDraft.workspacePersonaMode);
                                ImGui::SetNextItemWidth(175 * scale);
                                if (ImGui::Combo("工作人设", &personaIdx, personaModeLabels.data(), int(personaModeLabels.size()))) {
                                    settingsDraft.workspacePersonaMode = personaModeIds[std::size_t(personaIdx)];
                                }
                                ImGui::SameLine();
                                {
                                    static constexpr std::array<const char*, 2> voiceSendLabels{
                                        "直接发送",
                                        "手动修改后发送",
                                    };
                                    int sendIdx = agent.voiceManualMode() ? 1 : 0;
                                    ImGui::SetNextItemWidth(155 * scale);
                                    if (ImGui::Combo("语音发送", &sendIdx, voiceSendLabels.data(), int(voiceSendLabels.size()))) {
                                        agent.setVoiceManualMode(sendIdx == 1);
                                    }
                                }
                                ImGui::Checkbox("语音短口令直通（坐下/换装即时响应）", &settingsDraft.fastVoiceCommands);
                                ImGui::SameLine();
                                ImGui::Checkbox("允许 Agent 截屏看屏幕", &settingsDraft.allowScreenCapture);
                                agent.drawSttQualityControls(scale);
                                ImGui::Separator();
                                ImGui::Spacing();
                                agent.drawActivityTab(scale);
                                ImGui::EndTabItem();
                            }
                            if (ImGui::BeginTabItem("后端配置")) {
                                ImGui::Spacing();
                                agent.drawBackendsTab(scale);
                                ImGui::EndTabItem();
                            }
                            if (ImGui::BeginTabItem("长期记忆")) {
                                ImGui::Spacing();
                                agent.drawMemoryTab(scale);
                                ImGui::EndTabItem();
                            }
                            ImGui::EndTabBar();
                        }
                        ImGui::EndDisabled();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("性能监控", nullptr, tabFlags(SettingsTab::profile))) {
                if (ImGui::BeginChild("##profilePane", {0, -ImGui::GetFrameHeightWithSpacing()},
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                    ImGui::Spacing();
                    static auto lastSampleAt = Clock::time_point{};
                    static double cachedMainRamMb = 0.0;
                    static GpuPerfMetrics cachedGpu{};
                    static JobTreeMemory cachedSttMem{};
                    static JobTreeMemory cachedTtsMem{};
                    static JobTreeMemory cachedHostMem{};
                    static std::array<float, 60> fpsHistory{};
                    static int fpsHistoryOffset = 0;

                    const auto perf = agent.perfSnapshot();
                    const auto nowSample = Clock::now();
                    if (lastSampleAt == Clock::time_point{} ||
                        std::chrono::duration<double>(nowSample - lastSampleAt).count() >= 0.5) {
                        lastSampleAt = nowSample;
                        cachedMainRamMb = processWorkingSetMb(GetCurrentProcess());
                        cachedGpu = queryGpuPerfMetrics(factory);
                        cachedSttMem = jobTreeMemory(perf.sttJobHandle);
                        cachedTtsMem = jobTreeMemory(perf.ttsJobHandle);
                        cachedHostMem = jobTreeMemory(perf.hostJobHandle);
                        if (measuredFps > 0.0) {
                            fpsHistory[std::size_t(fpsHistoryOffset)] = float(measuredFps);
                            fpsHistoryOffset = (fpsHistoryOffset + 1) % int(fpsHistory.size());
                        }
                    }

                    // 1. 3D Rendering & Main Process
                    ImGui::TextUnformatted("3D 渲染与桌宠本体");
                    if (ImGui::BeginChild("##perfRenderCard", {0, 160 * scale},
                            ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
                        if (ImGui::BeginTable("##perfRenderTbl", 2, ImGuiTableFlags_SizingStretchProp)) {
                            ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 130 * scale);
                            ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);

                            auto row = [](const char* k, const std::string& v) {
                                ImGui::TableNextRow();
                                ImGui::TableNextColumn();
                                ImGui::TextDisabled("%s", k);
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(v.c_str());
                            };

                            if (!cachedGpu.adapterName.empty()) row("图形设备", cachedGpu.adapterName);
                            char fpsBuf[128]{};
                            if (measuredFps > 0.0) {
                                std::snprintf(fpsBuf, sizeof(fpsBuf), "%.1f FPS（%.1f ms / 上限 %d FPS）",
                                    measuredFps, avgFrameMs, settings.frameRateLimit);
                            } else {
                                std::snprintf(fpsBuf, sizeof(fpsBuf), "采样中…（上限 %d FPS）", settings.frameRateLimit);
                            }
                            row("实时帧率", fpsBuf);

                            char viewBuf[160]{};
                            std::snprintf(viewBuf, sizeof(viewBuf), "%s · %s · %dx%d · %.0f%%",
                                std::string(character.outfit(outfit).displayNameUtf8).c_str(),
                                settings.avatarPerspective ? "透视" : "正交",
                                image.width, image.height, settings.avatarScale * 100.f);
                            row("渲染状态", viewBuf);

                            std::string memLine = "内存 " + formatMemMb(cachedMainRamMb) +
                                "  ·  本体 D3D12 显存 " + formatMemMb(cachedGpu.processVramMb);
                            if (cachedGpu.nvmlTotalMb > 0.0) {
                                memLine += "  ·  整卡显存 " + formatMemMb(cachedGpu.nvmlUsedMb) +
                                    " / " + formatMemMb(cachedGpu.nvmlTotalMb);
                            } else if (cachedGpu.dedicatedTotalMb > 0.0) {
                                memLine += "  ·  显卡总额 " + formatMemMb(cachedGpu.dedicatedTotalMb);
                            }
                            row("内存与显存", memLine);
                            ImGui::EndTable();
                        }
                        ImGui::Spacing();
                        ImGui::PlotLines("##fpsPlot", fpsHistory.data(), int(fpsHistory.size()), fpsHistoryOffset,
                            "FPS 曲线 (近 30 秒)", 0.f, float(std::max(settings.frameRateLimit, 30)) * 1.15f,
                            {-1.f, 34 * scale});
                    }
                    ImGui::EndChild();
                    ImGui::Spacing();

                    // 2. Unified Voice Models (STT & TTS side by side)
                    ImGui::TextUnformatted("语音模型（STT 转写 · TTS 朗读）");
                    if (ImGui::BeginTable("##perfVoiceModels", 2, ImGuiTableFlags_SizingStretchSame)) {
                        ImGui::TableNextRow();

                        // Left: STT (faster-whisper)
                        ImGui::TableNextColumn();
                        if (ImGui::BeginChild("##perfSttCard", {0, 146 * scale},
                                ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
                            const auto& stt = perf.stt;
                            ImVec4 dotCol{0.55f, 0.58f, 0.66f, 1.f};
                            std::string stateLabel = "未加载（不占显存）";
                            if (stt.state == SttRuntimeInfo::State::loading) {
                                dotCol = {0.96f, 0.76f, 0.28f, 1.f};
                                stateLabel = stt.statusText.empty() ? "正在加载/下载…" : stt.statusText;
                            } else if (stt.state == SttRuntimeInfo::State::ready) {
                                dotCol = {0.26f, 0.84f, 0.54f, 1.f};
                                stateLabel = "已预热";
                            } else if (stt.state == SttRuntimeInfo::State::error) {
                                dotCol = {0.94f, 0.36f, 0.42f, 1.f};
                                stateLabel = "加载失败";
                            }

                            ImGui::TextUnformatted("STT · 语音转写");
                            ImGui::SameLine();
                            if (stt.state == SttRuntimeInfo::State::loading) {
                                if (ImGui::SmallButton("取消##perfStt")) agent.unloadStt();
                            } else if (stt.state == SttRuntimeInfo::State::ready) {
                                if (ImGui::SmallButton("释放显存##perfStt")) agent.unloadStt();
                            } else {
                                if (ImGui::SmallButton("立即预热##perfStt")) agent.warmupStt();
                            }

                            ImGui::TextColored(dotCol, "●");
                            ImGui::SameLine();
                            ImGui::TextWrapped("%s", stateLabel.c_str());

                            if (stt.state == SttRuntimeInfo::State::ready) {
                                ImGui::TextDisabled("模型：%s · %s/%s · beam=%d",
                                    stt.model.c_str(), stt.device.c_str(), stt.computeType.c_str(), stt.beamSize);
                                const double treeRam = cachedSttMem.ramMb > 0.0 ? cachedSttMem.ramMb : stt.ramMb;
                                if (stt.vramMb > 0.0) {
                                    ImGui::TextDisabled("显存：~%s  ·  内存：%s",
                                        formatMemMb(stt.vramMb).c_str(), formatMemMb(treeRam).c_str());
                                } else {
                                    ImGui::TextDisabled("显存：0 MB (CPU)  ·  内存：%s", formatMemMb(treeRam).c_str());
                                }
                                if (stt.lastTranscribeSeconds > 0.0) {
                                    ImGui::TextDisabled("耗时：加载 %.2fs · 最近 %.2fs",
                                        stt.loadSeconds, stt.lastTranscribeSeconds);
                                } else {
                                    ImGui::TextDisabled("耗时：加载 %.2fs · 尚未转写", stt.loadSeconds);
                                }
                            } else {
                                ImGui::TextDisabled("配置：%s · %s · beam=%d",
                                    perf.configuredSttModel.c_str(), perf.configuredSttDevice.c_str(),
                                    perf.configuredSttBeam);
                                if (stt.state == SttRuntimeInfo::State::error && !stt.statusText.empty()) {
                                    ImGui::TextWrapped("%s", stt.statusText.c_str());
                                } else {
                                    ImGui::TextDisabled("占用：%s", cachedSttMem.processCount > 0
                                        ? ("加载中 · 内存 " + formatMemMb(cachedSttMem.ramMb)).c_str()
                                        : "0 MB（未启动 Worker）");
                                }
                            }
                        }
                        ImGui::EndChild();

                        // Right: TTS (GPT-SoVITS)
                        ImGui::TableNextColumn();
                        if (ImGui::BeginChild("##perfTtsCard", {0, 146 * scale},
                                ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
                            const auto& tts = perf.tts;
                            ImVec4 dotCol{0.55f, 0.58f, 0.66f, 1.f};
                            std::string stateLabel = "未加载（不占显存）";
                            if (tts.state == TtsRuntimeInfo::State::loading) {
                                dotCol = {0.96f, 0.76f, 0.28f, 1.f};
                                stateLabel = tts.statusText.empty() ? "正在加载模型…" : tts.statusText;
                            } else if (tts.state == TtsRuntimeInfo::State::ready) {
                                dotCol = {0.26f, 0.84f, 0.54f, 1.f};
                                stateLabel = perf.ttsBusy ? "正在合成语音…" : "已预热";
                            } else if (tts.state == TtsRuntimeInfo::State::error) {
                                dotCol = {0.94f, 0.36f, 0.42f, 1.f};
                                stateLabel = "加载失败";
                            }

                            ImGui::TextUnformatted("TTS · 情绪朗读");
                            ImGui::SameLine();
                            if (tts.state == TtsRuntimeInfo::State::loading) {
                                if (ImGui::SmallButton("取消##perfTts")) agent.unloadTts();
                            } else if (tts.state == TtsRuntimeInfo::State::ready) {
                                if (ImGui::SmallButton("释放显存##perfTts")) agent.unloadTts();
                            } else {
                                if (ImGui::SmallButton("立即预热##perfTts")) agent.warmupTts();
                            }

                            ImGui::TextColored(dotCol, "●");
                            ImGui::SameLine();
                            ImGui::TextWrapped("%s", stateLabel.c_str());

                            if (tts.state == TtsRuntimeInfo::State::ready) {
                                ImGui::TextDisabled("后端：%s · %s",
                                    tts.backend.empty() ? "gpt_sovits" : tts.backend.c_str(),
                                    tts.device.empty() ? "cuda" : tts.device.c_str());
                                const double treeRam = cachedTtsMem.ramMb > 0.0 ? cachedTtsMem.ramMb : tts.ramMb;
                                if (tts.vramMb > 0.0) {
                                    ImGui::TextDisabled("显存：%s  ·  内存：%s",
                                        formatMemMb(tts.vramMb).c_str(), formatMemMb(treeRam).c_str());
                                } else {
                                    ImGui::TextDisabled("显存：0 MB (CPU)  ·  内存：%s", formatMemMb(treeRam).c_str());
                                }
                                const double lastSec = tts.lastSynthesizeSeconds > 0.0
                                    ? tts.lastSynthesizeSeconds : perf.lastTtsSeconds;
                                if (lastSec > 0.0) {
                                    ImGui::TextDisabled("耗时：预热 %.2fs · 最近 %.2fs",
                                        tts.loadSeconds, lastSec);
                                } else {
                                    ImGui::TextDisabled("耗时：预热 %.2fs · 尚未朗读", tts.loadSeconds);
                                }
                            } else {
                                ImGui::TextDisabled("后端：GPT-SoVITS（5 档情绪）");
                                if (tts.state == TtsRuntimeInfo::State::error && !tts.statusText.empty()) {
                                    ImGui::TextWrapped("%s", tts.statusText.c_str());
                                } else {
                                    ImGui::TextDisabled("占用：%s", cachedTtsMem.processCount > 0
                                        ? ("加载中 · 内存 " + formatMemMb(cachedTtsMem.ramMb)).c_str()
                                        : "0 MB（未启动 Worker）");
                                }
                            }
                        }
                        ImGui::EndChild();

                        ImGui::EndTable();
                    }
                    ImGui::Spacing();

                    // 3. Agent Host & Local Server
                    ImGui::TextUnformatted("Agent 宿主与本地服务");
                    const float svcCardH = std::max(ImGui::GetContentRegionAvail().y, 88.f * scale);
                    if (ImGui::BeginChild("##perfServicesCard", {0, svcCardH},
                            ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
                        if (ImGui::BeginTable("##perfSvcTbl", 2, ImGuiTableFlags_SizingStretchProp)) {
                            ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 130 * scale);
                            ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
                            auto row = [](const char* k, const std::string& v) {
                                ImGui::TableNextRow();
                                ImGui::TableNextColumn();
                                ImGui::TextDisabled("%s", k);
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(v.c_str());
                            };
                            std::string hostLine = !perf.hostRunning
                                ? "未启动"
                                : ("运行中（" + std::to_string(cachedHostMem.processCount) +
                                   " 个子进程） ·  进程树内存 " + formatMemMb(cachedHostMem.ramMb));
                            row("Agent 宿主", hostLine);

                            char agBuf[160]{};
                            std::snprintf(agBuf, sizeof(agBuf), "当前后端 %s  ·  活跃 %zu / 历史 %zu  ·  LocalServer :%u",
                                perf.activeBackendLabel.c_str(), perf.activeSessions, perf.totalSessions,
                                unsigned(perf.localServerPort));
                            row("会话与服务", agBuf);
                            ImGui::EndTable();
                        }
                    }
                    ImGui::EndChild();
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("版本信息", nullptr, tabFlags(SettingsTab::about))) {
                drawAbout();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        const bool dirty = hasSettingsDiff();
        ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - 156 * scale - ImGui::GetStyle().ItemSpacing.x);
        cancel |= ImGui::Button(dirty ? "取消" : "关闭", {72 * scale, 0});
        ImGui::SameLine();
        ImGui::BeginDisabled(shortcutCapture != Shortcut::none || !dirty);
        apply = primaryButton("应用", 84 * scale);
        ImGui::EndDisabled();
    });
    if (cancel) closeSettings();
    else if (apply) applySettings();
}

} // namespace zzz
