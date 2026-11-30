#include "chat_panel.h"
#include "chat_process.h"
#include "microphone.h"
#include "ui_window.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <commdlg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace zzz {
namespace {
namespace fs = std::filesystem;
constexpr std::array modeNames{"direct", "confirm"};
constexpr std::array voiceLabels{"转写后直接发送", "转写后修改再发送"};
constexpr std::array providerNames{"dsh", "codex"};
constexpr std::array providerLabels{"DeepSeek (dsh)", "Codex (GPT)"};
constexpr ImVec4 accent{.98f, .65f, .75f, 1};

struct ChatMessage {
    bool fromPlayer;
    std::string content;
    bool operator==(const ChatMessage&) const = default;
};

std::string lowerAscii(std::string_view text)
{
    std::string out(text);
    for (char& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    return out;
}

bool containsCaseInsensitive(std::string_view haystack, std::string_view needle)
{
    if (needle.empty()) return true;
    return lowerAscii(haystack).find(lowerAscii(needle)) != std::string::npos;
}

std::optional<fs::path> pickExportPath(HWND owner, std::string_view characterName)
{
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32]{};
    std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const std::wstring defaultName = wide(std::string(characterName) + "-聊天记录-" + stamp + ".md");

    std::wstring buffer(1024, L'\0');
    wcsncpy_s(buffer.data(), buffer.size(), defaultName.c_str(), _TRUNCATE);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Markdown (*.md)\0*.md\0纯文本 (*.txt)\0*.txt\0JSON (*.json)\0*.json\0所有文件 (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = DWORD(buffer.size());
    ofn.lpstrTitle = L"导出聊天记录";
    ofn.lpstrDefExt = L"md";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return std::nullopt;
    return fs::path(buffer.c_str());
}

void writeExportFile(const fs::path& path, const std::vector<ChatMessage>& messages,
    const std::vector<int>& indices, std::string_view characterName, std::string_view playerName)
{
    const std::string ext = lowerAscii(utf8(path.extension().native()));
    const std::string speakerUser = playerName.empty() ? "你" : std::string(playerName);
    const std::string speakerAssistant(characterName);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("无法写入导出文件：" + utf8(path.native()));

    if (ext == ".json") {
        Json arr = Json::array();
        for (int idx : indices) {
            const auto& msg = messages.at(std::size_t(idx));
            arr.push_back({
                {"role", msg.fromPlayer ? "user" : "assistant"},
                {"speaker", msg.fromPlayer ? speakerUser : speakerAssistant},
                {"content", msg.content},
            });
        }
        Json doc = {
            {"character", speakerAssistant},
            {"player", speakerUser},
            {"count", indices.size()},
            {"messages", std::move(arr)},
        };
        out << doc.dump(2) << '\n';
    } else if (ext == ".txt") {
        for (std::size_t k = 0; k < indices.size(); ++k) {
            const auto& msg = messages.at(std::size_t(indices[k]));
            if (k > 0) out << "\n";
            out << "[" << (msg.fromPlayer ? speakerUser : speakerAssistant) << "]\n" << msg.content << "\n";
        }
    } else {
        out << "# 与" << speakerAssistant << "的聊天记录\n\n";
        for (int idx : indices) {
            const auto& msg = messages.at(std::size_t(idx));
            out << "### " << (msg.fromPlayer ? speakerUser : speakerAssistant) << "\n\n"
                << msg.content << "\n\n";
        }
    }
    out.close();
    if (!out) throw std::runtime_error("写入导出文件失败：" + utf8(path.native()));
}

void messageBubble(bool fromPlayer, const std::string& content, std::string_view characterName,
    float scale, int id, bool canDelete = false, bool* deleteRequested = nullptr)
{
    if (content.empty()) return;
    const ImVec2 space = ImGui::GetContentRegionAvail();
    const float inset = 12 * scale;
    const float wrap = std::max(1.f, space.x * .82f - 2 * inset);
    const auto text = ImGui::CalcTextSize(content.c_str(), nullptr, false, wrap);
    const std::string labelStorage = fromPlayer ? std::string("你") : std::string(characterName);
    const char* label = labelStorage.c_str();
    const float width = std::max(text.x, ImGui::CalcTextSize(label).x) + 2 * inset;
    const float height = text.y + ImGui::GetTextLineHeight() + 23 * scale;
    const auto cursor = ImGui::GetCursorScreenPos();
    const ImVec2 origin{cursor.x + (fromPlayer ? space.x - width : 0), cursor.y};
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##message", {width, height});
    auto* draw = ImGui::GetWindowDrawList();
    const auto bg = fromPlayer ? IM_COL32(61, 42, 60, 255) : IM_COL32(32, 40, 56, 255);
    draw->AddRectFilled(origin, {origin.x + width, origin.y + height}, bg, 9 * scale);
    draw->AddText({origin.x + inset, origin.y + 7 * scale}, IM_COL32(244, 175, 193, 255), label);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
        {origin.x + inset, origin.y + ImGui::GetTextLineHeight() + 12 * scale},
        ImGui::GetColorU32(ImGuiCol_Text), content.c_str(), nullptr, wrap);
    if (ImGui::BeginPopupContextItem()) {
        if (ImGui::MenuItem("复制消息")) ImGui::SetClipboardText(content.c_str());
        if (canDelete && deleteRequested && ImGui::MenuItem("删除此条消息")) *deleteRequested = true;
        ImGui::EndPopup();
    }
    ImGui::PopID();
}
}

struct ChatPanel::State {
    using Clock = std::chrono::steady_clock;
    const CharacterSpec& character;
    ProfilePaths profile;
    fs::path assets;
    VoiceReactions& speech;
    ChatProcess process;
    UiWindow ui;
    UiWindow voiceUi;
    HWND avatar = nullptr, hud = nullptr;
    std::size_t outfit = 0;
    std::string desktopPose;
    bool desktopClassroom = false;
    std::vector<PetAction> pendingActions;
    std::vector<ChatMessage> saved;
    std::wstring pending, partial, queuedBubbleSend;
    std::string input, voiceDraft, voiceBubbleStatus, feedback, speechFeedback, player = "绳匠", provider = "dsh", activeModel;
    std::string dshModel = "deepseek-flash", codexModel = "gpt-6.2-sol";
    std::vector<AgentModelOption> dshModels, codexModels;
    std::vector<std::string> memory;
    struct Preferences {
        std::string player;
        bool search, tts;
        int mode;
        int providerIndex = 0;
        std::string dshModel;
        std::string codexModel;
        bool customModel = false;
        int memorySelection = -1;
    } draft{};
    bool transcriptDirty = true, jumpToLatest = true, focusInput = true, focusVoiceDraft = false;
    bool voiceBubbleOpen = false, voiceBubbleActivatePending = false;
    Clock::time_point voiceBubbleAutoHideAt{};
    std::deque<std::vector<std::uint8_t>> audio;
    unsigned nextId = 0, activeId = 0, audioId = 0;
    enum class View { chat, prefs, history };
    View view = View::chat;
    std::string historyFilter;
    std::set<int> historySelection;
    std::vector<int> pendingDeleteIndices;
    bool loaded = false, appliedSize = false, processOpened = false;
    bool voiceInputAllowed = false, voiceReplyAllowed = false;
    bool searchAvailable = true, searchEnabled = true, ttsEnabled = true, synthesizing = false;
    int preferredWidth = 540, preferredHeight = 480;
    Microphone microphone;
    VoiceMode voiceMode = VoiceMode::direct, captureMode = VoiceMode::direct;
    unsigned recognitionId = 0, voiceReplyId = 0;
    Clock::time_point recordingStarted{}, hudUntil{};
    std::wstring bubbleText;
    std::uint64_t bubbleRevision = 0;
    Clock::time_point bubbleShownAt{}, bubbleHoldUntil{};
    bool bubbleStreaming = false;
    int lastShownSecond = -1;
    bool escapeHeld = false;
    std::unordered_map<unsigned, fs::path> recordings;

    State(const CharacterSpec& character, ProfilePaths profile, fs::path assets, VoiceReactions& speech)
        : character(character), profile(std::move(profile)), assets(std::move(assets)), speech(speech),
          outfit(character.defaultOutfitIndex)
    {
        try {
            voiceMode = configuredMode(readVoiceSettings(this->profile));
            captureMode = voiceMode;
        } catch (...) {}
    }

