#pragma once

#include "chat_process.h"
#include "local_server.h"
#include "desktop/ui_window.h"
#include "voice/voice_loop.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace zzz {

class VoiceReactions;

enum class AgentState { idle, starting, running, waiting, stopping, completed, failed, interrupted };

struct AgentCapabilities {
    bool steer = false;
    bool approval = false;
    bool workspace = true;
    bool mcp = false;
    std::string openUrlTemplate;
    bool listRemote = false;
};

struct AgentOption {
    std::string value;
    std::string label;
    std::vector<std::string> efforts;
    std::string defaultEffort;
};

struct AgentPerfSnapshot {
    SttRuntimeInfo stt;
    TtsRuntimeInfo tts;
    std::string configuredSttModel;
    std::string configuredSttDevice;
    int configuredSttBeam = 5;
    HANDLE sttJobHandle = nullptr;
    bool ttsRunning = false;
    bool ttsBusy = false;
    double lastTtsSeconds = 0.0;
    HANDLE ttsJobHandle = nullptr;
    bool hostRunning = false;
    HANDLE hostJobHandle = nullptr;
    std::string activeBackendLabel;
    std::size_t totalSessions = 0;
    std::size_t activeSessions = 0;
    std::uint16_t localServerPort = 0;
};

struct AgentInfo {
    std::string id;
    std::string label;
    std::string type;
    std::string preset;
    std::string model;
    std::string reasoningEffort;
    std::string permissionMode;
    std::string executable;
    std::string command;
    std::string openUrlTemplate;
    bool injectMcp = true;
    std::vector<AgentOption> modelOptions;
    std::vector<AgentOption> effortOptions;
    std::vector<AgentOption> permissionOptions;
    std::string defaultModel;
    std::string defaultEffort;
    std::string defaultPermission;
    AgentCapabilities capabilities;
};

class AgentPanel {
public:
    AgentPanel(const ProfilePaths& profile, const std::filesystem::path& assets, LocalServer& localServer);
    ~AgentPanel();

    void updateControls(HWND avatar, bool topmost, bool enabled, bool hideDock = false,
        std::uint64_t layoutKey = 0, bool freezeAnchor = false);
    void tick();
    void setSpeech(VoiceReactions& speech);
    void setDesktopContext(std::string outfitLabel, std::string poseLabel);
    void applySettings(const std::string& workspacePersonaMode, bool fastVoiceCommands);
    void useVoice();
    void stopVoice();
    void shutdown();

    HWND controlsWindow() const { return controls_.handle(); }
    bool visible() const { return settingsOpen_; }
    AgentState state() const { return displayedState_; }
    std::wstring_view bubbleText() const { return bubble_; }
    std::uint64_t revision() const { return revision_; }
    double stateAge() const;
    bool hasUnread() const;
    bool hasPendingAttention() const { return hasUnread() || state() == AgentState::waiting; }
    std::vector<PetAction> takeActions();

    // Embedded Settings tabs (会话与配置 / 后端配置 / 长期记忆 integrated into unified Settings -> Agent tab)
    void setSettingsOpen(bool open);
    void prepareActivityTab();
    void drawSttQualityControls(float scale);
    void drawActivityTab(float scale);
    void drawBackendsTab(float scale);
    void drawMemoryTab(float scale);
    bool takeSettingsToggleRequest();
    bool takeCloseSettingsRequest();
    bool voiceManualMode() const { return voiceMode_ == VoiceSendMode::manual; }
    void setVoiceManualMode(bool manual);
    AgentPerfSnapshot perfSnapshot() const;
    void warmupStt();
    void unloadStt();
    void warmupTts();
    void unloadTts();

    // Smoke-test helpers
    std::size_t sessionCount() const { return sessions_.size(); }
    void reloadSessionsForTest() { loadSessions(); }

private:
    using Clock = std::chrono::steady_clock;
    enum class DockPopup { none, backend, history };
    enum class VoiceSendMode { direct, manual };
    enum class Action {
        none, openSettings,
        toggleVoiceManual, toggleBackendPicker, toggleHistoryPicker, endVoice,
        newTask, deleteSession, clearSessions,
        setModeCompanion, setModeWorkspace, pickWorkspace, clearWorkspace, start, stop, accept, decline, toggleMic, mute,
        addMemory, deleteMemory
    };
    struct SttConfig {
        std::string model = "small";
        std::string device = "auto";
        std::string computeType = "auto";
        int beamSize = 5;
        std::string language = "zh";
        std::string initialPrompt = "简体中文。艾莲，圆鲨鲨，绳匠，绝区零，校服，女仆装，Codex，Antigravity，DeepSeek，MCP，subagent。";
    };
    struct Approval {
        Json id;
        std::string title, details;
        bool answered = false;
    };
    struct Session {
        std::string id;
        std::string agentId;
        std::string agentLabel;
        std::string externalId;
        std::string mode = "companion";     // "companion" | "workspace"
        std::string origin = "managed";     // "managed" | "observed"
        std::string workspace;
        std::string title;
        bool customTitle = false;
        std::string openUrl;
        std::string lastReplyPreview;
        std::string liveBubble;
        std::string queuedPrompt;
        bool queuedSpoken = false;
        AgentState state = AgentState::idle;
        bool unread = false;
        std::uint32_t pid = 0;
        std::int64_t ttlMs = 600000;
        std::int64_t createdAt = 0;
        std::int64_t updatedAt = 0;
        Clock::time_point changedAt = Clock::now();
        std::deque<Approval> approvals;
        bool steering = false;
        bool steeringSpoken = false;
        std::string log;
        bool logLoaded = false;
        bool scroll = false;

