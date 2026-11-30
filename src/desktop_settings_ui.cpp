#include "desktop_internal.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string_view>

namespace zzz {
namespace {
constexpr std::array<const char*, 2> agentProviderIds{"dsh", "codex"};
constexpr std::array<const char*, 2> agentProviderLabels{"DeepSeek (dsh)", "Codex (GPT)"};

constexpr std::array<const char*, 7> triggerLabels{
    "摸头 (head)",
    "拎起 (drag)",
    "放下 (place)",
    "待机 · 常规 (idle.campus)",
    "待机 · 放松 (idle.relaxed)",
    "待机 · 思考 (idle.thinking)",
    "待机 · 好奇 (idle.curious)",
};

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
} // namespace

void DesktopPlayback::applySettings()
{
    const auto& draft = settingsDraft;
    settingsError.clear();
    if (draft.frameRateLimit < DesktopSettings::minFrameRate || draft.frameRateLimit > DesktopSettings::maxFrameRate)
        settingsError = "帧率上限请输入 15–240 的整数。";
    else if (!draft.menu.valid() || !draft.voice.valid()) settingsError = "请选择 F1–F12、字母、数字或空格，可加修饰键。";
    else if (draft.menu == draft.voice) settingsError = "菜单与录音快捷键必须不同。";
    else if (draft.menu != settings.menu || draft.voice != settings.voice) {
        const bool menuAvailable = RegisterHotKey(controls, menuHotkeyId, draft.menu.modifiers | MOD_NOREPEAT, draft.menu.key);
        const bool voiceAvailable = RegisterHotKey(controls, voiceHotkeyId, draft.voice.modifiers | MOD_NOREPEAT, draft.voice.key);
        if (menuAvailable) UnregisterHotKey(controls, menuHotkeyId);
        if (voiceAvailable) UnregisterHotKey(controls, voiceHotkeyId);
        if (!menuAvailable) settingsError = "这个菜单快捷键已被 Windows 或其他程序占用。";
        else if (!voiceAvailable) settingsError = "这个录音快捷键已被 Windows 或其他程序占用。";
    }
    else if (chat && providerDraft.modelFor(providerDraft.provider).empty())
        settingsError = "请为当前 AI Agent 后端选择或输入模型 ID。";
    if (!settingsError.empty()) return;
    try {
        if (draft.frameRateLimit != settings.frameRateLimit || draft.avatarScale != settings.avatarScale ||
            draft.classroomCameraDistance != settings.classroomCameraDistance ||
            draft.showFps != settings.showFps || draft.classroomBackground != settings.classroomBackground ||
            draft.avatarPerspective != settings.avatarPerspective ||
            draft.chatEnabled != settings.chatEnabled ||
            draft.voiceInputEnabled != settings.voiceInputEnabled ||
            draft.voiceReplyEnabled != settings.voiceReplyEnabled) {
            const bool wasReplyActive = voiceReplyActive();
            auto changed = settings;
            changed.frameRateLimit = draft.frameRateLimit;
            changed.avatarScale = draft.avatarScale;
            changed.classroomCameraDistance = draft.classroomCameraDistance;
            changed.showFps = draft.showFps;
            changed.classroomBackground = draft.classroomBackground;
            changed.avatarPerspective = draft.avatarPerspective;
            changed.chatEnabled = draft.chatEnabled;
            changed.voiceInputEnabled = draft.voiceInputEnabled;
            changed.voiceReplyEnabled = draft.voiceReplyEnabled;
            saveWindowSettings(character, profile, changed);
            const bool perspectiveChanged = settings.avatarPerspective != changed.avatarPerspective;
            settings = changed;
            renderer.setClassroomCameraDistance(settings.classroomCameraDistance);
            if (perspectiveChanged) {
                renderer.setAvatarPerspective(settings.avatarPerspective);
                seatedReference.reset();
            }
            if (chat) {
                chat->setVoiceFeatures(voiceInputActive(), voiceReplyActive());
                if (!settings.chatEnabled) chat->shutdown();
                else if (!wasReplyActive && voiceReplyActive()) chat->warmSpeech();
            }
            hitRegionDirty = true;
            placeFpsOverlay();
        }
        if (draft.menu != settings.menu || draft.voice != settings.voice) {
            auto changed = settings;
            changed.menu = draft.menu;
            changed.voice = draft.voice;
            saveHotkeys(profile, changed);
            settings = changed;
        }
        if (chat && providerDraft != providerSaved) {
            saveChatProviderSettings(profile, providerDraft);
            providerSaved = providerDraft;
            chat->syncProviderSettings(providerDraft);
        }
        if (speech && voiceDraftLoaded && voiceDraftDirty) {
            speech->saveConfig(voiceDraft);
            voiceDraftDirty = false;
            voiceDraft.usingDefaults = false;
        }
        closeSettings();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Desktop settings: %s\n", e.what());
        settingsError = "无法保存设置，请检查配置目录。";
    }
}

void DesktopPlayback::showSettings()
{
    if (settingsDialog) {
        settingsUi.show();
        return;
    }
    const std::wstring title(character.settingsTitle);
    settingsUi.create(avatar, title.c_str(), {560, 680}, {480, 540},
        chat ? chat->destination() : std::nullopt);
    if (chat) chat->cancelMicrophone();
    unregisterHotkeys();
    settingsDraft = settings;
    if (chat) {
        dshModelCatalog = availableAgentModels("dsh");
        codexModelCatalog = availableAgentModels("codex");
        providerSaved = loadChatProviderSettings(profile);
        providerDraft = providerSaved;
        const auto& catalog = providerDraft.provider == "codex" ? codexModelCatalog : dshModelCatalog;
        const auto& curModel = providerDraft.modelFor(providerDraft.provider);
        providerCustomModel = std::none_of(catalog.begin(), catalog.end(),
            [&](const auto& m) { return m.id == curModel; });
    }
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
    settingsUi.show();
}

void DesktopPlayback::closeSettings()
{
    if (!settingsDialog) return;
    if (speech) speech->stopPreview();
    settingsUi.hide();
    settingsDialog = nullptr;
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
            if (const auto key = pressedHotkey()) {
                (shortcutCapture == Shortcut::menu ? settingsDraft.menu : settingsDraft.voice) = *key;
                shortcutCapture = Shortcut::none;
                settingsError.clear();
            }
        }