    ~State()
    {
        microphone.cancel();
        speech.setRecording(false);
        speech.stopDialogue();
        process.stop();
        eraseRecordings();
        if (hud) DestroyWindow(hud);
    }

    void status(std::wstring_view text) { feedback = utf8(text); }

    void voiceNotice(std::wstring_view text, int seconds = 4)
    {
        voiceBubbleStatus = utf8(text);
        if (voiceUi.visible()) {
            if (hud) ShowWindow(hud, SW_HIDE);
            if (ui.visible()) status(text);
            return;
        }
        if (ui.visible()) {
            if (hud) ShowWindow(hud, SW_HIDE);
            status(text);
            return;
        }
        if (!avatar) return;
        if (!hud) {
            hud = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                L"STATIC", L"", WS_POPUP | SS_CENTER | SS_CENTERIMAGE, 0, 0, 0, 0,
                avatar, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!hud) return;
            SetLayeredWindowAttributes(hud, 0, 238, LWA_ALPHA);
            SendMessageW(hud, WM_SETFONT, WPARAM(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
        }
        constexpr int width = 342, height = 34;
        RECT area{};
        GetWindowRect(avatar, &area);
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromWindow(avatar, MONITOR_DEFAULTTONEAREST), &monitor);
        const auto& work = monitor.rcWork;
        const int x = std::clamp(int(area.left + (area.right - area.left - width) / 2),
            int(work.left), std::max(int(work.left), int(work.right) - width));
        const int y = std::clamp(int(area.bottom) - 58, int(work.top), std::max(int(work.top), int(work.bottom) - height));
        SetWindowTextW(hud, std::wstring(text).c_str());
        SetWindowPos(hud, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        hudUntil = Clock::now() + std::chrono::seconds(seconds);
    }

    void refreshModelCatalogs()
    {
        dshModels = availableAgentModels("dsh");
        codexModels = availableAgentModels("codex");
    }

    const std::vector<AgentModelOption>& modelsFor(std::string_view name) const
    {
        return name == "codex" ? codexModels : dshModels;
    }

    bool isKnownModel(std::string_view name, std::string_view modelId) const
    {
        const auto& list = modelsFor(name);
        return std::any_of(list.begin(), list.end(), [&](const auto& m) { return m.id == modelId; });
    }

    void fillPreferences()
    {
        refreshModelCatalogs();
        const auto pIt = std::find(providerNames.begin(), providerNames.end(), provider);
        const int pIdx = pIt != providerNames.end() ? int(pIt - providerNames.begin()) : 0;
        const std::string_view pName = providerNames.at(std::size_t(pIdx));
        const std::string& curModel = pName == "codex" ? codexModel : dshModel;
        draft = {player, searchEnabled, ttsEnabled, int(voiceMode), pIdx, dshModel, codexModel,
                 !isKnownModel(pName, curModel), -1};
    }

    void changeView(View next)
    {
        view = next;
        if (view == View::prefs) fillPreferences();
        else if (view == View::history) {
            historySelection.clear();
            historyFilter.clear();
        } else focusInput = true;
    }

    void showTranscript() { transcriptDirty = true; }

    bool savedMessage(bool fromPlayer, std::string_view text) const
    {
        return std::any_of(saved.begin(), saved.end(), [&](const auto& message) {
            return message.fromPlayer == fromPlayer && message.content.find(text) != std::string::npos;
        });
    }

    void consumeState(const Json& event)
    {
        loaded = true;
        saved.clear();
        for (const auto& message : event.at("messages")) {
            const bool fromPlayer = message.value("role", "") == "user";
            saved.push_back({fromPlayer, message.value("content", "")});
        }
        memory.clear();
        for (const auto& fact : event.at("memory")) memory.push_back(fact.get<std::string>());
        player = event.value("playerName", "绳匠");
        provider = event.value("provider", "dsh");
        activeModel = event.value("model", "");
        if (const auto pm = event.find("providerModels"); pm != event.end() && pm->is_object()) {
            if (const auto m = pm->value("dsh", std::string{}); !m.empty()) dshModel = m;
            if (const auto m = pm->value("codex", std::string{}); !m.empty()) codexModel = m;
        }
        if (activeModel.empty()) activeModel = provider == "codex" ? codexModel : dshModel;
        searchAvailable = event.value("webSearchAvailable", true);
        searchEnabled = event.value("webSearch", true);
        ttsEnabled = event.value("tts", true);
        const auto setting = event.value("voiceMode", "direct");
        voiceMode = (setting == "confirm") ? VoiceMode::confirm : VoiceMode::direct;
        const auto ui = event.value("ui", Json::object());
        preferredWidth = std::clamp(ui.value("width", 540), 400, 1440);
        preferredHeight = std::clamp(ui.value("height", 480), 310, 1080);
        restoreSize();
        if (!queuedBubbleSend.empty() && !activeId && !microphone.recording() && !recognitionId) {
            auto queued = std::exchange(queuedBubbleSend, {});
            if (sendText(std::move(queued)))
                voiceBubbleStatus = std::string(character.displayNameUtf8) + "正在回复…";
        }
        if (event.value("finished", false)) {
            if (event.value("id", 0u) == activeId) {
                if (!saved.empty() && !saved.back().fromPlayer)
                    showReplyBubble(wide(saved.back().content), false);
                clearTurn();
                voiceBubbleStatus.clear();
            }
        }
        if (view == View::prefs) fillPreferences();
        if (view == View::history) {
            for (auto it = historySelection.begin(); it != historySelection.end();) {
                if (*it < 0 || *it >= int(saved.size())) it = historySelection.erase(it);
                else ++it;
            }
        }
        showTranscript();
        if (!activeId && !microphone.recording() && !recognitionId) status(L"");
    }

    static std::wstring formatBubbleText(std::wstring_view raw)
    {
        std::wstring text(raw);
        for (const auto marker : {L"[来源]", L"【来源】", L"\n来源:", L"\n来源："}) {
            if (const auto pos = text.find(marker); pos != std::wstring::npos) text.resize(pos);
        }
        while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r' || text.back() == L'\n'))
            text.pop_back();
        std::size_t start = 0;
        while (start < text.size() && (text[start] == L' ' || text[start] == L'\t' || text[start] == L'\r' || text[start] == L'\n'))
            ++start;
        if (start > 0) text.erase(0, start);
        constexpr std::size_t maxChars = 160;
        if (text.size() > maxChars) {
            text.resize(maxChars);
            text.push_back(L'…');
        }
        return text;
    }

    void showReplyBubble(std::wstring_view raw, bool streaming)
    {
        auto formatted = formatBubbleText(raw);
        if (formatted.empty()) return;
        const auto now = Clock::now();
        if (bubbleText.empty() || now >= bubbleHoldUntil + std::chrono::milliseconds(450))
            bubbleShownAt = now;
        if (formatted != bubbleText) {
            bubbleText = std::move(formatted);
            ++bubbleRevision;
        }
        bubbleStreaming = streaming;
        const int holdMs = streaming ? 6000 : std::clamp(4500 + int(bubbleText.size()) * 85, 5000, 11000);
        bubbleHoldUntil = now + std::chrono::milliseconds(holdMs);
    }

    void clearReplyBubble()
    {
        bubbleText.clear();
        bubbleStreaming = false;
        bubbleHoldUntil = {};
    }

    void restoreSize()
    {
        if (!ui.handle() || !loaded || appliedSize) return;
        appliedSize = true;
        ui.restoreSize({preferredWidth, preferredHeight});
    }

    void clearTurn()
    {
        activeId = 0;
        pending.clear();
        partial.clear();
    }

    void stopSpeech(bool notify)
    {
        audioId = 0;
        synthesizing = false;
        speechFeedback.clear();
        audio.clear();
        speech.stopDialogue();
        if (notify && process.exists()) process.write({{"op", "mute"}});
    }

    void eraseRecording(unsigned id)
    {
        if (const auto found = recordings.find(id); found != recordings.end()) {
            std::error_code error;
            if (fs::remove(found->second, error) || !error) recordings.erase(found);
        }
    }

    void eraseRecordings()
    {
        for (auto it = recordings.begin(); it != recordings.end();) {
            const auto id = it++->first;
            eraseRecording(id);
        }
    }

    bool cancelCapture(bool notify)
    {
        const bool capturing = microphone.recording() || recognitionId;
        microphone.cancel();
        speech.setRecording(false);
        const auto id = std::exchange(recognitionId, 0);
        if (notify && id && process.exists()) process.write({{"op", "cancelRecognition"}, {"id", id}});
        return capturing;
    }

    void closeVoiceBubble()
    {
        voiceBubbleOpen = false;
        voiceBubbleActivatePending = false;
        voiceBubbleAutoHideAt = {};
        voiceDraft.clear();
        voiceBubbleStatus.clear();
        voiceUi.hide();
    }

    void cancel()
    {
        const bool capturing = cancelCapture(true);
        stopSpeech(false);
        if (process.exists()) process.write({{"op", "stop"}});
        clearTurn();
        clearReplyBubble();
        voiceReplyId = 0;
        closeVoiceBubble();
        showTranscript();
        if (capturing && ui.visible()) status(L"已取消语音输入。");
        else status(L"");
    }

    unsigned sendText(std::wstring input)
    {
        if (!loaded || activeId || microphone.recording() || recognitionId ||
            input.find_first_not_of(L" \t\r\n　") == std::wstring::npos) return 0;
        stopSpeech(false);
        const auto id = ++nextId;
        const bool allowReplyTts = voiceReplyAllowed && ttsEnabled;
        process.write({{"op", "send"}, {"id", id}, {"text", utf8(input)},
            {"outfit", std::string(character.outfit(outfit).displayNameUtf8)},
            {"pose", desktopPose},
            {"classroom", desktopClassroom},
            {"tts", allowReplyTts}});
        activeId = id;
        audioId = allowReplyTts ? id : 0;
        synthesizing = allowReplyTts;
        pending = std::move(input);
        partial.clear();
        status(std::wstring(character.displayNameWide) + L"正在回复…");
        showTranscript();
        return id;
    }

    void ensureProcess()
    {
        if (processOpened) return;
        if (!process.exists()) process.start(profile, assets);
        process.write({{"op", "open"}, {"warmSpeech", voiceReplyAllowed}});
        processOpened = true;
    }

    void submitRecording(fs::path path)
    {
        const auto id = ++nextId;
        recordings.emplace(id, std::move(path));
        try {
            process.write({{"op", "recognize"}, {"id", id}, {"wav", utf8(recordings.at(id).native())}});
        } catch (...) {
            eraseRecording(id);
            throw;
        }
        recognitionId = id;
        voiceNotice(L"正在转写语音…", 120);
    }

    void finishRecording()
    {
        const auto samples = microphone.finish();
        speech.setRecording(false);
        if (samples.size() < Microphone::sampleRate / 4) {
            voiceNotice(L"录音太短，未发送。");
            voiceBubbleAutoHideAt = Clock::now() + std::chrono::seconds(2);
            return;
        }
        double energy = 0;
        for (const auto value : samples) energy += double(value) * value;
        if (std::sqrt(energy / samples.size()) / 32768. < .002) {
            voiceNotice(L"没有听到声音，未发送。");
            voiceBubbleAutoHideAt = Clock::now() + std::chrono::seconds(2);
            return;
        }
        auto file = temporaryRecording();
        try {
            writeRecording(file, samples);
            submitRecording(file);
        } catch (...) {
            std::error_code error;
            fs::remove(file, error);
            throw;
        }
    }

    void toggleMicrophone()
    {
        if (!voiceInputAllowed) {
            voiceNotice(L"请先在菜单或设置中开启「语音输入」。");
            return;
        }
        if (microphone.recording()) {
            finishRecording();
            return;
        }
        if (recognitionId) return;
        if (activeId) {
            voiceBubbleOpen = true;
            voiceBubbleAutoHideAt = Clock::now() + std::chrono::seconds(2);
            voiceNotice(L"等" + std::wstring(character.displayNameWide) + L"回复完再录音。");
            return;
        }
        const auto config = readVoiceSettings(profile);
        captureMode = voiceMode;
        ensureProcess();
        stopSpeech(true);
        microphone.start(wide(config.value("microphone", "")));
        speech.setRecording(true);
        recordingStarted = Clock::now();
        escapeHeld = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        lastShownSecond = -1;
        voiceBubbleOpen = true;
        voiceBubbleAutoHideAt = {};
        voiceNotice(L"正在录音 · 再按一次结束，Esc 取消");
    }

    void transcript(const Json& message, unsigned id)
    {
        eraseRecording(id);
        if (id != recognitionId) return;
        recognitionId = 0;
        if (message.value("cancelled", false)) return;
        if (message.contains("error")) {
            voiceNotice(L"转写失败。详情见运行日志。");
            voiceBubbleAutoHideAt = Clock::now() + std::chrono::seconds(2);
            std::fprintf(stderr, "Ellen STT: %s\n", message.value("error", "").c_str());
            return;
        }
        const auto text = wide(message.value("text", ""));
        if (text.empty()) {
            voiceNotice(L"未识别到说话，未发送。");
            voiceBubbleAutoHideAt = Clock::now() + std::chrono::seconds(2);
            return;
        }
        if (captureMode == VoiceMode::confirm) {
            if (voiceUi.visible() || voiceBubbleOpen) {
                voiceDraft = utf8(text);
                voiceBubbleOpen = true;
                voiceBubbleAutoHideAt = {};
                focusVoiceDraft = true;
                voiceBubbleActivatePending = true;
                if (voiceUi.visible()) voiceUi.showOverlay(true);
                voiceNotice(L"已转写，可修改后按 Enter 发送");
            } else {
                open(avatar);
                changeView(View::chat);
                input = utf8(text);
                focusInput = true;
                voiceNotice(L"已转写，可修改后按 Enter 发送。");
            }
        } else {
            if (!loaded) {
                queuedBubbleSend = text;
                voiceNotice(L"正在发送…", 30);
                voiceBubbleAutoHideAt = Clock::now() + std::chrono::milliseconds(1400);
            } else if ((voiceReplyId = sendText(text)) != 0) {
                voiceNotice(L"已发送，" + std::wstring(character.displayNameWide) + L"正在回复…", 4);
                voiceBubbleAutoHideAt = Clock::now() + std::chrono::milliseconds(1400);
            }
        }
    }

    void tickMicrophone()
    {
        const bool escape = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (escape && !escapeHeld && (microphone.recording() || recognitionId || voiceReplyId)) {
            cancel();
            voiceNotice(L"已取消。");
        }
        escapeHeld = escape;
        if (microphone.recording()) {
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - recordingStarted).count();
            if (seconds >= Microphone::limitSeconds) finishRecording();
            else {
                microphone.read();
                if (seconds != lastShownSecond) {
                    lastShownSecond = int(seconds);
                    voiceNotice(L"正在录音 " + std::to_wstring(seconds) + L" 秒 · 再按一次结束，Esc 取消");
                }
            }
        }
        if (hud && Clock::now() >= hudUntil && IsWindowVisible(hud)) ShowWindow(hud, SW_HIDE);
    }