        bool active() const;
        void updateState(AgentState next);
    };

    void ensureHost();
    void tryEnsureHost();
    void syncHostConfig();
    void loadSessions();
    void saveSessions();
    void loadSttConfig();
    void saveSttConfig();
    void pruneSessions();
    void ensureLogLoaded(Session& session);
    void appendLog(Session& session, std::string_view text);
    std::filesystem::path sessionLogPath(std::string_view sessionId) const;
    Session* findSessionById(std::string_view id);
    Session* findSessionByExternal(std::string_view agentId, std::string_view externalId);
    const AgentInfo* findAgent(std::string_view agentId) const;
    std::string labelForAgent(std::string_view agentId) const;
    bool matchesActiveBackend(const Session& session) const;
    void syncSelectionToActiveBackend();

    void drainHostEvents();
    void handleHostEvent(const Json& event);
    void drainLocalServer();
    void mergeObservedEvent(const ObservedSessionEvent& ev);
    void pollLegacyEventFiles();
    void sweepExpiredObservedSessions();
    void refreshDisplayState();

    void startTurn(const std::string& prompt, Session* target, bool spoken);
    void markViewed(Session* session);
    void setDefaultAgents(const std::string& workId, const std::string& voiceId);
    void upsertConfiguredAgent(const Json& payload);
    void removeConfiguredAgent(const std::string& id);
    void reloadConfiguredAgents();
    void probeAgentOptions(const std::string& id);
    void loadAgentIntoEditor(const AgentInfo& info);
    void resetAgentEditor(int kind);

    Action drawControls();
    void drawBackendPickerCard(float topY, float scale);
    void drawHistoryPickerCard(float topY, float scale);
    Action drawActivitySessionsTab(float scale);
    Action drawActivityMemoryTab(float scale);
    void apply(Action action);
    void startWorkspacePicker();
    void pollWorkspacePicker();
    void openChatDock(Session* target, bool startListening, bool showInputBar);
    SIZE currentDockSize() const;

    const ProfilePaths& profile_;
    const std::filesystem::path& assets_;
    LocalServer& localServer_;
    std::vector<std::filesystem::path> legacyEventFolders_;

    HWND avatar_ = nullptr;
    UiWindow controls_;
    ChatProcess host_;
    VoiceLoop voice_;
    VoiceReactions* speech_ = nullptr;

    std::vector<AgentInfo> agents_;
    std::string defaultWorkAgent_;
    std::string defaultVoiceAgent_;
    std::string selectedAgentId_;
    bool detectedCodex_ = false;
    bool detectedDsh_ = false;
    bool detectedAgy_ = false;
    std::string editAgentOriginalId_;
    int editAgentKind_ = 1; // 0=Codex, 1=DSH, 2=Antigravity (agy), 3=Custom ACP
    std::string editAgentId_;
    std::string editAgentLabel_;
    std::string editAgentModel_;
    std::string editAgentEffort_;
    std::string editAgentPermission_;
    std::string editAgentExecutable_;
    std::string editAgentCommand_;
    bool editAgentInjectMcp_ = true;
    bool editAgentSetDefault_ = false;
    bool editAgentCustomModel_ = false;
    bool addingCustomAgent_ = false;
    bool probingOptions_ = false;
    std::string probingAgentId_;
    std::string pendingSelectAgentId_;
    std::string backendNotice_;
    std::string workspacePersonaMode_ = "light";
    std::string desktopOutfit_;
    std::string desktopPose_;
    bool hostConfigDirty_ = true;

    std::vector<std::unique_ptr<Session>> sessions_;
    Session* selected_ = nullptr;
    Session* followUp_ = nullptr;
    Session* voiceSession_ = nullptr;
    std::vector<PetAction> pendingActions_;

    std::string workspace_, prompt_, panelNote_;
    std::wstring bubble_;
    std::wstring controlBubble_;
    Clock::time_point controlBubbleUntil_{};
    AgentState displayedState_ = AgentState::idle;
    Clock::time_point displayedSince_ = Clock::now();
    Clock::time_point nextLegacyScan_ = displayedSince_;
    Clock::time_point nextObservedSweep_ = displayedSince_;
    std::uint64_t revision_ = 0;

    // Memory tab UI state
    std::vector<MemoryItem> memoryCache_;
    bool memoryDirty_ = true;
    std::string newMemKey_, newMemValue_;
    int newMemCategoryIdx_ = 0;
    std::string pendingDeleteMemId_;

    // STT quality settings + inline session rename state
    SttConfig sttConfig_;
    std::string sttNotice_;
    std::string renamingSessionId_;
    std::string renameTitleBuf_;
    bool focusRenameInput_ = false;

    DockPopup dockPopup_ = DockPopup::none;
    VoiceSendMode voiceMode_ = VoiceSendMode::direct;
    bool inputBarOpen_ = false;
    bool hostInitAttempted_ = false;
    bool workModeEnabled_ = false;
    bool pendingVoiceEdit_ = false;
    bool focusPrompt_ = false;
    bool controlsEnabled_ = false;
    bool dockHidden_ = false;
    bool sessionsDirty_ = false;
    bool settingsOpen_ = false;
    bool settingsToggleRequested_ = false;
    bool closeSettingsRequested_ = false;

    // Async STA workspace folder picker (avoids MTA/STA COM conflicts with XAudio2/WASAPI)
    std::thread pickerThread_;
    std::mutex pickerMutex_;
    std::atomic<bool> pickerActive_{false};
    std::atomic<bool> pickerDone_{false};
    std::atomic<HWND> pickerOwner_{nullptr};
    std::filesystem::path pickedWorkspace_;
    std::string pickerError_;
};

} // namespace zzz