        ImGui::PushFont(nullptr, 23);
        ImGui::TextUnformatted("设置");
        ImGui::PopFont();
        ImGui::Spacing();

        if (ImGui::BeginTabBar("##settingsTabs")) {
            if (ImGui::BeginTabItem("常规与窗口")) {
                if (ImGui::BeginChild("##generalSettings", {0, -ImGui::GetFrameHeightWithSpacing()},
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
                    ImGui::SetNextItemWidth(173 * scale);
                    int percent = int(std::lround(settingsDraft.avatarScale * 100));
                    if (ImGui::SliderInt("人物缩放", &percent, int(DesktopSettings::minAvatarScale * 100),
                            int(std::lround(DesktopSettings::maxAvatarScale * 100)), "%d%%", ImGuiSliderFlags_AlwaysClamp))
                        settingsDraft.avatarScale = percent / 100.f;
                    ImGui::TextDisabled("固定窗口 %d × %d", avatarClientSize.width, avatarClientSize.height);
                    if (canClassroom()) {
                        ImGui::Spacing();
                        ImGui::Checkbox("教室背景（圆形模糊渐隐）", &settingsDraft.classroomBackground);
                        ImGui::SetNextItemWidth(173 * scale);
                        int distPercent = int(std::lround(settingsDraft.classroomCameraDistance * 100));
                        if (ImGui::SliderInt("教室镜头距离", &distPercent,
                                int(std::lround(DesktopSettings::minClassroomCameraDistance * 100)),
                                int(std::lround(DesktopSettings::maxClassroomCameraDistance * 100)),
                                "%d%%", ImGuiSliderFlags_AlwaysClamp))
                            settingsDraft.classroomCameraDistance = distPercent / 100.f;
                        const std::string distanceHint = "越小离" + std::string(character.displayNameUtf8) + "越近，默认 78%";
                        ImGui::TextDisabled("%s", distanceHint.c_str());
                    }
                    ImGui::Spacing();
                    ImGui::Checkbox("透明模式透视镜头（关闭则切为正交）", &settingsDraft.avatarPerspective);
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextUnformatted("帧率上限");
                    ImGui::SetNextItemWidth(130 * scale);
                    ImGui::InputInt("FPS", &settingsDraft.frameRateLimit);
                    ImGui::SameLine();
                    ImGui::TextDisabled("15–240");
                    ImGui::Checkbox("显示帧率", &settingsDraft.showFps);
                    if (chat) {
                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();
                        ImGui::TextUnformatted("聊天与语音（通过 dsh / Codex Agent 接入）");
                        ImGui::Checkbox("聊天功能", &settingsDraft.chatEnabled);
                        ImGui::Indent(20 * scale);
                        ImGui::BeginDisabled(!settingsDraft.chatEnabled);
                        ImGui::Checkbox("语音输入（麦克风转写）", &settingsDraft.voiceInputEnabled);
                        const std::string replyLabel = std::string(character.displayNameUtf8) + "语音回复（TTS 朗读）";
                        ImGui::Checkbox(replyLabel.c_str(), &settingsDraft.voiceReplyEnabled);
                        ImGui::EndDisabled();
                        ImGui::Unindent(20 * scale);

                        ImGui::Spacing();
                        int providerIdx = providerDraft.provider == "codex" ? 1 : 0;
                        ImGui::SetNextItemWidth(250 * scale);
                        if (ImGui::Combo("AI Agent 后端", &providerIdx, agentProviderLabels.data(), int(agentProviderLabels.size()))) {
                            providerDraft.provider = agentProviderIds.at(std::size_t(providerIdx));
                            const auto& cat = providerDraft.provider == "codex" ? codexModelCatalog : dshModelCatalog;
                            const auto& cur = providerDraft.modelFor(providerDraft.provider);
                            providerCustomModel = std::none_of(cat.begin(), cat.end(),
                                [&](const auto& m) { return m.id == cur; });
                            settingsError.clear();
                        }
                        {
                            const auto& cat = providerDraft.provider == "codex" ? codexModelCatalog : dshModelCatalog;
                            std::string& curModel = providerDraft.modelFor(providerDraft.provider);
                            auto found = std::find_if(cat.begin(), cat.end(), [&](const auto& m) { return m.id == curModel; });
                            const std::string preview = (!providerCustomModel && found != cat.end())
                                ? found->label
                                : (curModel.empty() ? std::string("自定义模型…") : ("自定义 (" + curModel + ")"));
                            ImGui::SetNextItemWidth(250 * scale);
                            if (ImGui::BeginCombo("模型", preview.c_str())) {
                                for (const auto& item : cat) {
                                    const bool selected = !providerCustomModel && curModel == item.id;
                                    if (ImGui::Selectable(item.label.c_str(), selected)) {
                                        curModel = item.id;
                                        providerCustomModel = false;
                                        settingsError.clear();
                                    }
                                    if (selected) ImGui::SetItemDefaultFocus();
                                }
                                ImGui::Separator();
                                if (ImGui::Selectable("自定义模型…", providerCustomModel)) providerCustomModel = true;
                                ImGui::EndCombo();
                            }
                            if (providerCustomModel || found == cat.end()) {
                                ImGui::SetNextItemWidth(250 * scale);
                                ImGui::InputTextWithHint("自定义模型 ID",
                                    providerDraft.provider == "codex" ? "例如 gpt-6.2-sol" : "例如 deepseek-flash",
                                    &curModel);
                            }
                        }
                    }
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextUnformatted("快捷键");
                    const auto shortcut = [&](const char* label, Shortcut type, Hotkey binding) {
                        const auto caption = (shortcutCapture == type ? std::string("请按组合键…") : hotkeyLabel(binding)) +
                            "###" + label;
                        if (ImGui::Button(caption.c_str(), {173 * scale, 0})) shortcutCapture = type;
                        ImGui::SameLine();
                        ImGui::TextUnformatted(label);
                    };
                    shortcut("打开桌宠菜单", Shortcut::menu, settingsDraft.menu);
                    shortcut("开始或结束录音", Shortcut::voice, settingsDraft.voice);
                    if (shortcutCapture != Shortcut::none) ImGui::TextDisabled("Esc 取消录入");
                    if (!settingsError.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.98f, .65f, .75f, 1));
                        ImGui::TextWrapped("%s", settingsError.c_str());
                        ImGui::PopStyleColor();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("事件语音")) {
                if (ImGui::BeginChild("##voiceSettings", {0, -ImGui::GetFrameHeightWithSpacing()},
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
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

                        // Trigger selector combo + per-trigger settings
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

                        if (ImGui::BeginChild("##voicePoolList", {0, 0},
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
            ImGui::EndTabBar();
        }

        ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - 156 * scale - ImGui::GetStyle().ItemSpacing.x);
        cancel |= ImGui::Button("取消", {72 * scale, 0});
        ImGui::SameLine();
        ImGui::BeginDisabled(shortcutCapture != Shortcut::none);
        apply = primaryButton("应用", 84 * scale);
        ImGui::EndDisabled();
    }, chat ? chat->destination() : std::nullopt);
    if (cancel) closeSettings();
    else if (apply) applySettings();
}

} // namespace zzz