    void handle(const Json& message)
    {
        const auto kind = message.at("kind").get<std::string>();
        const auto id = message.value("id", 0u);
        if (kind == "state") consumeState(message);
        else if (kind == "transcript") transcript(message, id);
        else if (kind == "delta" && id == activeId) {
            partial = wide(message.at("text").get<std::string>());
            if (!partial.empty()) showReplyBubble(partial, true);
            showTranscript();
        } else if (kind == "action" && id == activeId) {
            if (const auto it = message.find("actions"); it != message.end() && it->is_array()) {
                for (const auto& item : *it) {
                    if (!item.is_object()) continue;
                    const auto type = item.value("type", std::string{});
                    const auto value = item.value("value", std::string{});
                    if (!type.empty() && !value.empty()) pendingActions.push_back({type, value});
                }
            }
        } else if (kind == "audio" && id == audioId && audioId) {
            audio.push_back(audioBytes(message.at("wav").get_ref<const std::string&>()));
        } else if (kind == "audioEnd" && id == audioId) {
            synthesizing = false;
        } else if (kind == "speechError" && id == audioId) {
            speechFeedback = "朗读合成失败。";
            std::fprintf(stderr, "Ellen TTS: %s\n", message.value("message", "").c_str());
        } else if (kind == "speechWarmup") {
            if (message.contains("error"))
                std::fprintf(stderr, "Ellen TTS warm-up: %s\n", message.value("error", "").c_str());
            else std::printf("Ellen TTS: warmed in %d ms\n", message.value("elapsedMs", 0));
        } else if (kind == "error" && (!id || id == activeId)) {
            const bool voiceError = voiceReplyId != 0;
            voiceReplyId = 0;
            clearTurn();
            stopSpeech(false);
            showTranscript();
            const auto error = wide(message.value("message", "聊天服务出错。"));
            if (voiceError) voiceNotice(error);
            else status(error);
        } else if (kind == "closed") {
            process.stop();
            cancelCapture(false);
            eraseRecordings();
            loaded = false;
            processOpened = false;
            clearTurn();
            voiceReplyId = 0;
            stopSpeech(false);
            showTranscript();
            status(L"聊天服务已退出。重新打开对话可重试。");
            std::fprintf(stderr, "Ellen chat service: %s\n", message.value("message", "").c_str());
        }
    }

