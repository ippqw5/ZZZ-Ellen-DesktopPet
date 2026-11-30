#pragma once

#include "character.h"
#include "profile.h"
#include "voice.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

namespace zzz {
struct ReplyBubbleState {
    std::wstring text;
    std::uint64_t revision = 0;
    float alpha = 1.f;
};

struct PetAction {
    std::string type;
    std::string value;
};

class ChatPanel {
public:
    ChatPanel(const CharacterSpec& character, ProfilePaths profile, std::filesystem::path assets, VoiceReactions& speech);
    ~ChatPanel();

    void warmSpeech();
    void setVoiceFeatures(bool voiceInputEnabled, bool voiceReplyEnabled);
    void syncProviderSettings(const ChatProviderSettings& providerSettings);
    void open(HWND avatar, std::size_t outfit);
    void close();
    void shutdown();
    bool visible() const;
    void mute();
    void setDesktopContext(std::string poseLabel, bool classroomBackground);
    void tick(std::size_t outfit);
    std::vector<PetAction> takeActions();
    std::optional<RECT> destination() const;
    std::optional<ReplyBubbleState> replyBubble() const;
    void updateVoiceBubble(HWND avatar, RECT ellenScreenRect, bool topmost, bool clickThrough);
    void hideVoiceBubble();
    void toggleMicrophone(HWND avatar, std::size_t outfit);
    void cancelMicrophone();
    void check(HWND avatar, std::size_t outfit, const std::function<void()>& changeOutfit);
    void checkMicrophone(HWND avatar, std::size_t outfit, const std::function<void()>& pressShortcut,
        const std::filesystem::path& speechFixture);

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