    void tick()
    {
        if (ui.takeCloseRequest()) close();
        if (ui.takeUserResize() && loaded && process.exists()) {
            RECT size{};
            GetWindowRect(ui.handle(), &size);
            process.write({{"op", "size"}, {"width", size.right - size.left}, {"height", size.bottom - size.top}});
        }
        tickMicrophone();
        if (!process.exists()) return;
        for (const auto& event : process.drain()) handle(event);
        if (!audio.empty() && !speech.dialoguePlaying()) {
            const auto next = std::move(audio.front());
            audio.pop_front();
            try {
                speech.playDialogue(next);
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Ellen dialogue audio: %s\n", error.what());
                stopSpeech(true);
                speechFeedback = "无法播放朗读。";
            }
        }
        if (audioId && !synthesizing && audio.empty() && !speech.dialoguePlaying()) {
            audioId = 0;
        }
        if (!bubbleText.empty() && (activeId != 0 || speech.dialoguePlaying())) {
            const auto minHold = Clock::now() + std::chrono::seconds(3);
            if (bubbleHoldUntil < minHold) bubbleHoldUntil = minHold;
        }
        if (voiceReplyId && !activeId && !audioId) {
            voiceReplyId = 0;
            if (!ui.visible()) voiceNotice(L"回复已就绪。");
        }
    }

    void sendComposer()
    {
        if (!sendText(wide(input))) return;
        input.clear();
        focusInput = jumpToLatest = true;
    }

    void applyPreferences()
    {
        if (!draft.tts) stopSpeech(true);
        const int pIdx = std::clamp(draft.providerIndex, 0, int(providerNames.size()) - 1);
        const std::string_view pName = providerNames.at(std::size_t(pIdx));
        const std::string chosenDsh = draft.dshModel.empty() ? "deepseek-flash" : draft.dshModel;
        const std::string chosenCodex = draft.codexModel.empty() ? "gpt-6.2-sol" : draft.codexModel;
        process.write({{"op", "prefs"}, {"playerName", draft.player},
            {"provider", pName},
            {"model", pName == "codex" ? chosenCodex : chosenDsh},
            {"providerModels", {{"dsh", chosenDsh}, {"codex", chosenCodex}}},
            {"webSearch", draft.search}, {"tts", draft.tts}, {"voiceMode", modeNames.at(draft.mode)}});
    }

    enum class Action { none, send, voice, stop, settings, history, back, apply, forget, deleteMessages, clearHistory, exportHistory };

    Action drawChat()
    {
        Action action = Action::none;
        const bool capturing = microphone.recording() || recognitionId;
        const float scale = ui.scale();
        const auto& style = ImGui::GetStyle();
        ImGui::PushFont(nullptr, 24);
        ImGui::TextUnformatted(character.displayNameUtf8.data(),
            character.displayNameUtf8.data() + character.displayNameUtf8.size());
        ImGui::PopFont();
        const float historyBtnW = 88 * scale, prefsBtnW = 104 * scale;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - historyBtnW - prefsBtnW - style.ItemSpacing.x);
        ImGui::BeginDisabled(!loaded || activeId || capturing);
        if (ImGui::Button("聊天记录", {historyBtnW, 0})) action = Action::history;
        ImGui::SameLine();
        if (ImGui::Button("称呼与记忆", {prefsBtnW, 0})) action = Action::settings;
        ImGui::EndDisabled();
        const std::string outfitName(character.outfit(outfit).displayNameUtf8);
        const char* backendName = provider == "dsh" ? "DeepSeek (dsh)" : provider == "codex" ? "Codex (GPT)" : "";
        if (*backendName && !activeModel.empty())
            ImGui::TextDisabled("%s  /  %s · %s", outfitName.c_str(), backendName, activeModel.c_str());
        else
            ImGui::TextDisabled("%s%s%s", outfitName.c_str(), *backendName ? "  /  " : "", backendName);
        ImGui::Spacing();

        const float footer = ImGui::GetFrameHeightWithSpacing() + 2 * ImGui::GetTextLineHeightWithSpacing();
        if (ImGui::BeginChild("##transcript", {0, -footer},
                ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
            const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 3 * scale;
            if (saved.empty() && pending.empty()) {
                const std::string emptyHint = "发条消息，和" + std::string(character.displayNameUtf8) + "聊聊。";
                ImGui::TextDisabled("%s", loaded ? emptyHint.c_str() : "正在读取本地对话…");
            }
            const bool canMutate = loaded && !activeId && !capturing;
            int id = 0;
            for (int i = 0; i < int(saved.size()); ++i) {
                bool removeThis = false;
                messageBubble(saved[i].fromPlayer, saved[i].content, character.displayNameUtf8,
                    scale, id++, canMutate, &removeThis);
                if (removeThis) {
                    pendingDeleteIndices = {i};
                    action = Action::deleteMessages;
                }
            }
            if (!pending.empty()) {
                messageBubble(true, utf8(pending), character.displayNameUtf8, scale, id++);
                messageBubble(false, partial.empty() ? "…" : utf8(partial), character.displayNameUtf8, scale, id);
            }
            if ((transcriptDirty && atBottom) || jumpToLatest) ImGui::SetScrollHereY(1);
            transcriptDirty = jumpToLatest = false;
        }
        ImGui::EndChild();

        const bool canSend = loaded && !activeId && !capturing;
        const bool playing = speech.dialoguePlaying();
        const bool canStop = activeId || audioId || capturing || playing;
        const bool showStop = canStop && !microphone.recording();
        const float voiceWidth = 94 * scale, sendWidth = 65 * scale;
        const float stopWidth = showStop ? 58 * scale + style.ItemSpacing.x : 0;
        ImGui::SetNextItemWidth(-voiceWidth - sendWidth - stopWidth - 2 * style.ItemSpacing.x);
        if (focusInput) ImGui::SetKeyboardFocusHere();
        focusInput = false;
        const std::string composerHint = "给" + std::string(character.displayNameUtf8) + "发消息";
        if (ImGui::InputTextWithHint("##composer", composerHint.c_str(), &input, ImGuiInputTextFlags_EnterReturnsTrue) && canSend)
            action = Action::send;
        ImGui::SameLine();
        ImGui::BeginDisabled(!voiceInputAllowed || activeId || recognitionId);
        if (ImGui::Button(microphone.recording() ? "结束录音" : recognitionId ? "转写中" : "语音", {voiceWidth, 0}))
            action = Action::voice;
        ImGui::EndDisabled();
        if (!voiceInputAllowed && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("请先在菜单或设置中开启「语音输入」");
        if (showStop) {
            ImGui::SameLine();
            if (ImGui::Button("停止", {58 * scale, 0})) action = Action::stop;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!canSend || input.empty());
        if (primaryButton("发送", sendWidth)) action = Action::send;
        ImGui::EndDisabled();

        if (!feedback.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, accent);
            ImGui::TextWrapped("%s", feedback.c_str());
            ImGui::PopStyleColor();
        } else if (!speechFeedback.empty()) {
            ImGui::TextColored(accent, "%s", speechFeedback.c_str());
        } else if (playing) {
            ImGui::TextDisabled("正在朗读…");
        } else if (audioId && synthesizing) {
            ImGui::TextDisabled("正在合成语音…");
        } else ImGui::TextDisabled("Enter 发送");
        if (canStop && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) action = Action::stop;
        return action;
    }

    Action drawPreferences()
    {
        Action action = Action::none;
        const float scale = ui.scale();
        ImGui::PushFont(nullptr, 22);
        ImGui::TextUnformatted("称呼与记忆");
        ImGui::PopFont();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 104 * scale);
        if (ImGui::Button("返回对话", {104 * scale, 0})) action = Action::back;
        ImGui::Separator();

        ImGui::SetNextItemWidth(190 * scale);
        ImGui::InputText("玩家称呼", &draft.player);
        ImGui::SetNextItemWidth(240 * scale);
        if (ImGui::Combo("AI Agent 后端", &draft.providerIndex, providerLabels.data(), int(providerLabels.size()))) {
            const std::string_view pName = providerNames.at(std::size_t(std::clamp(draft.providerIndex, 0, int(providerNames.size()) - 1)));
            const std::string& curModel = pName == "codex" ? draft.codexModel : draft.dshModel;
            draft.customModel = !isKnownModel(pName, curModel);
        }
        {
            const std::string_view pName = providerNames.at(std::size_t(std::clamp(draft.providerIndex, 0, int(providerNames.size()) - 1)));
            std::string& curModel = pName == "codex" ? draft.codexModel : draft.dshModel;
            const auto& catalog = modelsFor(pName);
            auto found = std::find_if(catalog.begin(), catalog.end(), [&](const auto& m) { return m.id == curModel; });
            const std::string preview = (!draft.customModel && found != catalog.end())
                ? found->label
                : (curModel.empty() ? std::string("自定义模型…") : ("自定义 (" + curModel + ")"));
            ImGui::SetNextItemWidth(240 * scale);
            if (ImGui::BeginCombo("模型", preview.c_str())) {
                for (const auto& item : catalog) {
                    const bool selected = !draft.customModel && curModel == item.id;
                    if (ImGui::Selectable(item.label.c_str(), selected)) {
                        curModel = item.id;
                        draft.customModel = false;
                    }
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::Separator();
                if (ImGui::Selectable("自定义模型…", draft.customModel)) draft.customModel = true;
                ImGui::EndCombo();
            }
            if (draft.customModel || found == catalog.end()) {
                ImGui::SetNextItemWidth(240 * scale);
                ImGui::InputTextWithHint("自定义模型 ID", pName == "codex" ? "例如 gpt-6.2-sol" : "例如 deepseek-flash", &curModel);
            }
        }
        ImGui::BeginDisabled(!searchAvailable);
        ImGui::Checkbox("网页搜索", &draft.search);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!voiceReplyAllowed);
        bool ttsShown = voiceReplyAllowed && draft.tts;
        if (ImGui::Checkbox("朗读回复", &ttsShown) && voiceReplyAllowed) draft.tts = ttsShown;
        ImGui::EndDisabled();
        if (!voiceReplyAllowed && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("请先在菜单或设置中开启「语音回复」");
        ImGui::BeginDisabled(!voiceInputAllowed);
        ImGui::SetNextItemWidth(190 * scale);
        ImGui::Combo("语音模式", &draft.mode, voiceLabels.data(), int(voiceLabels.size()));
        ImGui::EndDisabled();
        ImGui::Spacing();

        ImGui::TextUnformatted("已记住的偏好与约定");
        if (ImGui::BeginChild("##memory", {0, -ImGui::GetFrameHeightWithSpacing()},
                ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            if (memory.empty()) ImGui::TextDisabled("还没有记忆。");
            for (int i = 0; i < int(memory.size()); ++i) {
                ImGui::PushID(i);
                const auto size = ImGui::CalcTextSize(memory[i].c_str(), nullptr, false, ImGui::GetContentRegionAvail().x);
                const auto position = ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##fact", draft.memorySelection == i, ImGuiSelectableFlags_None, {0, size.y}))
                    draft.memorySelection = i;
                ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), position,
                    ImGui::GetColorU32(ImGuiCol_Text), memory[i].c_str(), nullptr, ImGui::GetContentRegionAvail().x);
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::BeginDisabled(draft.memorySelection < 0);
        if (ImGui::Button("删除选中")) ImGui::OpenPopup("删除记忆");
        ImGui::EndDisabled();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 80 * scale);
        if (primaryButton("应用", 80 * scale)) action = Action::apply;
        if (ImGui::BeginPopupModal("删除记忆", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("删除这条记忆？");
            if (ImGui::Button("取消")) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (primaryButton("删除")) {
                action = Action::forget;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        return action;
    }

    std::vector<int> filteredHistoryIndices() const
    {
        std::vector<int> indices;
        indices.reserve(saved.size());
        for (int i = 0; i < int(saved.size()); ++i) {
            if (containsCaseInsensitive(saved[i].content, historyFilter)) indices.push_back(i);
        }
        return indices;
    }

    Action drawHistory()
    {
        Action action = Action::none;
        const float scale = ui.scale();
        const auto& style = ImGui::GetStyle();
        ImGui::PushFont(nullptr, 22);
        ImGui::TextUnformatted("聊天记录管理");
        ImGui::PopFont();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 104 * scale);
        if (ImGui::Button("返回对话", {104 * scale, 0})) action = Action::back;
        ImGui::Separator();

        const auto matched = filteredHistoryIndices();
        ImGui::TextDisabled("共 %zu 条记录 · 当前显示 %zu 条 · 已选 %zu 条",
            saved.size(), matched.size(), historySelection.size());

        const float selBtnW = 66 * scale, clearSelW = 86 * scale;
        ImGui::SetNextItemWidth(-selBtnW - clearSelW - 2 * style.ItemSpacing.x);
        ImGui::InputTextWithHint("##historyFilter", "按关键词筛选聊天记录…", &historyFilter);
        ImGui::SameLine();
        if (ImGui::Button("全选", {selBtnW, 0})) {
            for (int idx : matched) historySelection.insert(idx);
        }
        ImGui::SameLine();
        if (ImGui::Button("取消全选", {clearSelW, 0})) historySelection.clear();

        const float footerH = ImGui::GetFrameHeightWithSpacing() + (feedback.empty() ? 0.f : ImGui::GetTextLineHeightWithSpacing());
        if (ImGui::BeginChild("##historyList", {0, -footerH},
                ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
            if (saved.empty()) {
                ImGui::TextDisabled("暂无聊天记录。");
            } else if (matched.empty()) {
                ImGui::TextDisabled("没有匹配筛选条件的聊天记录。");
            }
            for (int idx : matched) {
                const auto& msg = saved[idx];
                ImGui::PushID(idx);
                bool checked = historySelection.contains(idx);
                if (ImGui::Checkbox("##sel", &checked)) {
                    if (checked) historySelection.insert(idx);
                    else historySelection.erase(idx);
                }
                ImGui::SameLine();
                const ImVec4 roleCol = msg.fromPlayer ? accent : ImVec4(.64f, .84f, .98f, 1);
                ImGui::PushStyleColor(ImGuiCol_Text, roleCol);
                ImGui::TextUnformatted(msg.fromPlayer ? "你" : character.displayNameUtf8.data());
                ImGui::PopStyleColor();
                ImGui::SameLine();
                const std::string preview = msg.content;
                ImGui::TextWrapped("%s", preview.c_str());
                if (ImGui::BeginPopupContextItem("##histItemMenu")) {
                    if (ImGui::MenuItem("复制消息")) ImGui::SetClipboardText(msg.content.c_str());
                    if (ImGui::MenuItem("删除此条")) {
                        pendingDeleteIndices = {idx};
                        action = Action::deleteMessages;
                    }
                    ImGui::EndPopup();
                }
                ImGui::Separator();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        ImGui::BeginDisabled(historySelection.empty());
        if (ImGui::Button("删除选中", {92 * scale, 0})) ImGui::OpenPopup("删除选中记录");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(saved.empty());
        if (ImGui::Button("清空全部", {92 * scale, 0})) ImGui::OpenPopup("清空聊天记录");
        ImGui::EndDisabled();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 118 * scale);
        ImGui::BeginDisabled(matched.empty() && historySelection.empty());
        const char* exportLabel = historySelection.empty() ? "导出全部…" : "导出选中…";
        if (primaryButton(exportLabel, 118 * scale)) action = Action::exportHistory;
        ImGui::EndDisabled();

        if (!feedback.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, accent);
            ImGui::TextWrapped("%s", feedback.c_str());
            ImGui::PopStyleColor();
        }

        if (ImGui::BeginPopupModal("删除选中记录", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("确认删除选中的 %zu 条聊天记录？", historySelection.size());
            if (ImGui::Button("取消")) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (primaryButton("删除")) {
                pendingDeleteIndices.assign(historySelection.begin(), historySelection.end());
                action = Action::deleteMessages;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopupModal("清空聊天记录", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("确认清空全部 %zu 条聊天记录？", saved.size());
            ImGui::TextDisabled("不会删除「称呼与记忆」中已保存的长期记忆。");
            if (ImGui::Button("取消")) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (primaryButton("清空")) {
                action = Action::clearHistory;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        return action;
    }

    void applyVoiceMode(VoiceMode next)
    {
        if (voiceMode == next) return;
        voiceMode = next;
        if (microphone.recording() || recognitionId) captureMode = next;
        draft.mode = int(next);
        try { saveVoiceMode(profile, next); } catch (const std::exception& e) {
            std::fprintf(stderr, "Save voice mode: %s\n", e.what());
        }
        if (process.exists()) {
            process.write({{"op", "voiceMode"}, {"voiceMode", modeNames.at(std::size_t(next))}});
        }
    }

    void sendVoiceDraft()
    {
        const auto text = wide(voiceDraft);
        if (text.find_first_not_of(L" \t\r\n　") == std::wstring::npos) return;
        if (activeId || microphone.recording() || recognitionId) return;
        ensureProcess();
        if (!loaded) {
            queuedBubbleSend = text;
            closeVoiceBubble();
            return;
        }
        if (sendText(text)) closeVoiceBubble();
    }

    void updateVoiceBubble(HWND avatarWindow, RECT ellenScreenRect, bool topmost, bool clickThrough)
    {
        avatar = avatarWindow;
        if (voiceBubbleOpen && voiceBubbleAutoHideAt != Clock::time_point{} &&
            !microphone.recording() && !recognitionId && voiceDraft.empty() &&
            Clock::now() >= voiceBubbleAutoHideAt) {
            closeVoiceBubble();
        }
        if (!voiceInputAllowed || !voiceBubbleOpen || clickThrough || !avatarWindow || IsIconic(avatarWindow)) {
            voiceUi.hide();
            return;
        }
        if (!voiceUi.handle()) voiceUi.createOverlay(avatarWindow, {376, 86});
        MONITORINFO monitor{sizeof(monitor)};
        if (!GetMonitorInfoW(MonitorFromWindow(avatarWindow, MONITOR_DEFAULTTONEAREST), &monitor)) return;
        const auto& work = monitor.rcWork;
        const float s = voiceUi.scale();
        const LONG w = std::min(LONG(std::lround(376 * s)), std::max<LONG>(200, work.right - work.left - 8));
        const LONG h = LONG(std::lround(86 * s));
        const LONG cx = (ellenScreenRect.left + ellenScreenRect.right) / 2;
        const LONG x = std::clamp(cx - w / 2, work.left + 4, std::max(work.left + 4, work.right - w - 4));
        const LONG preferredY = ellenScreenRect.bottom + LONG(std::lround(8 * s));
        const LONG y = std::clamp(preferredY, work.top + 4, std::max(work.top + 4, work.bottom - h - 4));
        voiceUi.placeOverlay({x, y}, {w, h}, topmost);
        const bool activate = std::exchange(voiceBubbleActivatePending, false);
        if (!voiceUi.visible() || activate) voiceUi.showOverlay(activate);
    }

    void drawVoiceBubble()
    {
        if (!voiceUi.visible()) return;
        Action action = Action::none;
        bool switchDirect = false, switchConfirm = false, clearDraft = false;
        voiceUi.draw([&] {
            const float s = voiceUi.scale();
            const auto& style = ImGui::GetStyle();
            const bool recording = microphone.recording();
            const bool transcribing = recognitionId != 0;
            const bool playing = speech.dialoguePlaying();
            const bool canStop = activeId || audioId || recording || transcribing || playing;
            const bool canSend = !activeId && !recording && !transcribing && queuedBubbleSend.empty();

            // Row 1: Mic button + status + [直接 | 手动] toggle switch
            const float micW = recording ? 82 * s : 58 * s;
            if (recording) {
                const auto secs = std::max<long long>(0,
                    std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - recordingStarted).count());
                const std::string recLabel = "结束 " + std::to_string(secs) + "s";
                if (primaryButton(recLabel.c_str(), micW)) action = Action::voice;
            } else {
                ImGui::BeginDisabled(activeId || transcribing);
                if (ImGui::Button(transcribing ? "转写中" : "语音", {micW, 0})) action = Action::voice;
                ImGui::EndDisabled();
            }

            const float pillW = 46 * s;
            const float switchW = pillW * 2 + 2 * s;
            const float rightStart = ImGui::GetWindowContentRegionMax().x - switchW;

            ImGui::SameLine();
            const float statusMaxW = std::max(10.f, rightStart - ImGui::GetCursorPosX() - style.ItemSpacing.x);
            std::string statusText = voiceBubbleStatus;
            if (statusText.empty()) {
                if (activeId) statusText = std::string(character.displayNameUtf8) + "正在回复…";
                else if (playing) statusText = "正在朗读…";
                else statusText = voiceMode == VoiceMode::confirm ? "转写后可修改" : "转写后直接发";
            }
            ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                {ImGui::GetCursorScreenPos().x + statusMaxW, ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight()}, true);
            if (recording || transcribing || !voiceBubbleStatus.empty())
                ImGui::TextColored(accent, "%s", statusText.c_str());
            else
                ImGui::TextDisabled("%s", statusText.c_str());
            ImGui::PopClipRect();

            ImGui::SameLine(rightStart);
            const auto drawModePill = [&](const char* label, bool active, const char* tip) {
                if (active) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.14f, .08f, .12f, 1));
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.94f, .60f, .70f, 1));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, .73f, .81f, 1));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.84f, .49f, .62f, 1));
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.72f, .76f, .84f, 1));
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.14f, .17f, .24f, 1));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.22f, .27f, .36f, 1));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.28f, .33f, .43f, 1));
                }
                const bool clicked = ImGui::Button(label, {pillW, 0});
                ImGui::PopStyleColor(4);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
                return clicked;
            };
            const std::string directTip = "转写后直接发送给" + std::string(character.displayNameUtf8);
            if (drawModePill("直接", voiceMode == VoiceMode::direct, directTip.c_str()))
                switchDirect = true;
            ImGui::SameLine(0, 2 * s);
            if (drawModePill("手动", voiceMode == VoiceMode::confirm, "转写后填入下方输入框，修改后手动发送"))
                switchConfirm = true;

            // Row 2: Editable voice draft input + cancel/stop + send
            const bool showStop = canStop && !recording;
            const bool showDismiss = !showStop && !recording;
            const float sendW = 54 * s;
            const float auxW = (showStop || showDismiss) ? (48 * s + style.ItemSpacing.x) : 0.f;
            ImGui::SetNextItemWidth(-sendW - auxW - style.ItemSpacing.x);
            if (focusVoiceDraft) {
                ImGui::SetKeyboardFocusHere();
                focusVoiceDraft = false;
            }
            const char* hint = voiceMode == VoiceMode::confirm
                ? "语音转写将显示在此，修改后按 Enter 发送"
                : "正在录音，切到「手动」可在发送前修改";
            if (ImGui::InputTextWithHint("##voiceDraft", hint, &voiceDraft, ImGuiInputTextFlags_EnterReturnsTrue) && canSend)
                action = Action::send;
            if (showStop) {
                ImGui::SameLine();
                if (ImGui::Button("停止", {48 * s, 0})) action = Action::stop;
            } else if (showDismiss) {
                ImGui::SameLine();
                if (ImGui::Button("取消", {48 * s, 0})) clearDraft = true;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!canSend || voiceDraft.empty());
            if (primaryButton("发送", sendW)) action = Action::send;
            ImGui::EndDisabled();

            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                if (canStop) action = Action::stop;
                else clearDraft = true;
            }
        });

        if (switchDirect) applyVoiceMode(VoiceMode::direct);
        else if (switchConfirm) applyVoiceMode(VoiceMode::confirm);
        if (clearDraft) closeVoiceBubble();
        if (action == Action::voice) toggleMicrophone();
        else if (action == Action::stop) cancel();
        else if (action == Action::send) sendVoiceDraft();
    }

    void draw()
    {
        drawVoiceBubble();
        Action action = Action::none;
        ui.draw([&] {
            if (view == View::prefs) action = drawPreferences();
            else if (view == View::history) action = drawHistory();
            else action = drawChat();
        });
        switch (action) {
        case Action::send: sendComposer(); break;
        case Action::voice: toggleMicrophone(); break;
        case Action::stop: cancel(); break;
        case Action::settings: changeView(View::prefs); break;
        case Action::history: changeView(View::history); break;
        case Action::back: changeView(View::chat); break;
        case Action::apply: applyPreferences(); changeView(View::chat); status(L"正在保存对话设置…"); break;
        case Action::forget:
            if (draft.memorySelection >= 0 && draft.memorySelection < int(memory.size()))
                process.write({{"op", "forget"}, {"fact", memory[draft.memorySelection]}});
            break;
        case Action::deleteMessages:
            if (!pendingDeleteIndices.empty() && process.exists()) {
                Json arr = Json::array();
                for (int idx : pendingDeleteIndices) arr.push_back(idx);
                process.write({{"op", "deleteMessages"}, {"indices", std::move(arr)}});
                for (int idx : pendingDeleteIndices) historySelection.erase(idx);
                pendingDeleteIndices.clear();
                status(L"已删除选中的聊天记录。");
            }
            break;
        case Action::clearHistory:
            if (process.exists()) {
                process.write({{"op", "clearHistory"}});
                historySelection.clear();
                status(L"已清空聊天记录。");
            }
            break;
        case Action::exportHistory: {
            std::vector<int> toExport;
            if (!historySelection.empty()) {
                toExport.assign(historySelection.begin(), historySelection.end());
            } else {
                toExport = filteredHistoryIndices();
            }
            if (toExport.empty()) break;
            if (const auto dest = pickExportPath(ui.handle(), character.displayNameUtf8)) {
                writeExportFile(*dest, saved, toExport, character.displayNameUtf8, player);
                status(L"已导出 " + std::to_wstring(toExport.size()) + L" 条记录到 " + dest->filename().native());
            }
            break;
        }
        case Action::none: break;
        }
    }

    void report(const std::exception& error)
    {
        std::fprintf(stderr, "Ellen chat: %s\n", error.what());
        const bool hadVoiceInput = cancelCapture(false);
        clearTurn();
        stopSpeech(false);
        if (hadVoiceInput) voiceNotice(L"语音输入已中断。详情见运行日志。");
        else if (ui.handle()) {
            showTranscript();
            status(L"聊天操作失败。详情见运行日志。");
        }
    }

    void close()
    {
        cancel();
        ui.hide();
        if (hud) ShowWindow(hud, SW_HIDE);
    }

    void shutdown()
    {
        close();
        closeVoiceBubble();
        queuedBubbleSend.clear();
        clearReplyBubble();
        process.stop();
        eraseRecordings();
        loaded = false;
        processOpened = false;
        if (hud) ShowWindow(hud, SW_HIDE);
    }

    void open(HWND avatar)
    {
        this->avatar = avatar;
        if (!ui.handle()) {
            const std::wstring title(character.chatTitle);
            ui.create(avatar, title.c_str(), {570, 520}, {430, 420});
            restoreSize();
        }
        ui.show();
        focusInput = true;
        if (!loaded) status(L"正在连接聊天服务…");
        ensureProcess();
        if (hud) ShowWindow(hud, SW_HIDE);
    }

    template <typename Predicate>
    void waitForCheck(Predicate ready, const char* message, int seconds)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(seconds);
        while (!ready() && Clock::now() < deadline) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
            MSG current;
            while (PeekMessageW(&current, nullptr, 0, 0, PM_REMOVE)) {
                if (current.message == WM_QUIT) throw std::runtime_error("The desktop quit during its chat check");
                TranslateMessage(&current);
                DispatchMessageW(&current);
            }
            tick();
            draw();
        }
        if (!ready()) throw std::runtime_error(std::string(message) + " " + feedback);
    }
};

ChatPanel::ChatPanel(const CharacterSpec& character, ProfilePaths profile, fs::path assets, VoiceReactions& speech)
    : state_(std::make_unique<State>(character, std::move(profile), std::move(assets), speech)) {}

ChatPanel::~ChatPanel() = default;

void ChatPanel::warmSpeech()
{
    if (!state_->voiceReplyAllowed) return;
    try {
        if (!state_->process.exists()) state_->process.start(state_->profile, state_->assets);
        state_->process.write({{"op", "warmSpeech"}});
    } catch (const std::exception& error) {
        state_->process.stop();
        std::fprintf(stderr, "TTS warm-up: %s\n", error.what());
    }
}

void ChatPanel::setVoiceFeatures(bool voiceInputEnabled, bool voiceReplyEnabled)
{
    state_->voiceInputAllowed = voiceInputEnabled;
    state_->voiceReplyAllowed = voiceReplyEnabled;
    try {
        if (!voiceInputEnabled) state_->cancelCapture(true);
        if (!voiceReplyEnabled) state_->stopSpeech(true);
    } catch (const std::exception& error) {
        state_->report(error);
    }
}

void ChatPanel::syncProviderSettings(const ChatProviderSettings& providerSettings)
{
    state_->provider = providerSettings.provider;
    state_->dshModel = providerSettings.dshModel;
    state_->codexModel = providerSettings.codexModel;
    state_->activeModel = providerSettings.modelFor(providerSettings.provider);
    if (state_->view == State::View::prefs) state_->fillPreferences();
    if (!state_->process.exists()) return;
    try {
        state_->process.write({
            {"op", "provider"},
            {"provider", providerSettings.provider},
            {"model", providerSettings.modelFor(providerSettings.provider)},
            {"providerModels", {{"dsh", providerSettings.dshModel}, {"codex", providerSettings.codexModel}}},
        });
    } catch (const std::exception& error) {
        state_->report(error);
    }
}

void ChatPanel::open(HWND avatar, std::size_t outfit)
{
    state_->outfit = outfit;
    try { state_->open(avatar); }
    catch (const std::exception& error) { state_->report(error); }
}

void ChatPanel::close()
{
    try { state_->close(); }
    catch (const std::exception& error) { state_->report(error); }
}

void ChatPanel::shutdown()
{
    try { state_->shutdown(); }
    catch (const std::exception& error) { state_->report(error); }
}

bool ChatPanel::visible() const
{
    return state_->ui.visible();
}

void ChatPanel::mute()
{
    if (!state_->audioId) return;
    try { state_->stopSpeech(true); }
    catch (const std::exception& error) { state_->report(error); }
}

void ChatPanel::setDesktopContext(std::string poseLabel, bool classroomBackground)
{
    state_->desktopPose = std::move(poseLabel);
    state_->desktopClassroom = classroomBackground;
}

void ChatPanel::tick(std::size_t outfit)
{
    state_->outfit = outfit;
    try {
        state_->tick();
        state_->draw();
    }
    catch (const std::exception& error) { state_->report(error); }
}

std::vector<PetAction> ChatPanel::takeActions()
{
    return std::exchange(state_->pendingActions, {});
}

std::optional<RECT> ChatPanel::destination() const
{
    return state_->ui.destination();
}

std::optional<ReplyBubbleState> ChatPanel::replyBubble() const
{
    const auto& st = *state_;
    if (st.bubbleText.empty()) return std::nullopt;
    const auto now = State::Clock::now();
    constexpr float fadeInSec = .18f;
    constexpr float fadeOutSec = .45f;
    float alpha = 1.f;
    const float sinceShown = std::chrono::duration<float>(now - st.bubbleShownAt).count();
    if (sinceShown < fadeInSec) alpha = std::clamp(sinceShown / fadeInSec, 0.f, 1.f);
    if (!st.bubbleStreaming && !st.activeId && !st.speech.dialoguePlaying() && now > st.bubbleHoldUntil) {
        const float past = std::chrono::duration<float>(now - st.bubbleHoldUntil).count();
        if (past >= fadeOutSec) return std::nullopt;
        alpha = std::min(alpha, std::clamp(1.f - past / fadeOutSec, 0.f, 1.f));
    }
    return ReplyBubbleState{st.bubbleText, st.bubbleRevision, alpha};
}

void ChatPanel::updateVoiceBubble(HWND avatar, RECT ellenScreenRect, bool topmost, bool clickThrough)
{
    try { state_->updateVoiceBubble(avatar, ellenScreenRect, topmost, clickThrough); }
    catch (const std::exception& error) { state_->report(error); }
}

void ChatPanel::hideVoiceBubble()
{
    state_->voiceUi.hide();
}

void ChatPanel::toggleMicrophone(HWND avatar, std::size_t outfit)
{
    state_->avatar = avatar;
    state_->outfit = outfit;
    try { state_->toggleMicrophone(); }
    catch (const std::exception& error) {
        state_->cancelCapture(false);
        std::fprintf(stderr, "Microphone: %s\n", error.what());
        state_->voiceNotice(L"无法录音。请检查麦克风或查看运行日志。");
    }
}

void ChatPanel::cancelMicrophone()
{
    try { state_->cancelCapture(true); }
    catch (const std::exception& error) { state_->report(error); }
}

void ChatPanel::check(HWND avatar, std::size_t outfit, const std::function<void()>& changeOutfit)
{
    using Clock = std::chrono::steady_clock;
    auto& state = *state_;
    state.outfit = outfit;
    state.open(avatar);
    const auto until = [&](auto ready, const char* message, int seconds = 65) {
        state.waitForCheck(ready, message, seconds);
    };
    until([&] { return state.loaded; }, "The native chat panel did not load its profile.", 15);
    const auto send = [&](const char* text) {
        state.input = text;
        state.sendComposer();
        if (!state.activeId) throw std::runtime_error("The native send button did not begin a turn");
    };
    send("验收测试。请只回两句，第一句是“你好。”，第二句是“验收成功。”。");
    const auto sentAt = Clock::now();
    until([&] { return !state.activeId; }, "The native chat turn did not finish.");
    const auto textAt = Clock::now();
    until([&] {
        if (!state.speech.dialoguePlaying()) return false;
        const auto frame = state.speech.update(0);
        return std::any_of(frame.mouth.begin(), frame.mouth.end(), [](float value) { return value > .08f; });
    }, "The finished turn did not play audible speech.");
    std::printf("Ellen chat: text %.2fs, voice signal %.2fs after text\n",
        std::chrono::duration<double>(textAt - sentAt).count(), std::chrono::duration<double>(Clock::now() - textAt).count());
    changeOutfit();
    if (state.speech.dialoguePlaying() || state.audioId)
        throw std::runtime_error("Changing outfits left dialogue audio running");
    if (state.saved.empty() || state.saved.back().fromPlayer ||
        state.saved.back().content.find("验收成功") == std::string::npos ||
        state.saved.back().content.find("[calm]") != std::string::npos)
        throw std::runtime_error("The backend reply did not reach the native transcript");
    if (!fs::is_regular_file(state.profile.native / "CodexChat/history.json"))
        throw std::runtime_error("Native chat history was not saved");

    send("请用一句简短的中文向我告别。");
    until([&] { return state.speech.dialoguePlaying(); }, "The next turn produced no spoken audio.");
    SendMessageW(state.ui.handle(), WM_CLOSE, 0, 0);
    state.tick();
    if (state.speech.dialoguePlaying() || state.ui.visible() || state.audioId)
        throw std::runtime_error("Closing the native chat panel left speech running");
    const auto cooperativeWait = Clock::now() + std::chrono::milliseconds(400);
    until([&] { return Clock::now() >= cooperativeWait; }, "Could not drain the cancelled chat turn.", 2);
    if (state.speech.dialoguePlaying())
        throw std::runtime_error("A cancelled speech response played after the panel closed");
    state.open(avatar);
    if (!state.savedMessage(false, "验收成功"))
        throw std::runtime_error("Reopening chat lost its transcript");
    std::puts("Ellen chat: verified GPT-SoVITS playback, outfit switch, saved transcript, close and reopen");
}

void ChatPanel::checkMicrophone(HWND avatar, std::size_t outfit, const std::function<void()>& pressShortcut,
    const std::filesystem::path& speechFixture)
{
    auto& state = *state_;
    state.avatar = avatar;
    state.outfit = outfit;
    {
        std::ifstream fixture(speechFixture, std::ios::binary);
        const std::vector<std::uint8_t> wav{std::istreambuf_iterator<char>{fixture}, std::istreambuf_iterator<char>{}};
        state.speech.playDialogue(wav);
        if (!state.speech.dialoguePlaying()) throw std::runtime_error("The dialogue fixture did not start playing");
    }
    pressShortcut();
    if (!state.microphone.recording()) throw std::runtime_error("The voice shortcut did not open a Windows microphone");
    if (state.speech.dialoguePlaying() || state.speech.react(VoiceTrigger::place, 0))
        throw std::runtime_error("Recording did not stop dialogue and suppress event audio");
    Sleep(100);
    if (state.microphone.finish().empty()) throw std::runtime_error("Windows produced no microphone samples");
    state.speech.setRecording(false);

    pressShortcut();
    if (!state.microphone.recording()) throw std::runtime_error("Could not reopen the microphone");
    state.recordingStarted = State::Clock::now() - std::chrono::seconds(Microphone::limitSeconds);
    state.tick();
    if (state.microphone.recording() || state.recognitionId || !state.recordings.empty())
        throw std::runtime_error("The 29-second limit did not discard a short capture");
    std::puts("Ellen STT: verified the native recording shortcut, Windows sample capture and recording limit");

    state.waitForCheck([&] { return state.loaded; }, "The speech profile did not load.", 15);
    const auto submit = [&](VoiceMode mode) {
        auto path = temporaryRecording();
        try {
            fs::copy_file(speechFixture, path, fs::copy_options::overwrite_existing);
            state.captureMode = mode;
            state.submitRecording(path);
        } catch (...) {
            std::error_code error;
            fs::remove(path, error);
            throw;
        }
    };
    const auto pendingSpeech = [&] { return state.activeId && state.pending.find(L"都听你的") != std::wstring::npos; };
    submit(VoiceMode::direct);
    state.waitForCheck(pendingSpeech, "Direct recognition did not send the expected text.", 60);
    if (state.ui.visible()) throw std::runtime_error("Direct speech opened the chat panel");
    state.waitForCheck([&] { return !state.activeId && !state.voiceReplyId; }, "Direct reply did not finish.", 65);
    if (!state.savedMessage(true, "都听你的") || state.saved.empty() || state.saved.back().fromPlayer)
        throw std::runtime_error("The direct speech turn did not save a reply");
    std::puts("Ellen STT: verified faster-whisper and direct auto-send");

    state.open(avatar);
    const auto chooseMode = [&](VoiceMode mode) {
        state.changeView(ChatPanel::State::View::prefs);
        state.draft.mode = int(mode);
        state.applyPreferences();
        state.waitForCheck([&] { return state.voiceMode == mode; }, "Voice mode settings did not update.", 10);
        if (configuredMode(readVoiceSettings(state.profile)) != mode)
            throw std::runtime_error("Voice mode was not saved");
        state.changeView(ChatPanel::State::View::chat);
    };
    chooseMode(VoiceMode::confirm);
    state.close();
    const auto saved = state.saved;
    submit(VoiceMode::confirm);
    state.waitForCheck([&] { return state.input.find("都听你的") != std::string::npos; },
        "Confirm mode did not put the recognized text in the composer.", 60);
    if (!state.ui.visible() || state.activeId || state.saved != saved)
        throw std::runtime_error("Confirm mode sent the recognized text without confirmation");
    state.input = "修改后的验收文本";
    state.sendComposer();
    if (!state.activeId || state.pending != L"修改后的验收文本")
        throw std::runtime_error("The confirmation composer did not send its edited text");
    state.cancel();

    chooseMode(VoiceMode::direct);
    submit(VoiceMode::confirm);
    state.cancelCapture(true);
    state.waitForCheck([&] { return state.recordings.empty(); }, "A cancelled recognition left its WAV file.", 15);
    if (state.activeId || !state.input.empty())
        throw std::runtime_error("Cancelled recognition reached the chat composer");
    std::puts("Ellen STT: verified editable confirmation, cancellation and temporary recording cleanup");
}
}
