#include "agent_panel.h"
#include "voice.h"

#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace zzz {
namespace {
namespace fs = std::filesystem;

constexpr SIZE unifiedDirectDock{366, 56};
constexpr SIZE unifiedInputDock{396, 108};
constexpr std::size_t maxPersistedSessions = 50;
constexpr std::array<const char*, 5> memoryCategories{"preference", "profile", "habit", "agreement", "note"};
constexpr std::array<const char*, 5> memoryCategoryLabels{"偏好", "称呼/资料", "习惯", "约定", "备注"};

enum class Icon {
    chat, gear, mic, micMuted, send, speaker, muted, edit,
    backend, backendCodex, backendDsh, backendAgy, history
};

std::string cleanBackendLabel(std::string_view raw)
{
    if (raw == "DSH (DeepSeek)") return "DSH";
    if (raw == "Antigravity (agy)") return "Antigravity";
    return std::string(raw);
}

std::string trimWhitespace(std::string_view sv)
{
    std::size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) ++start;
    std::size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) --end;
    return std::string(sv.substr(start, end - start));
}

std::string lowerAscii(std::string_view sv)
{
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    }
    return out;
}

// Collapse Markdown "[label](file:///...)" links into readable "label" for plain-text logs & bubbles
std::string cleanDisplayLinks(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '[') {
            const auto closeBracket = text.find("](", i + 1);
            if (closeBracket != std::string_view::npos) {
                const auto urlStart = closeBracket + 2;
                const auto urlPrefix = text.substr(urlStart, std::min<std::size_t>(8, text.size() - urlStart));
                if (urlPrefix.starts_with("file://") || urlPrefix.starts_with("http://") || urlPrefix.starts_with("https://")) {
                    const auto closeParen = text.find(')', urlStart);
                    if (closeParen != std::string_view::npos && closeParen - i < 512) {
                        out.append(text.substr(i + 1, closeBracket - (i + 1)));
                        i = closeParen + 1;
                        continue;
                    }
                }
            }
        }
        out.push_back(text[i++]);
    }
    return out;
}

Icon iconForAgent(const AgentInfo* info, std::string_view fallbackId = {})
{
    const std::string_view type = info ? std::string_view(info->type) : std::string_view{};
    const std::string_view preset = info ? std::string_view(info->preset) : std::string_view{};
    const std::string_view id = info ? std::string_view(info->id) : fallbackId;
    if (type == "codex" || id == "codex") return Icon::backendCodex;
    if (preset == "dsh" || id == "dsh") return Icon::backendDsh;
    if (preset == "agy" || id == "agy") return Icon::backendAgy;
    return Icon::backend;
}

void drawPillShadow(ImDrawList* draw, ImVec2 min, ImVec2 max, float rounding, float scale)
{
    for (int i = 4; i >= 1; --i) {
        const float spread = float(i) * 1.9f * scale;
        const float dy = float(i) * 0.9f * scale;
        const int alpha = 28 / i;
        draw->AddRectFilled(
            {min.x - spread, min.y - spread * 0.6f + dy},
            {max.x + spread, max.y + spread + dy},
            IM_COL32(0, 0, 0, alpha), rounding + spread);
    }
}

void drawPillCapsule(ImDrawList* draw, ImVec2 min, ImVec2 max, float scale)
{
    const float rounding = (max.y - min.y) * 0.5f;
    drawPillShadow(draw, min, max, rounding, scale);
    draw->AddRectFilled(min, max, IM_COL32(33, 36, 45, 250), rounding);
    draw->AddRect(min, max, IM_COL32(255, 255, 255, 22), rounding, 0, 1.0f * scale);
}

void drawGlyph(ImDrawList* draw, Icon icon, ImVec2 center, float unit, ImU32 iconCol, ImU32 fillBg)
{
    const ImVec2 origin{center.x - 12.f * unit, center.y - 12.f * unit};
    const auto pt = [&](float x, float y) { return ImVec2{origin.x + x * unit, origin.y + y * unit}; };
    const float lw = 1.7f * unit;
    const auto stroke = [&](std::initializer_list<ImVec2> points, bool closed = false) {
        for (const auto p : points) draw->PathLineTo(pt(p.x, p.y));
        draw->PathStroke(iconCol, closed ? ImDrawFlags_Closed : ImDrawFlags_None, lw);
    };

    switch (icon) {
    case Icon::chat: {
        draw->AddRect(pt(3.5f, 4.2f), pt(20.5f, 16.8f), iconCol, 4.4f * unit, 0, lw);
        draw->AddRectFilled(pt(5.8f, 15.6f), pt(10.8f, 17.8f), fillBg);
        stroke({{6.2f, 16.6f}, {5.2f, 20.6f}, {10.4f, 16.8f}});
        const float dotR = 1.2f * unit;
        draw->AddCircleFilled(pt(8.5f, 10.5f), dotR, iconCol, 12);
        draw->AddCircleFilled(pt(12.0f, 10.5f), dotR, iconCol, 12);
        draw->AddCircleFilled(pt(15.5f, 10.5f), dotR, iconCol, 12);
        break;
    }
    case Icon::gear: {
        constexpr int teeth = 8;
        const float rOuter = 8.1f * unit;
        const float rInner = 5.9f * unit;
        const float rHole = 2.7f * unit;
        const float step = float(2.0 * std::numbers::pi) / float(teeth);
        for (int i = 0; i < teeth; ++i) {
            const float a0 = i * step - step * 0.28f;
            const float a1 = i * step - step * 0.14f;
            const float a2 = i * step + step * 0.14f;
            const float a3 = i * step + step * 0.28f;
            draw->PathLineTo({center.x + std::cos(a0) * rInner, center.y + std::sin(a0) * rInner});
            draw->PathLineTo({center.x + std::cos(a1) * rOuter, center.y + std::sin(a1) * rOuter});
            draw->PathLineTo({center.x + std::cos(a2) * rOuter, center.y + std::sin(a2) * rOuter});
            draw->PathLineTo({center.x + std::cos(a3) * rInner, center.y + std::sin(a3) * rInner});
        }
        draw->PathStroke(iconCol, ImDrawFlags_Closed, lw * 0.92f);
        draw->AddCircle(center, rHole, iconCol, 20, lw * 0.95f);
        break;
    }
    case Icon::mic:
    case Icon::micMuted:
        draw->AddRect(pt(9.2f, 3.6f), pt(14.8f, 12.8f), iconCol, 2.8f * unit, 0, lw);
        stroke({{6.4f, 11.2f}, {6.6f, 13.4f}, {8.4f, 15.6f}, {12.0f, 16.6f}, {15.6f, 15.6f}, {17.4f, 13.4f}, {17.6f, 11.2f}});
        stroke({{12.0f, 16.6f}, {12.0f, 20.4f}});
        stroke({{9.2f, 20.4f}, {14.8f, 20.4f}});
        if (icon == Icon::micMuted) {
            draw->AddLine(pt(4.2f, 4.2f), pt(19.8f, 19.8f), iconCol, lw * 1.05f);
        }
        break;
    case Icon::send:
        stroke({{6.8f, 11.4f}, {12.0f, 6.2f}, {17.2f, 11.4f}});
        stroke({{12.0f, 6.6f}, {12.0f, 18.2f}});
        break;
    case Icon::speaker:
    case Icon::muted:
        stroke({{4.0f, 9.5f}, {7.5f, 9.5f}, {12.0f, 5.8f}, {12.0f, 18.2f}, {7.5f, 14.5f}, {4.0f, 14.5f}}, true);
        if (icon == Icon::muted) {
            draw->AddLine(pt(15.6f, 9.2f), pt(20.4f, 14.8f), iconCol, lw);
            draw->AddLine(pt(20.4f, 9.2f), pt(15.6f, 14.8f), iconCol, lw);
        } else {
            stroke({{15.5f, 9.4f}, {16.7f, 12.0f}, {15.5f, 14.6f}});
            stroke({{18.3f, 6.9f}, {20.4f, 10.0f}, {20.4f, 14.0f}, {18.3f, 17.1f}});
        }
        break;
    case Icon::edit:
        stroke({{11.0f, 5.2f}, {5.6f, 5.2f}, {4.2f, 6.6f}, {4.2f, 18.4f}, {5.6f, 19.8f},
            {17.4f, 19.8f}, {18.8f, 18.4f}, {18.8f, 13.0f}});
        stroke({{9.6f, 14.4f}, {10.4f, 11.0f}, {17.4f, 4.0f}, {19.4f, 4.0f}, {20.6f, 5.2f},
            {20.6f, 7.2f}, {13.6f, 14.2f}, {9.6f, 14.8f}}, true);
        break;
    case Icon::backend: {
        // Generic custom ACP: crisp 4-point AI sparkle
        stroke({{11.0f, 3.6f}, {12.9f, 9.1f}, {18.4f, 11.0f}, {12.9f, 12.9f},
            {11.0f, 18.4f}, {9.1f, 12.9f}, {3.6f, 11.0f}, {9.1f, 9.1f}}, true);
        draw->AddLine(pt(18.0f, 15.8f), pt(18.0f, 20.2f), iconCol, lw * 0.85f);
        draw->AddLine(pt(15.8f, 18.0f), pt(20.2f, 18.0f), iconCol, lw * 0.85f);
        break;
    }
    case Icon::backendCodex: {
        // OpenAI / Codex iconic 6-petal interwoven blossom knot
        const float hexR = 2.65f * unit;
        const float petalDist = 4.35f * unit;
        const float petalR = 3.55f * unit;
        const float thin = lw * 0.82f;
        for (int i = 0; i < 6; ++i) {
            const float a = float(i) * float(std::numbers::pi / 3.0) - float(std::numbers::pi / 6.0);
            const ImVec2 pc{center.x + std::cos(a) * petalDist, center.y + std::sin(a) * petalDist};
            // Draw outer 210-degree arc of each petal + tangent inward toward the central hexagon
            const float startA = a - float(std::numbers::pi * 0.62);
            const float endA = a + float(std::numbers::pi * 0.54);
            constexpr int segs = 10;
            for (int j = 0; j <= segs; ++j) {
                const float t = startA + (endA - startA) * (float(j) / float(segs));
                draw->PathLineTo({pc.x + std::cos(t) * petalR, pc.y + std::sin(t) * petalR});
            }
            const float innerA = a + float(std::numbers::pi * 0.5);
            draw->PathLineTo({center.x + std::cos(innerA) * hexR, center.y + std::sin(innerA) * hexR});
            draw->PathStroke(iconCol, ImDrawFlags_None, thin);
        }
        break;
    }
    case Icon::backendDsh: {
        // DeepSeek / DSH minimalist whale glyph
        const float thin = lw * 0.90f;
        // Whale body contour (head on right, curved back, tapered tail stem on left)
        for (const auto p : std::initializer_list<ImVec2>{
                {7.0f, 14.5f}, {8.8f, 11.2f}, {11.6f, 8.2f}, {15.2f, 7.6f},
                {18.4f, 8.8f}, {19.9f, 11.4f}, {19.4f, 14.4f}, {17.0f, 16.4f},
                {12.6f, 16.8f}, {8.8f, 15.8f}, {7.0f, 14.5f}}) {
            draw->PathLineTo(pt(p.x, p.y));
        }
        draw->PathStroke(iconCol, ImDrawFlags_None, thin);
        // Upward forked whale tail fluke on the left
        stroke({{7.2f, 14.3f}, {4.5f, 12.2f}, {3.8f, 9.2f}, {6.4f, 10.6f}, {7.4f, 12.6f}});
        stroke({{7.2f, 14.3f}, {4.2f, 15.4f}, {4.8f, 17.5f}, {7.4f, 16.0f}});
        // Tiny playful eye dot + small smile curve
        draw->AddCircleFilled(pt(16.4f, 11.4f), 1.05f * unit, iconCol, 12);
        break;
    }
    case Icon::backendAgy: {
        // Antigravity sleek floating arch ("A" peak without crossbar, curved lift underneath)
        const float bold = lw * 1.15f;
        // Rising left-to-peak-to-right arch
        draw->PathLineTo(pt(5.2f, 18.8f));
        draw->PathBezierCubicCurveTo(pt(7.2f, 11.6f), pt(9.8f, 5.2f), pt(12.0f, 5.0f), 14);
        draw->PathBezierCubicCurveTo(pt(14.2f, 5.2f), pt(16.8f, 11.6f), pt(18.8f, 18.8f), 14);
        draw->PathStroke(iconCol, ImDrawFlags_None, bold);
        // Inner floating lift arc (antigravity negative-space curve)
        draw->PathLineTo(pt(8.2f, 17.4f));
        draw->PathBezierCubicCurveTo(pt(10.0f, 13.8f), pt(14.0f, 13.8f), pt(15.8f, 17.4f), 12);
        draw->PathStroke(iconCol, ImDrawFlags_None, lw * 0.92f);
        break;
    }
    case Icon::history: {
        // Clean counter-clockwise history clock glyph
        const float r = 7.4f * unit;
        constexpr int segs = 20;
        const float aStart = float(-std::numbers::pi * 0.78);
        const float aEnd = float(std::numbers::pi * 0.85);
        for (int i = 0; i <= segs; ++i) {
            const float a = aStart + (aEnd - aStart) * (float(i) / float(segs));
            draw->PathLineTo({center.x + std::cos(a) * r, center.y + std::sin(a) * r});
        }
        draw->PathStroke(iconCol, ImDrawFlags_None, lw);
        // Back arrow at top-left
        stroke({{4.2f, 5.0f}, {4.6f, 9.2f}, {8.8f, 8.8f}});
        // Clock hands
        stroke({{12.0f, 8.2f}, {12.0f, 12.2f}, {15.0f, 13.8f}});
        break;
    }
    }
}

bool pillSlotButton(const char* id, Icon icon, ImVec2 min, ImVec2 max, float scale,
    bool activeTint = false, bool badgeDot = false)
{
    ImGui::SetCursorScreenPos(min);
    const bool clicked = ImGui::InvisibleButton(id, {max.x - min.x, max.y - min.y});
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 center{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
    const float hoverR = std::min(max.x - min.x, max.y - min.y) * 0.42f;
    ImU32 fillBg = IM_COL32(33, 36, 45, 250);
    if (held) {
        fillBg = IM_COL32(58, 63, 78, 255);
        draw->AddCircleFilled(center, hoverR, fillBg, 28);
    } else if (hovered) {
        fillBg = IM_COL32(49, 53, 66, 255);
        draw->AddCircleFilled(center, hoverR, fillBg, 28);
    }

    const ImU32 iconCol = activeTint
        ? IM_COL32(252, 118, 158, 255)
        : (hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(226, 230, 240, 240));
    drawGlyph(draw, icon, center, 0.88f * scale, iconCol, fillBg);

    if (badgeDot) {
        const ImVec2 dot{center.x + 8.5f * scale, center.y - 8.5f * scale};
        draw->AddCircleFilled(dot, 4.6f * scale, IM_COL32(33, 36, 45, 255), 16);
        draw->AddCircleFilled(dot, 3.3f * scale, IM_COL32(255, 82, 130, 255), 16);
    }
    return clicked;
}

bool circleIconButton(const char* id, Icon icon, ImVec2 center, float radius, float scale,
    ImU32 bgIdle, ImU32 bgHover, ImU32 iconCol, bool withShadow = false)
{
    const ImVec2 min{center.x - radius, center.y - radius};
    const ImVec2 max{center.x + radius, center.y + radius};
    ImGui::SetCursorScreenPos(min);
    const bool clicked = ImGui::InvisibleButton(id, {radius * 2.f, radius * 2.f});
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    auto* draw = ImGui::GetWindowDrawList();
    if (withShadow) drawPillShadow(draw, min, max, radius, scale);
    const ImU32 fill = hovered ? bgHover : bgIdle;
    draw->AddCircleFilled(center, radius, fill, 32);
    if (withShadow) draw->AddCircle(center, radius, IM_COL32(255, 255, 255, 22), 32, 1.0f * scale);
    drawGlyph(draw, icon, center, (radius / 17.5f), iconCol, fill);
    return clicked;
}

bool voiceOrbButton(const char* id, ImVec2 center, float radius, float scale, bool listening, bool speaking)
{
    const ImVec2 min{center.x - radius, center.y - radius};
    ImGui::SetCursorScreenPos(min);
    const bool clicked = ImGui::InvisibleButton(id, {radius * 2.f, radius * 2.f});
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    auto* draw = ImGui::GetWindowDrawList();
    const float t = float(ImGui::GetTime());
    const float breath = 0.5f + 0.5f * std::sin(t * (speaking ? 6.5f : 3.2f));

    // Soft outer glow halo
    if (listening || speaking) {
        const float glowR = radius + (1.6f + 2.4f * breath) * scale;
        const ImU32 glowCol = speaking
            ? IM_COL32(246, 92, 140, int(48 + 48 * breath))
            : IM_COL32(106, 168, 255, int(42 + 46 * breath));
        draw->AddCircleFilled(center, glowR, glowCol, 32);
    }

    // Smooth layered luminous orb (sky-pearl when listening, Ellen rose-pearl when speaking, slate when paused)
    if (!listening && !speaking) {
        draw->AddCircleFilled(center, radius, IM_COL32(72, 82, 104, 255), 32);
        draw->AddCircleFilled({center.x + radius * 0.18f, center.y + radius * 0.22f},
            radius * 0.65f, IM_COL32(142, 156, 184, 150), 28);
    } else if (speaking) {
        draw->AddCircleFilled(center, radius, IM_COL32(228, 66, 118, 255), 32);
        draw->AddCircleFilled({center.x + radius * 0.16f, center.y + radius * 0.22f},
            radius * 0.72f, IM_COL32(255, 186, 208, 195), 28);
        draw->AddCircleFilled({center.x + radius * 0.24f, center.y + radius * 0.28f},
            radius * 0.42f, IM_COL32(255, 244, 248, 225), 24);
    } else {
        draw->AddCircleFilled(center, radius, IM_COL32(66, 133, 244, 255), 32);
        const float drift = std::sin(t * 2.2f) * radius * 0.10f;
        draw->AddCircleFilled({center.x + radius * 0.16f + drift, center.y + radius * 0.24f},
            radius * 0.72f, IM_COL32(190, 218, 255, 200), 28);
        draw->AddCircleFilled({center.x + radius * 0.24f + drift, center.y + radius * 0.30f},
            radius * 0.44f, IM_COL32(242, 248, 255, 235), 24);
    }
    if (hovered) {
        draw->AddCircle(center, radius, IM_COL32(255, 255, 255, 130), 32, 1.2f * scale);
    }
    return clicked;
}

std::wstring_view statusText(AgentState state)
{
    switch (state) {
    case AgentState::starting: return L"正在启动";
    case AgentState::running: return L"正在思考";
    case AgentState::waiting: return L"等待审批";
    case AgentState::stopping: return L"正在停止";
    case AgentState::completed: return L"已完成";
    case AgentState::failed: return L"遇到问题";
    case AgentState::interrupted: return L"已停止";
    case AgentState::idle: return L"待命";
    }
    return {};
}

const char* stateToString(AgentState state)
{
    switch (state) {
    case AgentState::starting: return "starting";
    case AgentState::running: return "running";
    case AgentState::waiting: return "waiting";
    case AgentState::stopping: return "stopping";
    case AgentState::completed: return "completed";
    case AgentState::failed: return "failed";
    case AgentState::interrupted: return "interrupted";
    case AgentState::idle: return "idle";
    }
    return "idle";
}

AgentState parseState(std::string_view text)
{
    if (text == "starting") return AgentState::starting;
    if (text == "running") return AgentState::running;
    if (text == "waiting") return AgentState::waiting;
    if (text == "stopping") return AgentState::stopping;
    if (text == "completed") return AgentState::completed;
    if (text == "failed") return AgentState::failed;
    if (text == "interrupted" || text == "cancelled") return AgentState::interrupted;
    return AgentState::idle;
}

int activityPriority(AgentState state)
{
    switch (state) {
    case AgentState::waiting: return 4;
    case AgentState::failed: return 3;
    case AgentState::completed:
    case AgentState::interrupted: return 2;
    case AgentState::starting:
    case AgentState::running:
    case AgentState::stopping: return 1;
    case AgentState::idle: return 0;
    }
    return 0;
}

std::int64_t unixMillisNow()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring previewText(std::string_view text, std::size_t limit)
{
    std::wstring preview;
    try {
        preview = wide(text);
    } catch (...) {
        return {};
    }
    std::replace(preview.begin(), preview.end(), L'\n', L' ');
    std::replace(preview.begin(), preview.end(), L'\r', L' ');
    const auto start = preview.find_first_not_of(L" \t");
    if (start == std::wstring::npos) return {};
    preview.erase(0, start);
    if (preview.size() > limit) {
        const auto last = preview[limit - 1];
        preview.resize(limit - (last >= 0xd800 && last <= 0xdbff));
        preview += L"…";
    }
    return preview;
}

std::vector<fs::path> discoverLegacyEventFolders(const ProfilePaths& profile)
{
    std::vector<fs::path> folders;
    auto pushUnique = [&](fs::path p) {
        if (p.empty()) return;
        for (const auto& existing : folders) {
            if (existing == p) return;
        }
        folders.push_back(std::move(p));
    };
    if (const auto override = _wgetenv(L"ELLEN_AGENT_EVENTS"); override && *override) pushUnique(override);
    if (const auto legacyOverride = _wgetenv(L"ELLEN_CODEX_EVENTS"); legacyOverride && *legacyOverride) pushUnique(legacyOverride);
    if (!profile.native.empty()) {
        pushUnique(profile.native / "work" / "events");
        pushUnique(profile.native / "work" / "codex-events");
    }
    if (const auto local = _wgetenv(L"LOCALAPPDATA"); local && *local) {
        const auto base = fs::path(local) / "ZZZ-Ellen-DesktopPet" / "ellen" / "work";
        pushUnique(base / "events");
        pushUnique(base / "codex-events");
    }
    return folders;
}

fs::path pickWorkspaceDialogSta(bool topmost, POINT anchor, std::atomic<HWND>& ownerOut)
{
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(initialized)) throw std::runtime_error("无法打开项目目录选择器。");
    struct ComScope { ~ComScope() { CoUninitialize(); } } com;

    const DWORD exStyle = WS_EX_TOOLWINDOW | (topmost ? WS_EX_TOPMOST : 0);
    HWND staOwner = CreateWindowExW(exStyle, L"STATIC", L"", WS_POPUP,
        anchor.x, anchor.y, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    struct OwnerScope {
        HWND hwnd;
        std::atomic<HWND>& slot;
        ~OwnerScope() {
            slot.store(nullptr);
            if (hwnd) DestroyWindow(hwnd);
        }
    } ownerScope{staOwner, ownerOut};
    ownerOut.store(staOwner);

    Microsoft::WRL::ComPtr<IFileOpenDialog> picker;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker))) ||
        FAILED(picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST)))
        throw std::runtime_error("无法创建项目目录选择器。");
    picker->SetTitle(L"选择项目目录");
    const auto shown = picker->Show(staOwner);
    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    Microsoft::WRL::ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(shown) || FAILED(picker->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        throw std::runtime_error("无法读取选择的项目目录。");
    const auto freePath = [](wchar_t* value) { CoTaskMemFree(value); };
    const std::unique_ptr<wchar_t, decltype(freePath)> owned(path, freePath);
    return fs::path(path);
}

void writeJsonAtomic(const fs::path& path, const Json& doc)
{
    if (path.empty()) return;
    fs::create_directories(path.parent_path());
    auto tmp = path;
    tmp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << doc.dump(2) << '\n';
        out.close();
        if (!out) throw std::runtime_error("无法写入 " + path.string());
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw std::runtime_error("无法更新 " + path.string());
    }
}

bool isSafeExternalUrl(std::string_view url)
{
    if (url.empty() || url.size() > 2048) return false;
    for (unsigned char ch : url) {
        if (ch <= 0x20 || ch == 0x7f) return false;
    }
    const auto colon = url.find("://");
    if (colon == std::string_view::npos || colon == 0 || colon + 3 >= url.size()) return false;
    std::string scheme(url.substr(0, colon));
    for (char& c : scheme) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return scheme == "codex" || scheme == "https" || scheme == "http" ||
        scheme == "dsh" || scheme == "vscode" || scheme == "cursor";
}

std::wstring fastCommandBubbleText(const PetAction& act)
{
    if (act.type == "motion") {
        if (act.value == "seated") return L"好，先坐会儿。";
        if (act.value == "stand") return L"起来了。";
        if (act.value == "auto") return L"恢复自动了。";
    } else if (act.type == "outfit") {
        return L"换好衣服了。";
    }
    return L"好了。";
}

std::string generateSessionId()
{
    static std::uint64_t counter = 0;
    return "sess_" + std::to_string(unixMillisNow()) + "_" + std::to_string(++counter);
}

bool readVoiceManualMode(const ProfilePaths& profile)
{
    try {
        const auto cfg = readVoiceSettings(profile);
        return cfg.is_object() && cfg.value("requireConfirmation", false);
    } catch (...) {
        return false;
    }
}

void saveVoiceManualMode(const ProfilePaths& profile, bool manual)
{
    if (profile.native.empty()) return;
    Json cfg = Json::object();
    try {
        const auto existing = readVoiceSettings(profile);
        if (existing.is_object()) cfg = existing;
    } catch (...) {}
    cfg["requireConfirmation"] = manual;
    writeJsonAtomic(profile.native / "chat" / "stt.json", cfg);
}

} // namespace

bool AgentPanel::Session::active() const
{
    return state == AgentState::starting || state == AgentState::running ||
        state == AgentState::waiting || state == AgentState::stopping;
}

void AgentPanel::Session::updateState(AgentState next)
{
    if (state != next) {
        state = next;
        changedAt = Clock::now();
        updatedAt = unixMillisNow();
    }
}

AgentPanel::AgentPanel(const ProfilePaths& profile, const fs::path& assets, LocalServer& localServer)
    : profile_(profile),
      assets_(assets),
      localServer_(localServer),
      legacyEventFolders_(discoverLegacyEventFolders(profile)),
      voice_(profile, assets)
{
    voiceMode_ = readVoiceManualMode(profile) ? VoiceSendMode::manual : VoiceSendMode::direct;
    inputBarOpen_ = false;
    loadSttConfig();
    loadSessions();
}

AgentPanel::~AgentPanel()
{
    if (pickerThread_.joinable()) {
        if (HWND staOwner = pickerOwner_.load()) {
            HWND popup = GetLastActivePopup(staOwner);
            if (popup && popup != staOwner) PostMessageW(popup, WM_CLOSE, 0, 0);
            PostMessageW(staOwner, WM_CLOSE, 0, 0);
        }
        pickerThread_.join();
    }
    voice_.exitVoiceMode();
    voice_.shutdownWorkers();
    if (sessionsDirty_) {
        try { saveSessions(); } catch (...) {}
    }
    if (host_.exists()) {
        try { host_.write({{"op", "close"}}); } catch (...) {}
        host_.stop();
    }
}

void AgentPanel::setSpeech(VoiceReactions& speech)
{
    speech_ = &speech;
    voice_.setSpeech(&speech);
}

void AgentPanel::setDesktopContext(std::string outfitLabel, std::string poseLabel)
{
    if (desktopOutfit_ != outfitLabel || desktopPose_ != poseLabel) {
        desktopOutfit_ = std::move(outfitLabel);
        desktopPose_ = std::move(poseLabel);
        hostConfigDirty_ = true;
    }
}

void AgentPanel::applySettings(const std::string& workspacePersonaMode, bool fastVoiceCommands)
{
    if (workspacePersonaMode_ != workspacePersonaMode) {
        workspacePersonaMode_ = workspacePersonaMode;
        hostConfigDirty_ = true;
    }
    voice_.setFastCommandsEnabled(fastVoiceCommands);
}

void AgentPanel::ensureHost()
{
    if (host_.exists()) {
        if (hostConfigDirty_) syncHostConfig();
        return;
    }
    host_.startAgent(profile_, assets_, localServer_.runtimePath());
    hostConfigDirty_ = true;
    syncHostConfig();
}

void AgentPanel::tryEnsureHost()
{
    if (host_.exists() || profile_.native.empty()) return;
    try {
        ensureHost();
    } catch (const std::exception& e) {
        panelNote_ = std::string("未检测到可用的 Agent 或 Python 运行环境（") + e.what() +
            "）。你可关闭「启用 Agent 交互」纯享 3D 桌宠，或按说明配置 chat/agents.json。";
    }
}

void AgentPanel::shutdown()
{
    voiceSession_ = nullptr;
    followUp_ = nullptr;
    pendingVoiceEdit_ = false;
    dockPopup_ = DockPopup::none;
    voice_.exitVoiceMode();
    voice_.shutdownWorkers();
    inputBarOpen_ = false;
    hostInitAttempted_ = false;
    controls_.hide();
    if (host_.exists()) {
        try { host_.write({{"op", "close"}}); } catch (...) {}
        host_.stop();
    }
}

void AgentPanel::syncHostConfig()
{
    if (!host_.exists()) return;
    Json payload{
        {"op", "config.update"},
        {"workspacePersonaMode", workspacePersonaMode_},
        {"outfit", desktopOutfit_},
        {"pose", desktopPose_},
    };
    if (!localServer_.runtimePath().empty())
        payload["runtimeJson"] = utf8(localServer_.runtimePath().native());
    host_.write(payload);
    hostConfigDirty_ = false;
}

fs::path AgentPanel::sessionLogPath(std::string_view sessionId) const
{
    if (profile_.native.empty() || sessionId.empty()) return {};
    return profile_.native / "work" / "logs" / (std::string(sessionId) + ".log");
}

void AgentPanel::loadSessions()
{
    sessions_.clear();
    selected_ = followUp_ = voiceSession_ = nullptr;
    if (profile_.native.empty()) return;
    const auto path = profile_.native / "work" / "sessions.json";
    if (!fs::is_regular_file(path)) return;
    try {
        std::ifstream in(path, std::ios::binary);
        const auto doc = Json::parse(in, nullptr, false);
        if (!doc.is_object() || !doc.contains("sessions") || !doc["sessions"].is_array()) return;
        workspace_ = doc.value("workspace", "");
        const auto savedMode = doc.value("mode", std::string{});
        workModeEnabled_ = !workspace_.empty() && (savedMode.empty() ? true : savedMode == "workspace");
        for (const auto& entry : doc["sessions"]) {
            if (!entry.is_object()) continue;
            auto s = std::make_unique<Session>();
            s->id = entry.value("id", "");
            if (s->id.empty()) continue;
            s->agentId = entry.value("agentId", "");
            s->agentLabel = entry.value("agentLabel", s->agentId);
            s->externalId = entry.value("externalId", "");
            s->mode = entry.value("mode", "companion");
            s->origin = entry.value("origin", "managed");
            s->workspace = entry.value("workspace", "");
            s->title = entry.value("title", "历史会话");
            s->customTitle = entry.value("customTitle", false);
            const auto loadedUrl = entry.value("openUrl", "");
            if (isSafeExternalUrl(loadedUrl)) s->openUrl = loadedUrl;
            s->lastReplyPreview = entry.value("lastReplyPreview", "");
            s->state = parseState(entry.value("state", "completed"));
            // Restored managed sessions cannot still be actively running across process restarts
            if (s->origin == "managed" && s->active()) s->state = AgentState::interrupted;
            s->unread = entry.value("unread", false);
            s->pid = entry.value("pid", std::uint32_t{0});
            s->ttlMs = entry.value("ttlMs", std::int64_t{600000});
            s->createdAt = entry.value("createdAt", std::int64_t{0});
            s->updatedAt = entry.value("updatedAt", s->createdAt);
            s->changedAt = Clock::now() - std::chrono::seconds(60); // don't pop stale bubbles on startup
            sessions_.push_back(std::move(s));
        }
        pruneSessions();
        if (!sessions_.empty()) selected_ = sessions_.back().get();
    } catch (...) {}
}

void AgentPanel::saveSessions()
{
    sessionsDirty_ = false;
    if (profile_.native.empty()) return;
    pruneSessions();
    Json arr = Json::array();
    for (const auto& s : sessions_) {
        arr.push_back({
            {"id", s->id},
            {"agentId", s->agentId},
            {"agentLabel", s->agentLabel},
            {"externalId", s->externalId},
            {"mode", s->mode},
            {"origin", s->origin},
            {"workspace", s->workspace},
            {"title", s->title},
            {"customTitle", s->customTitle},
            {"openUrl", s->openUrl},
            {"lastReplyPreview", s->lastReplyPreview},
            {"state", stateToString(s->state)},
            {"unread", s->unread},
            {"pid", s->pid},
            {"ttlMs", s->ttlMs},
            {"createdAt", s->createdAt},
            {"updatedAt", s->updatedAt},
        });
    }
    try {
        writeJsonAtomic(profile_.native / "work" / "sessions.json", {
            {"version", 1},
            {"mode", workModeEnabled_ ? "workspace" : "companion"},
            {"workspace", workspace_},
            {"sessions", std::move(arr)},
        });
    } catch (...) {}
}

void AgentPanel::pruneSessions()
{
    while (sessions_.size() > maxPersistedSessions) {
        auto victim = std::find_if(sessions_.begin(), sessions_.end(), [&](const auto& s) {
            return !s->active() && s.get() != selected_ && s.get() != followUp_ && s.get() != voiceSession_;
        });
        if (victim == sessions_.end()) break;
        const auto logPath = sessionLogPath((*victim)->id);
        if (!logPath.empty()) {
            std::error_code ec;
            fs::remove(logPath, ec);
        }
        sessions_.erase(victim);
    }
}

void AgentPanel::ensureLogLoaded(Session& session)
{
    if (session.logLoaded) return;
    session.logLoaded = true;
    const auto path = sessionLogPath(session.id);
    if (path.empty() || !fs::is_regular_file(path)) return;
    try {
        std::ifstream in(path, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        constexpr std::size_t limit = 128 * 1024;
        if (content.size() > limit) {
            auto keep = content.size() - limit;
            while (keep < content.size() && (static_cast<unsigned char>(content[keep]) & 0xc0) == 0x80) ++keep;
            content.erase(0, keep);
        }
        session.log = std::move(content);
        session.scroll = true;
    } catch (...) {}
}

void AgentPanel::appendLog(Session& session, std::string_view text)
{
    if (text.empty()) return;
    if (session.logLoaded) {
        session.log.append(text);
        constexpr std::size_t limit = 128 * 1024;
        if (session.log.size() > limit) {
            auto keep = session.log.size() - limit;
            while (keep < session.log.size() && (static_cast<unsigned char>(session.log[keep]) & 0xc0) == 0x80) ++keep;
            session.log.erase(0, keep);
        }
        session.scroll = true;
    }
    const auto path = sessionLogPath(session.id);
    if (!path.empty()) {
        try {
            fs::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary | std::ios::app);
            out.write(text.data(), std::streamsize(text.size()));
        } catch (...) {}
    }
}

AgentPanel::Session* AgentPanel::findSessionById(std::string_view id)
{
    for (const auto& s : sessions_) {
        if (s->id == id) return s.get();
    }
    return nullptr;
}

AgentPanel::Session* AgentPanel::findSessionByExternal(std::string_view agentId, std::string_view externalId)
{
    if (externalId.empty()) return nullptr;
    for (const auto& s : sessions_) {
        if (s->externalId == externalId && (agentId.empty() || s->agentId.empty() || s->agentId == agentId))
            return s.get();
    }
    return nullptr;
}

const AgentInfo* AgentPanel::findAgent(std::string_view agentId) const
{
    if (agentId.empty()) return nullptr;
    for (const auto& a : agents_) {
        if (a.id == agentId) return &a;
    }
    return nullptr;
}

std::string AgentPanel::labelForAgent(std::string_view agentId) const
{
    for (const auto& a : agents_) {
        if (a.id == agentId) return cleanBackendLabel(a.label);
    }
    if (agentId == "dsh") return "DSH";
    if (agentId == "agy") return "Antigravity";
    if (agentId == "codex") return "Codex";
    return agentId.empty() ? std::string("Agent") : std::string(agentId);
}

bool AgentPanel::matchesActiveBackend(const Session& session) const
{
    return defaultWorkAgent_.empty() || session.agentId == defaultWorkAgent_;
}

void AgentPanel::syncSelectionToActiveBackend()
{
    if (followUp_ && !matchesActiveBackend(*followUp_)) followUp_ = nullptr;
    if (voiceSession_ && !matchesActiveBackend(*voiceSession_)) voiceSession_ = nullptr;
    if (!selected_ && !sessions_.empty()) {
        selected_ = sessions_.back().get();
        ensureLogLoaded(*selected_);
    }
}

bool AgentPanel::hasUnread() const
{
    return std::any_of(sessions_.begin(), sessions_.end(), [](const auto& s) { return s->unread; });
}

void AgentPanel::markViewed(Session* session)
{
    if (!session) return;
    if (session->unread) {
        session->unread = false;
        sessionsDirty_ = true;
    }
}

SIZE AgentPanel::currentDockSize() const
{
    SIZE base = inputBarOpen_ ? unifiedInputDock : unifiedDirectDock;
    if (dockPopup_ == DockPopup::backend) {
        const std::size_t rows = std::clamp<std::size_t>(agents_.size(), 1, 5);
        const LONG cardH = std::clamp<LONG>(LONG(50 + rows * 30), 86, 206);
        base.cx = std::max<LONG>(base.cx, 366);
        base.cy += cardH + 8;
    } else if (dockPopup_ == DockPopup::history) {
        std::size_t visibleCount = 0;
        for (const auto& s : sessions_) {
            if (s->origin == "managed" || !s->externalId.empty()) ++visibleCount;
        }
        const std::size_t rows = std::min<std::size_t>(visibleCount, 5);
        const LONG cardH = std::clamp<LONG>(LONG(68 + rows * 30), 104, 218);
        base.cx = std::max<LONG>(base.cx, 396);
        base.cy += cardH + 8;
    }
    return base;
}

void AgentPanel::setVoiceManualMode(bool manual)
{
    voiceMode_ = manual ? VoiceSendMode::manual : VoiceSendMode::direct;
    try { saveVoiceManualMode(profile_, manual); } catch (...) {}
}

void AgentPanel::setSettingsOpen(bool open)
{
    settingsOpen_ = open;
}

bool AgentPanel::takeSettingsToggleRequest()
{
    return std::exchange(settingsToggleRequested_, false);
}

bool AgentPanel::takeCloseSettingsRequest()
{
    return std::exchange(closeSettingsRequested_, false);
}

void AgentPanel::loadSttConfig()
{
    sttConfig_ = SttConfig{};
    try {
        const auto cfg = readVoiceSettings(profile_);
        if (cfg.contains("model") && cfg["model"].is_string()) {
            const auto m = trimWhitespace(cfg["model"].get<std::string>());
            if (!m.empty()) sttConfig_.model = m;
        }
        if (cfg.contains("device") && cfg["device"].is_string()) {
            const auto d = lowerAscii(trimWhitespace(cfg["device"].get<std::string>()));
            if (d == "auto" || d == "cuda" || d == "cpu") sttConfig_.device = d;
        }
        if (cfg.contains("computeType") && cfg["computeType"].is_string()) {
            const auto c = lowerAscii(trimWhitespace(cfg["computeType"].get<std::string>()));
            if (!c.empty()) sttConfig_.computeType = c;
        }
        if (cfg.contains("beamSize") && cfg["beamSize"].is_number_integer()) {
            sttConfig_.beamSize = std::clamp(cfg["beamSize"].get<int>(), 1, 10);
        }
        if (cfg.contains("language") && cfg["language"].is_string()) {
            const auto l = lowerAscii(trimWhitespace(cfg["language"].get<std::string>()));
            if (!l.empty()) sttConfig_.language = l;
        }
        if (cfg.contains("initialPrompt") && cfg["initialPrompt"].is_string()) {
            sttConfig_.initialPrompt = cfg["initialPrompt"].get<std::string>();
        }
    } catch (...) {}
}

void AgentPanel::saveSttConfig()
{
    if (profile_.native.empty()) return;
    Json cfg = Json::object();
    try {
        cfg = readVoiceSettings(profile_);
        if (!cfg.is_object()) cfg = Json::object();
    } catch (...) {
        cfg = Json::object();
    }
    cfg["model"] = sttConfig_.model;
    cfg["device"] = sttConfig_.device;
    cfg["computeType"] = sttConfig_.computeType;
    cfg["beamSize"] = sttConfig_.beamSize;
    cfg["language"] = sttConfig_.language;
    cfg["initialPrompt"] = sttConfig_.initialPrompt;
    try {
        writeJsonAtomic(profile_.native / "chat" / "stt.json", cfg);
        voice_.restartTranscription();
        sttNotice_ = "语音转写配置已保存并即时生效（首次切新模型会自动下载权重）。";
    } catch (const std::exception& e) {
        sttNotice_ = std::string("保存语音转写配置失败：") + e.what();
    }
}

void AgentPanel::drawSttQualityControls(float scale)
{
    static constexpr std::array<const char*, 4> modelIds{
        "small", "medium", "large-v3-turbo", "large-v3"
    };
    static constexpr std::array<const char*, 4> modelLabels{
        "small（快速）",
        "medium（均衡）",
        "large-v3-turbo（推荐·高精度）",
        "large-v3（最高精度）",
    };
    static constexpr std::array<const char*, 3> deviceIds{"auto", "cuda", "cpu"};
    static constexpr std::array<const char*, 3> deviceLabels{"自动（CUDA优先）", "CUDA（GPU）", "CPU"};
    static constexpr std::array<int, 3> beamValues{1, 3, 5};
    static constexpr std::array<const char*, 3> beamLabels{"快速 (beam=1)", "均衡 (beam=3)", "高精度 (beam=5)"};

    bool changed = false;

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("语音转写");
    ImGui::SameLine();

    std::string modelPreview = sttConfig_.model;
    for (std::size_t i = 0; i < modelIds.size(); ++i) {
        if (sttConfig_.model == modelIds[i]) {
            modelPreview = modelLabels[i];
            break;
        }
    }
    ImGui::SetNextItemWidth(195 * scale);
    if (ImGui::BeginCombo("##sttModel", modelPreview.c_str())) {
        for (std::size_t i = 0; i < modelIds.size(); ++i) {
            const bool sel = (sttConfig_.model == modelIds[i]);
            if (ImGui::Selectable(modelLabels[i], sel) && !sel) {
                sttConfig_.model = modelIds[i];
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine();
    int devIdx = 0;
    for (std::size_t i = 0; i < deviceIds.size(); ++i) {
        if (sttConfig_.device == deviceIds[i]) devIdx = int(i);
    }
    ImGui::SetNextItemWidth(138 * scale);
    if (ImGui::Combo("##sttDevice", &devIdx, deviceLabels.data(), int(deviceLabels.size()))) {
        sttConfig_.device = deviceIds[std::size_t(devIdx)];
        if (sttConfig_.device == "cuda") sttConfig_.computeType = "float16";
        else if (sttConfig_.device == "cpu") sttConfig_.computeType = "int8";
        else sttConfig_.computeType = "auto";
        changed = true;
    }

    ImGui::SameLine();
    int beamIdx = 2;
    if (sttConfig_.beamSize <= 1) beamIdx = 0;
    else if (sttConfig_.beamSize <= 3) beamIdx = 1;
    else beamIdx = 2;
    ImGui::SetNextItemWidth(118 * scale);
    if (ImGui::Combo("##sttBeam", &beamIdx, beamLabels.data(), int(beamLabels.size()))) {
        sttConfig_.beamSize = beamValues[std::size_t(beamIdx)];
        changed = true;
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("识别热词");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-76 * scale);
    const bool promptEnter = ImGui::InputTextWithHint(
        "##sttPrompt", "自定义专有名词（如 艾莲，圆鲨鲨，Codex，Antigravity）…",
        &sttConfig_.initialPrompt, ImGuiInputTextFlags_EnterReturnsTrue);
    const bool promptDeactivated = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    if (ImGui::SmallButton("保存热词") || promptEnter || promptDeactivated) {
        changed = true;
    }

    if (changed) saveSttConfig();

    // Compact live status line + Preload / Unload controls
    const auto& info = voice_.sttInfo();
    ImVec4 dotCol{0.55f, 0.58f, 0.66f, 1.f};
    std::string statusLine;
    if (info.state == SttRuntimeInfo::State::loading) {
        dotCol = {0.96f, 0.76f, 0.28f, 1.f};
        statusLine = info.statusText.empty() ? "正在加载/下载语音模型…" : info.statusText;
    } else if (info.state == SttRuntimeInfo::State::ready) {
        dotCol = {0.26f, 0.84f, 0.54f, 1.f};
        char buf[256]{};
        const std::string devStr = info.device + (info.computeType.empty() ? "" : ("/" + info.computeType));
        if (info.vramMb >= 1024.0) {
            std::snprintf(buf, sizeof(buf), "已预热 · %s (%s) · 显存 %.2f GB · 内存 %.0f MB",
                info.model.c_str(), devStr.c_str(), info.vramMb / 1024.0, info.ramMb);
        } else if (info.vramMb > 0.0) {
            std::snprintf(buf, sizeof(buf), "已预热 · %s (%s) · 显存 %.0f MB · 内存 %.0f MB",
                info.model.c_str(), devStr.c_str(), info.vramMb, info.ramMb);
        } else {
            std::snprintf(buf, sizeof(buf), "已预热 · %s (%s) · 内存 %.0f MB",
                info.model.c_str(), devStr.c_str(), info.ramMb);
        }
        statusLine = buf;
    } else if (info.state == SttRuntimeInfo::State::error) {
        dotCol = {0.94f, 0.36f, 0.42f, 1.f};
        statusLine = "加载失败 · " + info.statusText;
    } else {
        statusLine = "未加载（待机，不占显存）";
    }
    ImGui::TextColored(dotCol, "●");
    ImGui::SameLine();
    ImGui::TextDisabled("STT  %s", statusLine.c_str());
    ImGui::SameLine();
    if (info.state == SttRuntimeInfo::State::loading) {
        if (ImGui::SmallButton("取消加载##stt")) voice_.restartTranscription();
    } else if (info.state == SttRuntimeInfo::State::ready) {
        if (ImGui::SmallButton("释放显存##stt")) {
            voice_.restartTranscription();
            sttNotice_.clear();
        }
    } else {
        if (ImGui::SmallButton("预热模型##stt")) {
            sttNotice_.clear();
            voice_.warmupTranscription();
        }
    }

    const auto& ttsInfo = voice_.ttsInfo();
    ImVec4 ttsDot{0.55f, 0.58f, 0.66f, 1.f};
    std::string ttsLine;
    if (ttsInfo.state == TtsRuntimeInfo::State::loading) {
        ttsDot = {0.96f, 0.76f, 0.28f, 1.f};
        ttsLine = ttsInfo.statusText.empty() ? "正在加载 GPT-SoVITS 模型…" : ttsInfo.statusText;
    } else if (ttsInfo.state == TtsRuntimeInfo::State::ready) {
        ttsDot = {0.26f, 0.84f, 0.54f, 1.f};
        char buf[256]{};
        const std::string backStr = (ttsInfo.backend.empty() ? "gpt_sovits" : ttsInfo.backend) +
            (ttsInfo.device.empty() ? "" : ("/" + ttsInfo.device));
        if (ttsInfo.vramMb >= 1024.0) {
            std::snprintf(buf, sizeof(buf), "已预热 · %s · 显存 %.2f GB · 内存 %.0f MB",
                backStr.c_str(), ttsInfo.vramMb / 1024.0, ttsInfo.ramMb);
        } else if (ttsInfo.vramMb > 0.0) {
            std::snprintf(buf, sizeof(buf), "已预热 · %s · 显存 %.0f MB · 内存 %.0f MB",
                backStr.c_str(), ttsInfo.vramMb, ttsInfo.ramMb);
        } else {
            std::snprintf(buf, sizeof(buf), "已预热 · %s · 内存 %.0f MB",
                backStr.c_str(), ttsInfo.ramMb);
        }
        ttsLine = buf;
    } else if (ttsInfo.state == TtsRuntimeInfo::State::error) {
        ttsDot = {0.94f, 0.36f, 0.42f, 1.f};
        ttsLine = "加载失败 · " + ttsInfo.statusText;
    } else {
        ttsLine = "未加载（待机，不占显存）";
    }
    ImGui::TextColored(ttsDot, "●");
    ImGui::SameLine();
    ImGui::TextDisabled("TTS  %s", ttsLine.c_str());
    ImGui::SameLine();
    if (ttsInfo.state == TtsRuntimeInfo::State::loading) {
        if (ImGui::SmallButton("取消加载##tts")) voice_.unloadSynthesis();
    } else if (ttsInfo.state == TtsRuntimeInfo::State::ready) {
        if (ImGui::SmallButton("释放显存##tts")) voice_.unloadSynthesis();
    } else {
        if (ImGui::SmallButton("预热模型##tts")) voice_.warmupSynthesis();
    }

    if (!sttNotice_.empty()) {
        ImGui::TextDisabled("%s", sttNotice_.c_str());
    }
}

AgentPerfSnapshot AgentPanel::perfSnapshot() const
{
    AgentPerfSnapshot snap;
    snap.stt = voice_.sttInfo();
    snap.tts = voice_.ttsInfo();
    snap.configuredSttModel = sttConfig_.model;
    snap.configuredSttDevice = sttConfig_.device;
    snap.configuredSttBeam = sttConfig_.beamSize;
    snap.sttJobHandle = voice_.sttJobHandle();
    snap.ttsRunning = voice_.ttsRunning();
    snap.ttsBusy = voice_.ttsBusy();
    snap.lastTtsSeconds = voice_.lastTtsSeconds();
    snap.ttsJobHandle = voice_.ttsJobHandle();
    snap.hostRunning = host_.exists();
    snap.hostJobHandle = host_.jobHandle();
    snap.activeBackendLabel = defaultWorkAgent_.empty() ? "未配置" : labelForAgent(defaultWorkAgent_);
    snap.totalSessions = sessions_.size();
    for (const auto& s : sessions_) {
        if (s->active()) ++snap.activeSessions;
    }
    snap.localServerPort = localServer_.port();
    return snap;
}

void AgentPanel::warmupStt()
{
    sttNotice_.clear();
    voice_.warmupTranscription();
}

void AgentPanel::unloadStt()
{
    sttNotice_.clear();
    voice_.restartTranscription();
}

void AgentPanel::warmupTts()
{
    voice_.warmupSynthesis();
}

void AgentPanel::unloadTts()
{
    voice_.unloadSynthesis();
}

void AgentPanel::prepareActivityTab()
{
    loadSttConfig();
    sttNotice_.clear();
    const auto waiting = std::find_if(sessions_.rbegin(), sessions_.rend(),
        [](const auto& s) { return !s->approvals.empty() || s->unread; });
    if (waiting != sessions_.rend()) selected_ = waiting->get();
    else if (!selected_ && !sessions_.empty()) selected_ = sessions_.back().get();
    if (selected_) {
        ensureLogLoaded(*selected_);
        markViewed(selected_);
    }
    tryEnsureHost();
    memoryDirty_ = true;
}

void AgentPanel::drawActivityTab(float scale)
{
    const auto action = drawActivitySessionsTab(scale);
    if (action != Action::none) apply(action);
}

void AgentPanel::drawMemoryTab(float scale)
{
    const auto action = drawActivityMemoryTab(scale);
    if (action != Action::none) apply(action);
}

void AgentPanel::updateControls(HWND avatar, bool topmost, bool enabled, bool hideDock,
    std::uint64_t layoutKey, bool freezeAnchor)
{
    avatar_ = avatar;
    controlsEnabled_ = enabled;
    dockHidden_ = hideDock;
    if (!enabled) {
        controls_.hide();
        if (voice_.recording()) voice_.pauseCapture();
        return;
    }
    if (hideDock) {
        controls_.hide();
        return;
    }
    if (!hostInitAttempted_) {
        hostInitAttempted_ = true;
        tryEnsureHost();
    }
    if (!controls_.handle()) controls_.createOverlay(avatar, unifiedDirectDock);
    controls_.placeBelowOwner(currentDockSize(), topmost, layoutKey, freezeAnchor);
    if (!controls_.visible()) controls_.showOverlay();
}

void AgentPanel::openChatDock(Session* target, bool startListening, bool showInputBar)
{
    if (!avatar_ || !controlsEnabled_) return;
    panelNote_.clear();
    dockPopup_ = DockPopup::none;
    followUp_ = target;
    voiceSession_ = target;
    inputBarOpen_ = showInputBar;
    focusPrompt_ = showInputBar;
    tryEnsureHost();
    voice_.enterVoiceMode(/*startMuted=*/ !startListening);
    if (showInputBar && !dockHidden_) controls_.showOverlay(true);
}

void AgentPanel::useVoice()
{
    if (!avatar_ || !controlsEnabled_) return;
    panelNote_.clear();
    tryEnsureHost();
    if (!voice_.active()) {
        voice_.enterVoiceMode(/*startMuted=*/ false);
        if (!dockHidden_ && voiceMode_ == VoiceSendMode::manual) {
            inputBarOpen_ = true;
            focusPrompt_ = true;
            controls_.showOverlay(true);
        }
        return;
    }
    voice_.toggleMicMute();
}

void AgentPanel::stopVoice()
{
    dockPopup_ = DockPopup::none;
    voice_.exitVoiceMode();
}

void AgentPanel::startTurn(const std::string& prompt, Session* target, bool spoken)
{
    if (prompt.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::runtime_error("请输入消息。");

    ensureHost();

    if (target) {
        auto& sess = *target;
        if (sess.active() && sess.origin == "managed") {
            const auto* agentInfo = findAgent(sess.agentId);
            if ((agentInfo && !agentInfo->capabilities.steer) || sess.state != AgentState::running || sess.steering) {
                sess.queuedPrompt = prompt;
                sess.queuedSpoken = spoken;
                panelNote_ = "当前任务还在后台执行，已记住你的追问，完成后会自动发送。";
                controlBubble_ = L"后台子任务还在跑，等它结束我就立刻回你。";
                controlBubbleUntil_ = Clock::now() + std::chrono::seconds(5);
                return;
            }
            host_.write({
                {"op", "session.steer"},
                {"sessionId", sess.id},
                {"agentId", sess.agentId},
                {"prompt", prompt},
                {"spoken", spoken},
            });
            sess.steering = true;
            sess.steeringSpoken = spoken;
            return;
        }
        sess.origin = "managed";
        sess.unread = false;
        sess.lastReplyPreview.clear();
        sess.liveBubble.clear();
        sess.queuedPrompt.clear();
        sess.queuedSpoken = false;
        ensureLogLoaded(sess);
        appendLog(sess, "\n你  " + prompt + "\n\n");
        sess.updateState(AgentState::starting);
        selected_ = &sess;
        if (spoken) voiceSession_ = &sess;
        sessionsDirty_ = true;

        Json req{
            {"op", sess.externalId.empty() ? "session.start" : "session.resume"},
            {"sessionId", sess.id},
            {"agentId", sess.agentId},
            {"mode", sess.mode},
            {"workspace", sess.workspace},
            {"prompt", prompt},
            {"spoken", spoken},
        };
        if (!sess.externalId.empty()) req["externalId"] = sess.externalId;
        host_.write(req);
        return;
    }

    const std::string chosenAgent = spoken
        ? (!defaultVoiceAgent_.empty() ? defaultVoiceAgent_ : defaultWorkAgent_)
        : (!defaultWorkAgent_.empty() ? defaultWorkAgent_ : defaultVoiceAgent_);
    const auto* agentInfo = findAgent(chosenAgent);
    const bool allowWorkspace = !agentInfo || agentInfo->capabilities.workspace;
    const bool hasWorkspace = workModeEnabled_ && allowWorkspace && !workspace_.empty();
    const std::string mode = hasWorkspace ? "workspace" : "companion";
    std::string workspacePath;
    if (hasWorkspace) {
        const auto p = fs::path(wide(workspace_));
        if (!fs::is_directory(p)) throw std::runtime_error("请选择存在的项目目录。");
        workspacePath = utf8(fs::absolute(p).native());
    }

    auto sess = std::make_unique<Session>();
    sess->id = generateSessionId();
    sess->agentId = chosenAgent;
    sess->agentLabel = labelForAgent(chosenAgent);
    sess->mode = mode;
    sess->origin = "managed";
    sess->workspace = workspacePath;
    const auto firstLine = prompt.substr(0, prompt.find_first_of("\r\n"));
    const auto preview = previewText(firstLine, 36);
    sess->title = preview.empty() ? "新会话" : utf8(preview);
    sess->createdAt = sess->updatedAt = unixMillisNow();
    sess->state = AgentState::starting;
    sess->changedAt = Clock::now();
    sess->logLoaded = true;
    appendLog(*sess, "你  " + prompt + "\n\n");

    Json req{
        {"op", "session.start"},
        {"sessionId", sess->id},
        {"agentId", sess->agentId},
        {"mode", sess->mode},
        {"workspace", sess->workspace},
        {"prompt", prompt},
        {"spoken", spoken},
    };
    host_.write(req);

    sessions_.push_back(std::move(sess));
    selected_ = sessions_.back().get();
    if (spoken) voiceSession_ = selected_;
    sessionsDirty_ = true;
}

void AgentPanel::drainHostEvents()
{
    if (!host_.exists()) return;
    try {
        for (const auto& event : host_.drain()) {
            const auto kind = event.value("kind", "");
            if (kind == "closed") {
                const auto msg = event.value("message", "Agent 后台服务已断开。");
                host_.stop();
                for (const auto& s : sessions_) {
                    if (s->origin == "managed" && s->active()) {
                        s->approvals.clear();
                        s->steering = s->steeringSpoken = false;
                        s->updateState(AgentState::failed);
                        if (!(settingsOpen_ && selected_ == s.get())) s->unread = true;
                        appendLog(*s, "\n" + msg + "\n");
                        sessionsDirty_ = true;
                    }
                }
                if (!msg.empty()) panelNote_ = msg;
                break;
            }
            handleHostEvent(event);
        }
    } catch (const std::exception& e) {
        host_.stop();
        panelNote_ = e.what();
    }
}

namespace {
std::vector<AgentOption> parseAgentOptions(const Json& arr)
{
    std::vector<AgentOption> out;
    if (!arr.is_array()) return out;
    for (const auto& entry : arr) {
        if (!entry.is_object()) continue;
        AgentOption opt;
        opt.value = entry.value("value", "");
        opt.label = entry.value("label", opt.value);
        if (entry.contains("efforts") && entry["efforts"].is_array()) {
            for (const auto& e : entry["efforts"]) {
                if (e.is_string()) opt.efforts.push_back(e.get<std::string>());
            }
        }
        opt.defaultEffort = entry.value("defaultEffort", "");
        if (!opt.value.empty()) out.push_back(std::move(opt));
    }
    return out;
}

std::string prettyEffortLabel(std::string_view value)
{
    if (value.empty()) return "未指定";
    if (value == "off" || value == "none") return std::string("关闭 (") + std::string(value) + ")";
    if (value == "minimal") return "极低 (minimal)";
    if (value == "low") return "低 (low)";
    if (value == "medium") return "中 (medium)";
    if (value == "high") return "高 (high)";
    if (value == "xhigh") return "极高 (xhigh)";
    if (value == "max") return "最大 (max)";
    if (value == "ultra") return "超强 (ultra)";
    return std::string(value);
}

std::string prettyPermissionLabel(const AgentInfo* info, std::string_view value)
{
    if (info) {
        for (const auto& opt : info->permissionOptions) {
            if (opt.value == value) return opt.label;
        }
    }
    if (value == "read-only") return "只读 · 询问审批 (read-only)";
    if (value == "workspace-write") return "工作区可写 · 询问审批 (workspace-write)";
    if (value == "workspace-auto") return "工作区可写 · 免审批 (workspace-write + never)";
    if (value == "danger-full-access") return "完全访问 · 免审批（慎用）(danger-full-access)";
    if (value == "default") return "Default（编辑与命令前询问）";
    if (value == "accept-edits") return "Accept edits（自动同意文件编辑）";
    if (value == "auto") return "Auto（自动同意编辑与安全命令）";
    if (value == "plan") return "Plan（仅规划不执行）";
    if (value == "bypass") return "跳过全部权限确认（慎用）";
    if (value == "ask") return "按需弹窗审批 (ask)";
    if (value == "auto-approve") return "自动批准所有工具权限（慎用）";
    return value.empty() ? std::string("未指定") : std::string(value);
}

std::string prettyModelLabel(const AgentInfo* info, std::string_view value)
{
    if (value.empty()) return "未指定（请刷新获取）";
    if (info) {
        for (const auto& opt : info->modelOptions) {
            if (opt.value == value) return opt.label;
        }
    }
    // Pretty-print JSON array model values like ["deepseek-official","deepseek-v4-pro"]
    if (value.size() > 2 && value.front() == '[' && value.back() == ']') {
        const auto parsed = Json::parse(value.begin(), value.end(), nullptr, false);
        if (parsed.is_array() && !parsed.empty() && parsed.back().is_string()) {
            return parsed.back().get<std::string>();
        }
    }
    return std::string(value);
}
} // namespace

void AgentPanel::handleHostEvent(const Json& event)
{
    const auto kind = event.value("kind", "");
    if (kind == "host.ready" || kind == "agent.list") {
        // Preserve previously probed options if the incoming list didn't include them yet
        std::vector<AgentInfo> prevAgents = std::move(agents_);
        agents_.clear();
        if (event.contains("agents") && event["agents"].is_array()) {
            for (const auto& item : event["agents"]) {
                if (!item.is_object()) continue;
                AgentInfo info;
                info.id = item.value("id", "");
                info.label = cleanBackendLabel(item.value("label", info.id));
                info.type = item.value("type", "");
                info.preset = item.value("preset", "");
                info.model = item.value("model", "");
                info.reasoningEffort = item.value("reasoningEffort", "");
                info.permissionMode = item.value("permissionMode", "");
                info.executable = item.value("executable", "");
                info.command = item.value("command", "");
                info.openUrlTemplate = item.value("openUrlTemplate", "");
                info.injectMcp = item.value("injectMcp", true);
                if (item.contains("modelOptions")) info.modelOptions = parseAgentOptions(item["modelOptions"]);
                if (item.contains("effortOptions")) info.effortOptions = parseAgentOptions(item["effortOptions"]);
                if (item.contains("permissionOptions")) info.permissionOptions = parseAgentOptions(item["permissionOptions"]);
                info.defaultModel = item.value("defaultModel", "");
                info.defaultEffort = item.value("defaultEffort", "");
                info.defaultPermission = item.value("defaultPermission", "");
                if (info.modelOptions.empty() && info.effortOptions.empty()) {
                    for (const auto& prev : prevAgents) {
                        if (prev.id == info.id && prev.type == info.type && prev.preset == info.preset) {
                            info.modelOptions = prev.modelOptions;
                            info.effortOptions = prev.effortOptions;
                            if (info.permissionOptions.empty()) info.permissionOptions = prev.permissionOptions;
                            if (info.defaultModel.empty()) info.defaultModel = prev.defaultModel;
                            if (info.defaultEffort.empty()) info.defaultEffort = prev.defaultEffort;
                            if (info.defaultPermission.empty()) info.defaultPermission = prev.defaultPermission;
                            break;
                        }
                    }
                }
                if (item.contains("capabilities") && item["capabilities"].is_object()) {
                    const auto& cap = item["capabilities"];
                    info.capabilities.steer = cap.value("steer", false);
                    info.capabilities.approval = cap.value("approval", false);
                    info.capabilities.workspace = cap.value("workspace", false);
                    info.capabilities.mcp = cap.value("mcp", false);
                    info.capabilities.openUrlTemplate = cap.value("openUrlTemplate", "");
                    info.capabilities.listRemote = cap.value("listRemote", false);
                }
                if (!info.id.empty()) agents_.push_back(std::move(info));
            }
        }
        if (event.contains("detected") && event["detected"].is_object()) {
            const auto& det = event["detected"];
            detectedCodex_ = det.value("codex", false);
            detectedDsh_ = det.value("dsh", false);
            detectedAgy_ = det.value("agy", false);
        }
        defaultWorkAgent_ = event.value("defaultWorkAgent", agents_.empty() ? "" : agents_.front().id);
        defaultVoiceAgent_ = event.value("defaultVoiceAgent", defaultWorkAgent_);
        selectedAgentId_ = defaultWorkAgent_;
        syncSelectionToActiveBackend();
        if (!pendingSelectAgentId_.empty()) {
            if (const auto* added = findAgent(pendingSelectAgentId_)) {
                addingCustomAgent_ = false;
                loadAgentIntoEditor(*added);
                pendingSelectAgentId_.clear();
            }
        } else if (!editAgentOriginalId_.empty() && !findAgent(editAgentOriginalId_)) {
            editAgentOriginalId_.clear();
        }
        return;
    }

    if (kind == "agent.options") {
        const auto id = event.value("id", "");
        if (probingAgentId_.empty() || probingAgentId_ == id) {
            probingOptions_ = false;
            probingAgentId_.clear();
        }
        const auto err = event.value("error", "");
        if (!err.empty()) {
            backendNotice_ = "获取模型列表失败：" + err;
            return;
        }
        for (auto& info : agents_) {
            if (info.id == id) {
                if (event.contains("models")) info.modelOptions = parseAgentOptions(event["models"]);
                if (event.contains("efforts")) info.effortOptions = parseAgentOptions(event["efforts"]);
                if (event.contains("permissions")) info.permissionOptions = parseAgentOptions(event["permissions"]);
                info.defaultModel = event.value("defaultModel", info.modelOptions.empty() ? "" : info.modelOptions.front().value);
                info.defaultEffort = event.value("defaultEffort", info.effortOptions.empty() ? "" : info.effortOptions.front().value);
                info.defaultPermission = event.value("defaultPermission", info.permissionOptions.empty() ? "" : info.permissionOptions.front().value);
                if (editAgentOriginalId_ == id) {
                    if (editAgentModel_.empty() && !info.defaultModel.empty()) {
                        editAgentModel_ = info.defaultModel;
                    }
                    if (editAgentEffort_.empty()) {
                        for (const auto& m : info.modelOptions) {
                            if (m.value == editAgentModel_ && !m.defaultEffort.empty()) {
                                editAgentEffort_ = m.defaultEffort;
                                break;
                            }
                        }
                        if (editAgentEffort_.empty() && !info.defaultEffort.empty()) {
                            editAgentEffort_ = info.defaultEffort;
                        }
                    }
                    if (editAgentPermission_.empty() && !info.defaultPermission.empty()) {
                        editAgentPermission_ = info.defaultPermission;
                    }
                }
                backendNotice_ = "已获取到 " + info.label + " 的 " +
                    std::to_string(info.modelOptions.size()) + " 个可用模型。";
                break;
            }
        }
        return;
    }

    if (kind == "host.error") {
        const auto err = event.value("text", "Agent 服务错误。");
        panelNote_ = err;
        backendNotice_ = err;
        return;
    }

    if (kind == "pet.action") {
        const auto type = event.value("type", "");
        const auto value = event.value("value", "");
        if (!type.empty() && !value.empty()) pendingActions_.push_back(PetAction{type, value});
        return;
    }

    const auto sid = event.value("sessionId", "");
    auto* sess = findSessionById(sid);
    if (!sess) return;

    if (kind == "session.ready") {
        const auto extId = event.value("externalId", "");
        const auto agentId = event.value("agentId", sess->agentId);
        sess->agentId = agentId;
        sess->agentLabel = labelForAgent(agentId);
        if (!extId.empty()) sess->externalId = extId;
        if (const auto url = event.value("openUrl", ""); isSafeExternalUrl(url)) sess->openUrl = url;
        sess->pid = event.value("pid", std::uint32_t{0});
        sessionsDirty_ = true;
    } else if (kind == "session.output") {
        appendLog(*sess, event.value("text", ""));
    } else if (kind == "session.progress") {
        const auto text = event.value("text", "");
        if (!text.empty()) {
            appendLog(*sess, "\n" + text + "\n");
            if (sess->liveBubble.empty()) {
                if (text.find("invoke_subagent") != std::string::npos) {
                    sess->liveBubble = "已派子任务后台处理中…";
                } else {
                    sess->liveBubble = utf8(previewText(cleanDisplayLinks(text), 48));
                }
            }
        }
    } else if (kind == "session.bubble") {
        const auto text = event.value("text", "");
        if (!text.empty()) {
            sess->liveBubble = utf8(previewText(text, 96));
        }
    } else if (kind == "session.reply") {
        const auto bubble = event.value("bubble", "");
        const auto text = !bubble.empty() ? bubble : cleanDisplayLinks(event.value("text", ""));
        if (!text.empty()) {
            const auto preview = previewText(text, 96);
            sess->lastReplyPreview = utf8(preview);
            sessionsDirty_ = true;
        }
    } else if (kind == "session.speakChunk") {
        const auto text = event.value("text", "");
        const auto emotion = event.value("emotion", "calm");
        if (!text.empty()) voice_.enqueueSpeech(text, emotion, true);
    } else if (kind == "session.steered" || kind == "session.steerRejected") {
        sess->steering = false;
        if (kind == "session.steered") {
            appendLog(*sess, "\n你  " + event.value("text", "") + "\n\n");
            if (sess->steeringSpoken) voiceSession_ = sess;
        } else if (sess->steeringSpoken) {
            panelNote_ = event.value("text", "无法追加消息。");
        } else {
            panelNote_ = event.value("text", "无法追加消息。");
            appendLog(*sess, "\n" + panelNote_ + "\n");
            if (prompt_.empty()) {
                prompt_ = event.value("prompt", "");
                openChatDock(sess, /*startListening=*/ false, /*showInputBar=*/ true);
            }
        }
        sess->steeringSpoken = false;
    } else if (kind == "approval.requested") {
        sess->approvals.push_back({event.at("id"), event.value("title", ""), event.value("text", "")});
        if (sess->state != AgentState::stopping) {
            sess->updateState(AgentState::waiting);
            if (!(settingsOpen_ && selected_ == sess)) sess->unread = true;
            sessionsDirty_ = true;
        }
    } else if (kind == "approval.resolved") {
        std::erase_if(sess->approvals, [&](const auto& a) { return a.id == event.at("id"); });
        if (sess->approvals.empty() && sess->state == AgentState::waiting) {
            sess->updateState(AgentState::running);
            sessionsDirty_ = true;
        }
    } else if (kind == "session.status") {
        const auto next = parseState(event.value("state", ""));
        if (next == AgentState::starting || next == AgentState::running || next == AgentState::waiting) {
            if (sess->state != AgentState::stopping) {
                sess->updateState(next);
                if (next == AgentState::waiting && !(settingsOpen_ && selected_ == sess)) sess->unread = true;
                sessionsDirty_ = true;
            }
        } else if (next == AgentState::completed || next == AgentState::failed || next == AgentState::interrupted) {
            const auto msg = event.value("text", "");
            if (!msg.empty()) appendLog(*sess, "\n" + msg + "\n");
            sess->updateState(next);
            appendLog(*sess, "\n" + utf8(statusText(sess->state)) + "\n");
            sess->approvals.clear();
            sess->steering = sess->steeringSpoken = false;
            sess->liveBubble.clear();
            if ((next == AgentState::completed || next == AgentState::failed) &&
                !(settingsOpen_ && selected_ == sess)) {
                sess->unread = true;
            }
            memoryDirty_ = true; // agent may have saved/forgotten memory via MCP
            sessionsDirty_ = true;
            if ((next == AgentState::completed || next == AgentState::interrupted) && !sess->queuedPrompt.empty()) {
                const auto queued = std::exchange(sess->queuedPrompt, {});
                const bool queuedSpoken = std::exchange(sess->queuedSpoken, false);
                try {
                    startTurn(queued, sess, queuedSpoken);
                } catch (const std::exception& e) {
                    panelNote_ = e.what();
                }
            }
        }
    }
}

void AgentPanel::drainLocalServer()
{
    for (const auto& cmd : localServer_.drainControls()) {
        if (!cmd.pose.empty()) pendingActions_.push_back(PetAction{"motion", cmd.pose});
        if (!cmd.outfit.empty()) pendingActions_.push_back(PetAction{"outfit", cmd.outfit});
        if (!cmd.speakText.empty()) {
            voice_.enqueueSpeech(cmd.speakText, cmd.speakEmotion.empty() ? "calm" : cmd.speakEmotion, true);
        }
        if (!cmd.bubble.empty()) {
            auto text = previewText(cmd.bubble, 96);
            if (!text.empty()) {
                controlBubble_ = std::move(text);
                controlBubbleUntil_ = Clock::now() + std::chrono::seconds(8);
            }
        }
    }
    for (const auto& ev : localServer_.drainEvents()) {
        mergeObservedEvent(ev);
    }
}

void AgentPanel::mergeObservedEvent(const ObservedSessionEvent& ev)
{
    if (ev.externalId.empty()) return;
    const auto state = parseState(ev.state);
    const auto nowMs = unixMillisNow();
    const auto updatedMs = ev.updatedMs > 0 ? ev.updatedMs : nowMs;
    const auto ttlMs = ev.ttlMs > 0 ? ev.ttlMs : std::int64_t{600000};

    // Deduplicate across managed and observed sessions by (agentId, externalId)
    Session* existing = findSessionByExternal(ev.agent, ev.externalId);
    if (existing) {
        if (!ev.title.empty() && !existing->customTitle) existing->title = ev.title;
        if (!ev.workspace.empty()) existing->workspace = ev.workspace;
        if (isSafeExternalUrl(ev.openUrl)) existing->openUrl = ev.openUrl;
        if (ev.pid != 0) existing->pid = ev.pid;
        existing->ttlMs = ttlMs;
        existing->updatedAt = std::max(existing->updatedAt, updatedMs);
        if (existing->origin == "observed" || !existing->active()) {
            const auto prev = existing->state;
            existing->updateState(state);
            if ((state == AgentState::completed || state == AgentState::failed || state == AgentState::waiting) &&
                prev != state && !(settingsOpen_ && selected_ == existing)) {
                existing->unread = true;
            }
        }
        sessionsDirty_ = true;
        return;
    }

    // Ignore already expired or dead observed events
    if (state == AgentState::idle) return;
    if (nowMs - updatedMs > std::max<std::int64_t>(ttlMs, 24 * 60 * 60 * 1000)) return;
    if (ev.pid != 0 && (state == AgentState::running || state == AgentState::waiting) &&
        !LocalServer::isProcessAlive(ev.pid)) {
        return;
    }

    auto sess = std::make_unique<Session>();
    sess->id = generateSessionId();
    sess->agentId = ev.agent.empty() ? "external" : ev.agent;
    sess->agentLabel = labelForAgent(sess->agentId);
    sess->externalId = ev.externalId;
    sess->mode = ev.workspace.empty() ? "companion" : "workspace";
    sess->origin = "observed";
    sess->workspace = ev.workspace;
    sess->title = !ev.title.empty() ? ev.title :
        (!ev.workspace.empty() ? utf8(fs::path(wide(ev.workspace)).filename().native()) : ev.externalId.substr(0, 12));
    if (isSafeExternalUrl(ev.openUrl)) sess->openUrl = ev.openUrl;
    sess->state = state;
    sess->pid = ev.pid;
    sess->ttlMs = ttlMs;
    sess->createdAt = sess->updatedAt = updatedMs;
    sess->changedAt = Clock::now();
    if (state == AgentState::completed || state == AgentState::failed || state == AgentState::waiting)
        sess->unread = true;
    sessions_.push_back(std::move(sess));
    sessionsDirty_ = true;
}

void AgentPanel::pollLegacyEventFiles()
{
    const auto now = Clock::now();
    if (now < nextLegacyScan_) return;
    nextLegacyScan_ = now + std::chrono::milliseconds(1500);
    const auto utc = unixMillisNow();

    for (const auto& folder : legacyEventFolders_) {
        std::error_code ec;
        if (!fs::is_directory(folder, ec)) continue;
        for (fs::directory_iterator it(folder, ec); !ec && it != fs::directory_iterator{}; it.increment(ec)) {
            if (it->path().extension() != L".json") continue;
            std::ifstream in(it->path(), std::ios::binary);
            if (!in) continue;
            const auto doc = Json::parse(in, nullptr, false);
            if (!doc.is_object()) continue;
            try {
                ObservedSessionEvent ev;
                ev.agent = doc.value("agent", doc.value("agentId", "external"));
                ev.externalId = doc.value("externalId", doc.value("session", ""));
                ev.title = doc.value("title", "");
                ev.state = doc.value("state", "idle");
                ev.workspace = doc.value("workspace", "");
                ev.openUrl = doc.value("openUrl", "");
                ev.pid = doc.value("pid", std::uint32_t{0});
                ev.ttlMs = doc.value("ttlMs", std::int64_t{600000});
                ev.updatedMs = doc.value("updatedMs", std::int64_t{0});
                if (!ev.externalId.empty() && ev.updatedMs > 0 && utc - ev.updatedMs < 24 * 60 * 60 * 1000) {
                    mergeObservedEvent(ev);
                }
            } catch (...) {}
        }
    }
}

void AgentPanel::sweepExpiredObservedSessions()
{
    const auto now = Clock::now();
    if (now < nextObservedSweep_) return;
    nextObservedSweep_ = now + std::chrono::milliseconds(1000);
    const auto utc = unixMillisNow();

    for (const auto& s : sessions_) {
        if (s->origin != "observed" || !s->active()) continue;
        const bool pidDead = (s->pid != 0) && !LocalServer::isProcessAlive(s->pid);
        const bool ttlExpired = (s->ttlMs > 0) && (utc - s->updatedAt > s->ttlMs);
        if (pidDead || ttlExpired) {
            s->updateState(AgentState::interrupted);
            sessionsDirty_ = true;
        }
    }
}

void AgentPanel::refreshDisplayState()
{
    const auto now = Clock::now();
    const Session* latest = nullptr;
    for (const auto& s : sessions_) {
        if (!s->active() && now - s->changedAt >= std::chrono::seconds(8)) continue;
        if (s->state == AgentState::idle) continue;
        if (!latest || activityPriority(s->state) > activityPriority(latest->state) ||
            (activityPriority(s->state) == activityPriority(latest->state) && s->changedAt > latest->changedAt)) {
            latest = s.get();
        }
    }

    const auto nextState = latest ? latest->state : AgentState::idle;
    std::wstring text;
    if (!controlBubble_.empty() && now < controlBubbleUntil_) {
        text = controlBubble_;
    } else {
        controlBubble_.clear();
        if (latest) {
            text = std::wstring(statusText(nextState));
            if (nextState == AgentState::running && !latest->liveBubble.empty()) {
                if (auto live = previewText(latest->liveBubble, 96); !live.empty())
                    text = std::move(live);
            } else if (nextState == AgentState::completed && !latest->lastReplyPreview.empty()) {
                if (auto preview = previewText(latest->lastReplyPreview, 96); !preview.empty())
                    text = std::move(preview);
            }
        }
    }

    if (nextState != displayedState_) {
        displayedState_ = nextState;
        displayedSince_ = now;
    }
    if (bubble_ != text) {
        bubble_ = std::move(text);
        ++revision_;
    }
}

double AgentPanel::stateAge() const
{
    return std::chrono::duration<double>(Clock::now() - displayedSince_).count();
}

std::vector<PetAction> AgentPanel::takeActions()
{
    return std::exchange(pendingActions_, {});
}

void AgentPanel::startWorkspacePicker()
{
    if (pickerActive_.load()) {
        if (HWND staOwner = pickerOwner_.load()) {
            HWND popup = GetLastActivePopup(staOwner);
            if (popup) SetForegroundWindow(popup);
        }
        return;
    }
    if (pickerThread_.joinable()) pickerThread_.join();
    pickerDone_.store(false);
    pickerActive_.store(true);
    {
        std::lock_guard lock(pickerMutex_);
        pickedWorkspace_.clear();
        pickerError_.clear();
    }

    const HWND ref = controls_.handle() ? controls_.handle() : avatar_;
    const bool topmost = ref && (GetWindowLongPtrW(ref, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    POINT anchor{0, 0};
    if (ref) {
        RECT r{};
        if (GetWindowRect(ref, &r)) anchor = {(r.left + r.right) / 2, (r.top + r.bottom) / 2};
    }

    pickerThread_ = std::thread([this, topmost, anchor] {
        fs::path chosen;
        std::string err;
        try {
            chosen = pickWorkspaceDialogSta(topmost, anchor, pickerOwner_);
        } catch (const std::exception& e) {
            err = e.what();
        } catch (...) {
            err = "无法打开项目目录选择器。";
        }
        {
            std::lock_guard lock(pickerMutex_);
            pickedWorkspace_ = std::move(chosen);
            pickerError_ = std::move(err);
        }
        pickerDone_.store(true);
    });
}

void AgentPanel::pollWorkspacePicker()
{
    if (!pickerDone_.exchange(false)) return;
    if (pickerThread_.joinable()) pickerThread_.join();
    pickerActive_.store(false);
    fs::path chosen;
    std::string err;
    {
        std::lock_guard lock(pickerMutex_);
        chosen = std::move(pickedWorkspace_);
        err = std::move(pickerError_);
    }
    if (!err.empty()) {
        panelNote_ = std::move(err);
    } else if (!chosen.empty()) {
        workspace_ = utf8(chosen.native());
        workModeEnabled_ = true;
        sessionsDirty_ = true;
    }
}

void AgentPanel::tick()
{
    try {
        pollWorkspacePicker();
        drainLocalServer();
        pollLegacyEventFiles();
        sweepExpiredObservedSessions();
        drainHostEvents();

        if (host_.exists() && hostConfigDirty_) {
            try { syncHostConfig(); } catch (...) {}
        }

        const auto voiceRes = voice_.tick(controlsEnabled_);
        if (!voiceRes.error.empty()) panelNote_ = voiceRes.error;
        if (voiceRes.fastAction) {
            pendingActions_.push_back(*voiceRes.fastAction);
            controlBubble_ = fastCommandBubbleText(*voiceRes.fastAction);
            controlBubbleUntil_ = Clock::now() + std::chrono::seconds(4);
            if (speech_) {
                if (voiceRes.fastAction->type == "outfit") speech_->outfitChanged();
            }
        } else if (!voiceRes.transcript.empty()) {
            if (inputBarOpen_ || voiceMode_ == VoiceSendMode::manual) {
                inputBarOpen_ = true;
                if (prompt_.empty()) prompt_ = voiceRes.transcript;
                else prompt_ += " " + voiceRes.transcript;
                pendingVoiceEdit_ = true;
                if (!voice_.micMuted()) voice_.toggleMicMute();
                focusPrompt_ = true;
                controls_.showOverlay(true);
            } else {
                try {
                    startTurn(voiceRes.transcript, voiceSession_, !voice_.speakerMuted());
                } catch (const std::exception& e) {
                    panelNote_ = e.what();
                }
            }
        }

        if (controls_.takeDeactivated()) {
            dockPopup_ = DockPopup::none;
        }

        if (sessionsDirty_) saveSessions();
        refreshDisplayState();

        auto action = Action::none;
        controls_.draw([&] { action = drawControls(); });
        apply(action);
    } catch (const std::exception& e) {
        panelNote_ = e.what();
    }
}

AgentPanel::Action AgentPanel::drawControls()
{
    auto action = Action::none;
    const auto scale = controls_.scale();
    const bool attention = hasPendingAttention();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 winSize = ImGui::GetIO().DisplaySize;
    const float padX = 10.f * scale;
    const float padY = 9.f * scale;

    // --- Single-State Unified 7-Slot Pill ---
    // Top row:    [ Mic | Orb | Speaker | Input(Edit) | Backend | History | Gear ]
    // Second row (when input bar open): [ [<Backend>] 开始新聊天 / 继续 · xxx   (↑) ]
    // Bottom card (when Backend or History picker open)
    const float rowH = 38.f * scale;
    const float topMinY = padY;
    const float topMaxY = topMinY + rowH;
    const float topMidY = (topMinY + topMaxY) * 0.5f;
    const float mainPillW = 346.f * scale;
    const float topStartX = (winSize.x - mainPillW) * 0.5f;

    const ImVec2 pillMin{topStartX, topMinY};
    const ImVec2 pillMax{pillMin.x + mainPillW, topMaxY};
    drawPillCapsule(draw, pillMin, pillMax, scale);

    const float s1 = pillMin.x + mainPillW * 0.135f;
    const float s2 = pillMin.x + mainPillW * 0.305f;
    const float s3 = pillMin.x + mainPillW * 0.440f;
    const float s4 = pillMin.x + mainPillW * 0.575f;
    const float s5 = pillMin.x + mainPillW * 0.710f;
    const float s6 = pillMin.x + mainPillW * 0.845f;
    const float divH = 16.f * scale;
    for (const float dx : {s1, s2, s3, s4, s5, s6}) {
        draw->AddLine({dx, topMidY - divH * 0.5f}, {dx, topMidY + divH * 0.5f},
            IM_COL32(255, 255, 255, 30), 1.0f * scale);
    }

    const bool micLive = voice_.active() && !voice_.micMuted();
    if (pillSlotButton("##micToggle", micLive ? Icon::mic : Icon::micMuted,
            pillMin, {s1, pillMax.y}, scale, micLive, false)) {
        action = Action::toggleMic;
    }

    const bool speaking = speech_ && speech_->dialoguePlaying();
    const bool listening = micLive && (voice_.recording() || voice_.note() == "正在听");
    const ImVec2 orbCenter{(s1 + s2) * 0.5f, topMidY};
    if (voiceOrbButton("##voiceOrb", orbCenter, 13.5f * scale, scale, listening, speaking)) {
        action = micLive ? Action::endVoice : Action::toggleMic;
    }

    if (pillSlotButton("##speaker", voice_.speakerMuted() ? Icon::muted : Icon::speaker,
            {s2, pillMin.y}, {s3, pillMax.y}, scale, false, false)) {
        action = Action::mute;
    }

    if (pillSlotButton("##voiceManualToggle", Icon::edit,
            {s3, pillMin.y}, {s4, pillMax.y}, scale, inputBarOpen_, false)) {
        action = Action::toggleVoiceManual;
    }

    const Icon activeBackendIcon = iconForAgent(findAgent(defaultWorkAgent_), defaultWorkAgent_);
    if (pillSlotButton("##backendPickerToggle", activeBackendIcon,
            {s4, pillMin.y}, {s5, pillMax.y}, scale, dockPopup_ == DockPopup::backend, false)) {
        action = Action::toggleBackendPicker;
    }

    Session* activeTarget = voiceSession_ ? voiceSession_ : followUp_;
    const bool historyHighlighted = (dockPopup_ == DockPopup::history) || (activeTarget != nullptr);
    if (pillSlotButton("##voiceHistoryToggle", Icon::history,
            {s5, pillMin.y}, {s6, pillMax.y}, scale, historyHighlighted, false)) {
        action = Action::toggleHistoryPicker;
    }

    if (pillSlotButton("##gear", Icon::gear,
            {s6, pillMin.y}, pillMax, scale, settingsOpen_, attention)) {
        action = Action::openSettings;
    }

    float bottomEdgeY = topMaxY;
    if (inputBarOpen_) {
        const float botH = 42.f * scale;
        const float botMinY = topMaxY + 10.f * scale;
        const float botMaxY = botMinY + botH;
        bottomEdgeY = botMaxY;
        const ImVec2 botMin{padX, botMinY};
        const ImVec2 botMax{winSize.x - padX, botMaxY};
        drawPillCapsule(draw, botMin, botMax, scale);

        const float botMidY = (botMin.y + botMax.y) * 0.5f;
        const float sendR = 14.0f * scale;
        const bool empty = prompt_.find_first_not_of(" \t\r\n") == std::string::npos;
        const ImVec2 sendCenter{botMax.x - botH * 0.5f, botMidY};
        const ImU32 sendIdle = empty ? IM_COL32(94, 62, 86, 220) : IM_COL32(232, 64, 114, 255);
        const ImU32 sendHover = empty ? IM_COL32(106, 70, 96, 220) : IM_COL32(246, 84, 132, 255);
        const ImU32 sendGlyph = empty ? IM_COL32(180, 152, 174, 210) : IM_COL32(255, 252, 254, 255);
        if (circleIconButton("##voiceSend", Icon::send, sendCenter, sendR, scale, sendIdle, sendHover, sendGlyph) && !empty) {
            action = Action::start;
        }

        const float inputLeft = botMin.x + 16.f * scale;
        const float inputRight = sendCenter.x - sendR - 8.f * scale;
        const float inputW = std::max(40.f, inputRight - inputLeft);
        const float lineH = ImGui::GetFontSize();
        ImGui::SetCursorScreenPos({inputLeft, botMidY - lineH * 0.5f - 4.f * scale});
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4{0, 0, 0, 0});
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4{0, 0, 0, 0});
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4{0, 0, 0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{2.f * scale, 4.f * scale});
        ImGui::SetNextItemWidth(inputW);
        if (std::exchange(focusPrompt_, false)) ImGui::SetKeyboardFocusHere();

        const std::string backendTag = defaultWorkAgent_.empty() ? "" : ("[" + labelForAgent(defaultWorkAgent_) + "] ");
        std::string hint;
        if (voice_.note() == "正在转写") {
            hint = "正在转写…";
        } else if (voice_.note().starts_with("正在加载")) {
            hint = voice_.note();
        } else if (pendingVoiceEdit_) {
            hint = backendTag + "修改转写内容后按 Enter 发送";
        } else if (activeTarget) {
            hint = backendTag + "继续 · " + activeTarget->title;
        } else if (workModeEnabled_ && !workspace_.empty()) {
            const auto wsName = utf8(fs::path(wide(workspace_)).filename().native());
            hint = backendTag + "工作 · " + (wsName.empty() ? workspace_ : wsName);
        } else {
            hint = backendTag + "输入消息或开麦说话，Enter 发送";
        }
        const bool submitted = ImGui::InputTextWithHint("##voiceTask", hint.c_str(), &prompt_,
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
        if (submitted && !empty) action = Action::start;
    }

    if (dockPopup_ == DockPopup::backend) {
        drawBackendPickerCard(bottomEdgeY + 8.f * scale, scale);
    } else if (dockPopup_ == DockPopup::history) {
        drawHistoryPickerCard(bottomEdgeY + 8.f * scale, scale);
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (dockPopup_ != DockPopup::none) dockPopup_ = DockPopup::none;
        else if (inputBarOpen_) inputBarOpen_ = false;
        else action = Action::endVoice;
    }
    return action;
}

void AgentPanel::drawBackendPickerCard(float topY, float scale)
{
    tryEnsureHost();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 winSize = ImGui::GetIO().DisplaySize;
    const float padX = 10.f * scale;
    const float padY = 9.f * scale;
    const ImVec2 cardMin{padX, topY};
    const ImVec2 cardMax{winSize.x - padX, std::max(topY + 60.f * scale, winSize.y - padY)};
    const float rounding = 16.f * scale;

    drawPillShadow(draw, cardMin, cardMax, rounding, scale);
    draw->AddRectFilled(cardMin, cardMax, IM_COL32(31, 34, 43, 252), rounding);
    draw->AddRect(cardMin, cardMax, IM_COL32(255, 255, 255, 24), rounding, 0, 1.0f * scale);

    const float innerPad = 8.f * scale;
    const ImVec2 childPos{cardMin.x + innerPad, cardMin.y + innerPad};
    const ImVec2 childSize{
        std::max(40.f, (cardMax.x - cardMin.x) - innerPad * 2.f),
        std::max(30.f, (cardMax.y - cardMin.y) - innerPad * 2.f),
    };

    ImGui::SetCursorScreenPos(childPos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4{0, 0, 0, 0});
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4{0.91f, 0.25f, 0.45f, 0.22f});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4{1.0f, 1.0f, 1.0f, 0.10f});
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4{0.91f, 0.25f, 0.45f, 0.34f});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{6.f * scale, 4.f * scale});

    if (ImGui::BeginChild("##dockBackendList", childSize, ImGuiChildFlags_None)) {
        ImGui::TextDisabled("选择 Agent 后端");
        ImGui::Separator();
        if (agents_.empty()) {
            ImGui::TextDisabled("正在加载后端列表…");
        } else {
            auto* listDraw = ImGui::GetWindowDrawList();
            for (const auto& info : agents_) {
                ImGui::PushID(info.id.c_str());
                const bool isCurrent = (info.id == defaultWorkAgent_);
                const float rowH = 26.f * scale;
                const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                const float rowW = ImGui::GetContentRegionAvail().x;
                if (ImGui::Selectable("##backendRow", isCurrent, 0, {rowW, rowH})) {
                    if (!isCurrent) setDefaultAgents(info.id, info.id);
                    dockPopup_ = DockPopup::none;
                    if (inputBarOpen_) focusPrompt_ = true;
                }
                const float midY = rowMin.y + rowH * 0.5f;
                const ImU32 glyphCol = isCurrent ? IM_COL32(252, 118, 158, 255) : IM_COL32(226, 230, 240, 240);
                drawGlyph(listDraw, iconForAgent(&info, info.id),
                    {rowMin.x + 14.f * scale, midY}, 0.62f * scale, glyphCol, IM_COL32(31, 34, 43, 252));

                std::string text = info.label;
                if (!info.model.empty()) text += "  ·  " + prettyModelLabel(&info, info.model);
                const float textY = midY - ImGui::GetFontSize() * 0.5f;
                const float textLeft = rowMin.x + 28.f * scale;
                const float textRight = rowMin.x + rowW - (isCurrent ? 22.f * scale : 8.f * scale);
                listDraw->PushClipRect({textLeft, rowMin.y}, {textRight, rowMin.y + rowH}, true);
                listDraw->AddText({textLeft, textY},
                    isCurrent ? IM_COL32(255, 255, 255, 255) : IM_COL32(226, 230, 240, 235),
                    text.c_str());
                listDraw->PopClipRect();
                if (isCurrent) {
                    listDraw->AddCircleFilled({rowMin.x + rowW - 10.f * scale, midY}, 3.2f * scale,
                        IM_COL32(252, 118, 158, 255), 14);
                }
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
}

void AgentPanel::drawHistoryPickerCard(float topY, float scale)
{
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 winSize = ImGui::GetIO().DisplaySize;
    const float padX = 10.f * scale;
    const float padY = 9.f * scale;
    const ImVec2 cardMin{padX, topY};
    const ImVec2 cardMax{winSize.x - padX, std::max(topY + 60.f * scale, winSize.y - padY)};
    const float rounding = 16.f * scale;

    drawPillShadow(draw, cardMin, cardMax, rounding, scale);
    draw->AddRectFilled(cardMin, cardMax, IM_COL32(31, 34, 43, 252), rounding);
    draw->AddRect(cardMin, cardMax, IM_COL32(255, 255, 255, 24), rounding, 0, 1.0f * scale);

    const float innerPad = 8.f * scale;
    const ImVec2 childPos{cardMin.x + innerPad, cardMin.y + innerPad};
    const ImVec2 childSize{
        std::max(40.f, (cardMax.x - cardMin.x) - innerPad * 2.f),
        std::max(30.f, (cardMax.y - cardMin.y) - innerPad * 2.f),
    };

    ImGui::SetCursorScreenPos(childPos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4{0, 0, 0, 0});
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4{0.91f, 0.25f, 0.45f, 0.22f});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4{1.0f, 1.0f, 1.0f, 0.10f});
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4{0.91f, 0.25f, 0.45f, 0.34f});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{6.f * scale, 4.f * scale});

    if (ImGui::BeginChild("##dockHistoryList", childSize, ImGuiChildFlags_None)) {
        auto* listDraw = ImGui::GetWindowDrawList();
        Session* currentTarget = voiceSession_ ? voiceSession_ : followUp_;
        const bool isNewChat = (currentTarget == nullptr);
        const std::string backendName = defaultWorkAgent_.empty() ? "" : (" · " + labelForAgent(defaultWorkAgent_));
        const std::string newLabel = (isNewChat ? "●  + 开始新聊天" : "    + 开始新聊天") + backendName;
        if (ImGui::Selectable(newLabel.c_str(), isNewChat, 0, {0, 24.f * scale})) {
            followUp_ = nullptr;
            voiceSession_ = nullptr;
            dockPopup_ = DockPopup::none;
            if (inputBarOpen_) focusPrompt_ = true;
        }
        ImGui::Separator();

        std::size_t shown = 0;
        for (auto it = sessions_.rbegin(); it != sessions_.rend(); ++it) {
            auto* s = it->get();
            if (s->origin != "managed" && s->externalId.empty()) continue;
            ++shown;
            ImGui::PushID(s);
            const bool isSelected = (currentTarget == s);
            const float rowH = 26.f * scale;
            const ImVec2 rowMin = ImGui::GetCursorScreenPos();
            const float rowW = ImGui::GetContentRegionAvail().x;
            if (ImGui::Selectable("##histRow", isSelected, 0, {rowW, rowH})) {
                // Keep active backend visually & logically synced with the selected historical session
                if (!s->agentId.empty() && s->agentId != defaultWorkAgent_ && findAgent(s->agentId)) {
                    setDefaultAgents(s->agentId, s->agentId);
                }
                followUp_ = s;
                voiceSession_ = s;
                selected_ = s;
                ensureLogLoaded(*s);
                markViewed(s);
                dockPopup_ = DockPopup::none;
                if (inputBarOpen_) focusPrompt_ = true;
            }

            const float midY = rowMin.y + rowH * 0.5f;
            const float fontH = ImGui::GetFontSize();
            const std::string badgeText = cleanBackendLabel(
                !s->agentLabel.empty() ? s->agentLabel : labelForAgent(s->agentId));
            const ImVec2 badgeTextSz = ImGui::CalcTextSize(badgeText.c_str());
            const float badgePadX = 6.f * scale;
            const float badgePadY = 2.f * scale;
            const float badgeW = badgeTextSz.x + badgePadX * 2.f;
            const float badgeH = std::min(rowH - 4.f * scale, badgeTextSz.y + badgePadY * 2.f);
            const ImVec2 badgeMin{rowMin.x + rowW - badgeW - 4.f * scale, midY - badgeH * 0.5f};
            const ImVec2 badgeMax{badgeMin.x + badgeW, badgeMin.y + badgeH};

            const ImU32 badgeBg = isSelected ? IM_COL32(232, 64, 114, 58) : IM_COL32(255, 255, 255, 18);
            const ImU32 badgeCol = isSelected ? IM_COL32(255, 168, 198, 255) : IM_COL32(178, 186, 204, 225);
            listDraw->AddRectFilled(badgeMin, badgeMax, badgeBg, badgeH * 0.5f);
            listDraw->AddText({badgeMin.x + badgePadX, midY - badgeTextSz.y * 0.5f}, badgeCol, badgeText.c_str());

            const std::string prefix = isSelected ? "●  " : (s->unread ? "◆  " : "    ");
            const std::string title = prefix + (s->title.empty() ? "历史会话" : s->title);
            const float textLeft = rowMin.x + 6.f * scale;
            const float textRight = std::max(textLeft + 20.f * scale, badgeMin.x - 8.f * scale);
            listDraw->PushClipRect({textLeft, rowMin.y}, {textRight, rowMin.y + rowH}, true);
            listDraw->AddText({textLeft, midY - fontH * 0.5f},
                isSelected ? IM_COL32(255, 255, 255, 255) : IM_COL32(226, 230, 240, 235),
                title.c_str());
            listDraw->PopClipRect();
            ImGui::PopID();
        }
        if (shown == 0) {
            ImGui::TextDisabled("暂无历史会话");
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
}

AgentPanel::Action AgentPanel::drawActivitySessionsTab(float scale)
{
    auto action = Action::none;

    // Single unified Agent backend selector (applies to both text and voice immediately)
    if (!agents_.empty()) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Agent 后端");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220 * scale);
        const std::string preview = labelForAgent(defaultWorkAgent_);
        if (ImGui::BeginCombo("##activeAgentCombo", preview.c_str())) {
            for (const auto& info : agents_) {
                const bool sel = (info.id == defaultWorkAgent_);
                const std::string itemLabel = info.label + "##" + info.id;
                if (ImGui::Selectable(itemLabel.c_str(), sel) && !sel) {
                    setDefaultAgents(info.id, info.id);
                }
            }
            ImGui::EndCombo();
        }
    }

    // Explicit mode toggle + remembered project directory inside Settings -> Agent
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("对话模式");
    ImGui::SameLine();
    if (ImGui::RadioButton("陪伴模式（日常聊天）", !workModeEnabled_)) action = Action::setModeCompanion;
    ImGui::SameLine();
    if (ImGui::RadioButton("工作模式（项目开发）", workModeEnabled_)) action = Action::setModeWorkspace;

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("工作项目");
    ImGui::SameLine();
    if (workspace_.empty()) {
        ImGui::TextDisabled("尚未选择目录");
    } else {
        if (workModeEnabled_) {
            ImGui::TextUnformatted(utf8(previewText(workspace_, 46)).c_str());
        } else {
            ImGui::TextDisabled("%s（已记住，切回工作模式生效）", utf8(previewText(workspace_, 34)).c_str());
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", workspace_.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("选择项目…")) action = Action::pickWorkspace;
    if (!workspace_.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("清除")) action = Action::clearWorkspace;
    }
    ImGui::Separator();
    ImGui::Spacing();

    const bool hasInactive = std::any_of(sessions_.begin(), sessions_.end(),
        [](const auto& s) { return !s->active(); });
    if (!sessions_.empty()) {
        ImGui::SetNextItemWidth(-(hasInactive ? 176.f : 96.f) * scale);
        const auto selectedTitle = selected_
            ? ((selected_->unread ? "● " : "") + selected_->title + "  ·  " +
               cleanBackendLabel(!selected_->agentLabel.empty() ? selected_->agentLabel : labelForAgent(selected_->agentId)))
            : std::string("选择会话");
        if (ImGui::BeginCombo("##sessions", selectedTitle.c_str())) {
            for (auto it = sessions_.rbegin(); it != sessions_.rend(); ++it) {
                auto* s = it->get();
                ImGui::PushID(s);
                const std::string bName = cleanBackendLabel(!s->agentLabel.empty() ? s->agentLabel : labelForAgent(s->agentId));
                const std::string label = (s->unread ? "● " : "") +
                    s->title + "  ·  " + utf8(statusText(s->state)) + "  [" + bName + "]";
                if (ImGui::Selectable(label.c_str(), selected_ == s)) {
                    if (!s->agentId.empty() && s->agentId != defaultWorkAgent_ && findAgent(s->agentId)) {
                        setDefaultAgents(s->agentId, s->agentId);
                    }
                    selected_ = s;
                    followUp_ = s;
                    voiceSession_ = s;
                    if (renamingSessionId_ != s->id) renamingSessionId_.clear();
                    ensureLogLoaded(*s);
                    markViewed(s);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("新会话")) action = Action::newTask;
    if (hasInactive) {
        ImGui::SameLine();
        if (ImGui::Button("清空历史")) action = Action::clearSessions;
    }

    if (selected_) {
        if (!selected_->workspace.empty()) ImGui::TextDisabled("%s", selected_->workspace.c_str());
        ImGui::TextUnformatted(utf8(statusText(selected_->state)).c_str());
        ImGui::SameLine();
        const std::string selBackend = cleanBackendLabel(!selected_->agentLabel.empty() ? selected_->agentLabel : labelForAgent(selected_->agentId));
        ImGui::TextDisabled("· %s · %s", selBackend.c_str(),
            selected_->mode == "workspace" ? "工作模式" : "陪伴模式");

        if (selected_->active() && selected_->origin == "managed") {
            ImGui::SameLine();
            ImGui::BeginDisabled(selected_->state == AgentState::stopping);
            if (ImGui::Button("停止")) action = Action::stop;
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::Button("重命名")) {
            if (renamingSessionId_ == selected_->id) {
                renamingSessionId_.clear();
            } else {
                renamingSessionId_ = selected_->id;
                renameTitleBuf_ = selected_->title;
                focusRenameInput_ = true;
            }
        }
        if (isSafeExternalUrl(selected_->openUrl)) {
            ImGui::SameLine();
            if (ImGui::Button("在外部打开")) {
                const auto url = wide(selected_->openUrl);
                ShellExecuteW(avatar_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }
        if (!selected_->active()) {
            ImGui::SameLine();
            if (ImGui::Button("删除")) action = Action::deleteSession;
        }
        if (renamingSessionId_ == selected_->id) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("新标题");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-126 * scale);
            if (focusRenameInput_) {
                ImGui::SetKeyboardFocusHere();
                focusRenameInput_ = false;
            }
            const bool enterCommit = ImGui::InputTextWithHint(
                "##renameSessionTitle", "输入新的会话标题…",
                &renameTitleBuf_, ImGuiInputTextFlags_EnterReturnsTrue);
            const bool escCancel = ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape);
            ImGui::SameLine();
            const bool saveClick = primaryButton("保存", 54 * scale);
            ImGui::SameLine();
            const bool cancelClick = ImGui::Button("取消", {54 * scale, 0});
            if (enterCommit || saveClick) {
                const auto trimmed = trimWhitespace(renameTitleBuf_);
                if (!trimmed.empty()) {
                    selected_->title = trimmed;
                    selected_->customTitle = true;
                    saveSessions();
                }
                renamingSessionId_.clear();
            } else if (escCancel || cancelClick) {
                renamingSessionId_.clear();
            }
        }
    }

    if (!panelNote_.empty()) ImGui::TextWrapped("%s", panelNote_.c_str());
    ImGui::Separator();

    if (!selected_) {
        ImGui::TextDisabled("暂无会话记录。点击底栏 Chat 图标即可开始新对话。");
        return action;
    }

    if (!selected_->approvals.empty()) {
        auto& approval = selected_->approvals.front();
        ImGui::TextUnformatted(approval.title.c_str());
        if (!approval.details.empty()) {
            if (ImGui::BeginChild("##approvalDetails", {0, ImGui::GetTextLineHeightWithSpacing() * 4},
                    ImGuiChildFlags_Borders)) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextUnformatted(approval.details.c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndChild();
        }
        ImGui::BeginDisabled(approval.answered || selected_->state == AgentState::stopping);
        if (primaryButton("批准这一次")) action = Action::accept;
        ImGui::SameLine();
        if (ImGui::Button("拒绝")) action = Action::decline;
        ImGui::EndDisabled();
        ImGui::Separator();
    }

    ensureLogLoaded(*selected_);
    const float logH = std::max(ImGui::GetContentRegionAvail().y, 240.f * scale);
    if (ImGui::BeginChild("##agentLog", {0, logH}, ImGuiChildFlags_Borders)) {
        ImGui::PushTextWrapPos(0);
        if (!selected_->log.empty()) {
            const auto cleanedLog = cleanDisplayLinks(selected_->log);
            ImGui::TextUnformatted(cleanedLog.c_str());
        } else if (!selected_->lastReplyPreview.empty()) {
            const auto cleanedPreview = cleanDisplayLinks(selected_->lastReplyPreview);
            ImGui::TextUnformatted(cleanedPreview.c_str());
        } else {
            ImGui::TextDisabled("暂无日志输出。");
        }
        ImGui::PopTextWrapPos();
        if (selected_->scroll) {
            ImGui::SetScrollHereY(1.f);
            selected_->scroll = false;
        }
    }
    ImGui::EndChild();
    return action;
}

void AgentPanel::setDefaultAgents(const std::string& workId, const std::string& voiceId)
{
    try {
        ensureHost();
        host_.write({
            {"op", "agent.setDefaults"},
            {"defaultWorkAgent", workId},
            {"defaultVoiceAgent", voiceId},
        });
        defaultWorkAgent_ = workId;
        defaultVoiceAgent_ = voiceId;
        selectedAgentId_ = workId;
        syncSelectionToActiveBackend();
        backendNotice_ = "默认后端已保存并立即生效。";
    } catch (const std::exception& e) {
        panelNote_ = e.what();
        backendNotice_ = e.what();
    }
}

void AgentPanel::upsertConfiguredAgent(const Json& payload)
{
    try {
        ensureHost();
        Json cmd = payload;
        cmd["op"] = "agent.upsert";
        host_.write(cmd);
        backendNotice_ = "后端配置已保存并热加载，无需重启桌宠。";
    } catch (const std::exception& e) {
        panelNote_ = e.what();
        backendNotice_ = e.what();
    }
}

void AgentPanel::removeConfiguredAgent(const std::string& id)
{
    try {
        ensureHost();
        host_.write({{"op", "agent.remove"}, {"id", id}});
        if (editAgentOriginalId_ == id) resetAgentEditor(1);
        backendNotice_ = "已移除后端 " + id + "。";
    } catch (const std::exception& e) {
        panelNote_ = e.what();
        backendNotice_ = e.what();
    }
}

void AgentPanel::reloadConfiguredAgents()
{
    try {
        ensureHost();
        host_.write({{"op", "agent.reload"}});
        backendNotice_ = "已从 chat/agents.json 重新加载后端配置。";
    } catch (const std::exception& e) {
        panelNote_ = e.what();
        backendNotice_ = e.what();
    }
}

void AgentPanel::probeAgentOptions(const std::string& id)
{
    if (id.empty()) return;
    try {
        ensureHost();
        probingOptions_ = true;
        probingAgentId_ = id;
        backendNotice_ = "正在查询 " + labelForAgent(id) + " 可用模型与思考强度…";
        host_.write({{"op", "agent.probeOptions"}, {"id", id}});
    } catch (const std::exception& e) {
        probingOptions_ = false;
        probingAgentId_.clear();
        panelNote_ = e.what();
        backendNotice_ = e.what();
    }
}

void AgentPanel::loadAgentIntoEditor(const AgentInfo& info)
{
    addingCustomAgent_ = false;
    editAgentOriginalId_ = info.id;
    editAgentId_ = info.id;
    editAgentLabel_ = info.label;
    editAgentModel_ = !info.model.empty()
        ? info.model
        : (!info.defaultModel.empty() ? info.defaultModel
           : (info.modelOptions.empty() ? "" : info.modelOptions.front().value));
    editAgentEffort_ = info.reasoningEffort;
    if (editAgentEffort_.empty()) {
        for (const auto& m : info.modelOptions) {
            if (m.value == editAgentModel_ && !m.defaultEffort.empty()) {
                editAgentEffort_ = m.defaultEffort;
                break;
            }
        }
    }
    if (editAgentEffort_.empty()) {
        if (!info.defaultEffort.empty()) editAgentEffort_ = info.defaultEffort;
        else if (!info.effortOptions.empty()) editAgentEffort_ = info.effortOptions.front().value;
        else editAgentEffort_ = (info.type == "codex") ? "low" : "high";
    }
    editAgentPermission_ = info.permissionMode;
    if (editAgentPermission_.empty()) {
        if (!info.defaultPermission.empty()) editAgentPermission_ = info.defaultPermission;
        else if (!info.permissionOptions.empty()) editAgentPermission_ = info.permissionOptions.front().value;
        else if (info.preset == "agy") editAgentPermission_ = "default";
        else if (info.type == "codex" || info.preset == "dsh") editAgentPermission_ = "workspace-write";
        else editAgentPermission_ = "ask";
    }
    editAgentExecutable_ = info.executable;
    editAgentCommand_ = info.command;
    editAgentInjectMcp_ = info.injectMcp;
    editAgentSetDefault_ = false;
    editAgentCustomModel_ = false;
    if (info.type == "codex") editAgentKind_ = 0;
    else if (info.preset == "dsh") editAgentKind_ = 1;
    else if (info.preset == "agy") editAgentKind_ = 2;
    else editAgentKind_ = 3;
    if (info.modelOptions.empty() && probingAgentId_ != info.id) {
        probeAgentOptions(info.id);
    }
}

void AgentPanel::resetAgentEditor(int kind)
{
    editAgentOriginalId_.clear();
    editAgentKind_ = kind;
    editAgentId_.clear();
    editAgentLabel_.clear();
    editAgentModel_.clear();
    editAgentEffort_.clear();
    editAgentPermission_.clear();
    editAgentExecutable_.clear();
    editAgentCommand_.clear();
    editAgentInjectMcp_ = true;
    editAgentSetDefault_ = false;
    editAgentCustomModel_ = false;
}

void AgentPanel::drawBackendsTab(float scale)
{
    tryEnsureHost();

    // Quick detection & one-click add row (check by exact id or preset/type)
    const bool hasCodex = std::any_of(agents_.begin(), agents_.end(),
        [](const AgentInfo& a) { return a.id == "codex" || a.type == "codex"; });
    const bool hasDsh = std::any_of(agents_.begin(), agents_.end(),
        [](const AgentInfo& a) { return a.id == "dsh" || a.preset == "dsh"; });
    const bool hasAgy = std::any_of(agents_.begin(), agents_.end(),
        [](const AgentInfo& a) { return a.id == "agy" || a.preset == "agy"; });
    bool showedQuick = false;
    if (detectedAgy_ && !hasAgy) {
        if (primaryButton("+ 添加 Antigravity", 142 * scale)) {
            pendingSelectAgentId_ = "agy";
            upsertConfiguredAgent({
                {"id", "agy"},
                {"type", "acp"},
                {"preset", "agy"},
                {"label", "Antigravity"},
                {"injectMcp", true},
            });
        }
        showedQuick = true;
    }
    if (detectedDsh_ && !hasDsh) {
        if (showedQuick) ImGui::SameLine();
        if (primaryButton("+ 添加 DSH", 104 * scale)) {
            pendingSelectAgentId_ = "dsh";
            upsertConfiguredAgent({
                {"id", "dsh"},
                {"type", "acp"},
                {"preset", "dsh"},
                {"label", "DSH"},
                {"injectMcp", true},
            });
        }
        showedQuick = true;
    }
    if (detectedCodex_ && !hasCodex) {
        if (showedQuick) ImGui::SameLine();
        if (primaryButton("+ 添加 Codex", 112 * scale)) {
            pendingSelectAgentId_ = "codex";
            upsertConfiguredAgent({
                {"id", "codex"},
                {"type", "codex"},
                {"label", "Codex"},
                {"openUrlTemplate", "codex://threads/{externalId}"},
                {"injectMcp", true},
            });
        }
        showedQuick = true;
    }
    if (showedQuick) ImGui::SameLine();
    if (ImGui::Button("+ 自定义 ACP")) {
        addingCustomAgent_ = true;
        resetAgentEditor(3);
    }
    ImGui::SameLine();
    if (ImGui::Button("刷新")) reloadConfiguredAgents();
    ImGui::SameLine();
    if (ImGui::Button("配置目录")) {
        const auto dir = profile_.native / L"chat";
        std::error_code ec;
        fs::create_directories(dir, ec);
        ShellExecuteW(avatar_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    ImGui::TextDisabled("本机检测：Codex %s · DSH %s · Antigravity %s（修改即时热生效）",
        detectedCodex_ ? "已安装" : "未检测到",
        detectedDsh_ ? "已安装" : "未检测到",
        detectedAgy_ ? "已安装" : "未检测到");

    if (!backendNotice_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.98f, .65f, .75f, 1));
        ImGui::TextWrapped("%s", backendNotice_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::Spacing();

    // Configured backends list
    ImGui::TextUnformatted("已添加的后端");
    const float listH = std::min(168.f * scale, std::max(74.f * scale, float(agents_.size()) * 32.f * scale + 16.f * scale));
    if (ImGui::BeginChild("##configuredBackendsList", {0, listH}, ImGuiChildFlags_Borders)) {
        if (agents_.empty()) {
            ImGui::TextDisabled("暂未加载到后端配置。");
        }
        for (const auto& info : agents_) {
            ImGui::PushID(info.id.c_str());
            const bool isSelected = !addingCustomAgent_ && (editAgentOriginalId_ == info.id);
            const bool isCurrent = (info.id == defaultWorkAgent_);
            std::string summary;
            if (!info.model.empty()) summary += " · " + prettyModelLabel(&info, info.model);
            if (!info.reasoningEffort.empty()) summary += " · 思考:" + info.reasoningEffort;
            if (!info.permissionMode.empty()) summary += " · 权限:" + info.permissionMode;
            const char* tag = isCurrent ? " [当前使用]" : "";

            if (isSelected) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.91f, 0.25f, 0.45f, 0.85f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.32f, 0.52f, 1.0f));
            }
            if (ImGui::SmallButton(isSelected ? "收起" : "配置")) {
                if (isSelected) editAgentOriginalId_.clear();
                else loadAgentIntoEditor(info);
            }
            if (isSelected) ImGui::PopStyleColor(2);

            ImGui::SameLine();
            ImGui::BeginDisabled(isCurrent);
            if (ImGui::SmallButton("设为当前")) setDefaultAgents(info.id, info.id);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(agents_.size() <= 1);
            if (ImGui::SmallButton("删除")) removeConfiguredAgent(info.id);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::Text("%s%s%s", info.label.c_str(), summary.c_str(), tag);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    // --- Branch A: Add a Custom ACP Agent ---
    if (addingCustomAgent_) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextUnformatted("新增自定义 ACP Agent");
        ImGui::SameLine();
        if (ImGui::SmallButton("取消")) addingCustomAgent_ = false;
        ImGui::SetNextItemWidth(220 * scale);
        ImGui::InputTextWithHint("名称", "例如 Claude ACP", &editAgentLabel_);
        ImGui::SetNextItemWidth(340 * scale);
        ImGui::InputTextWithHint("启动命令", "例如 claude-agent-acp 或 gemini --experimental-acp", &editAgentCommand_);
        ImGui::Checkbox("启用 MCP（允许控制桌宠动作与保存长期记忆）", &editAgentInjectMcp_);
        ImGui::SameLine();
        ImGui::Checkbox("添加后设为当前", &editAgentSetDefault_);

        ImGui::BeginDisabled(editAgentCommand_.empty());
        if (primaryButton("添加并立即生效", 140 * scale)) {
            Json payload{
                {"type", "acp"},
                {"label", editAgentLabel_.empty() ? "自定义 ACP" : editAgentLabel_},
                {"command", editAgentCommand_},
                {"injectMcp", editAgentInjectMcp_},
                {"setDefaultWork", editAgentSetDefault_},
                {"setDefaultVoice", editAgentSetDefault_},
            };
            upsertConfiguredAgent(payload);
            addingCustomAgent_ = false;
            editAgentOriginalId_.clear();
        }
        ImGui::EndDisabled();
        return;
    }

    // --- Branch B: Configure Selected Backend (only shown when user clicks "配置") ---
    const AgentInfo* editingInfo = findAgent(editAgentOriginalId_);
    if (!editingInfo) {
        ImGui::Spacing();
        ImGui::TextDisabled("提示：点击上方按钮可一键添加本机后端，点击某项的「配置」可调整其模型与思考强度。");
        return;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool isCustomAcp = (editAgentKind_ == 3);
    const bool probingThis = probingOptions_ && (probingAgentId_ == editingInfo->id);

    ImGui::Text("配置：%s", editingInfo->label.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("收起##closeConfig")) {
        editAgentOriginalId_.clear();
        return;
    }

    if (isCustomAcp) {
        ImGui::SetNextItemWidth(200 * scale);
        ImGui::InputTextWithHint("名称", "例如 Claude ACP", &editAgentLabel_);
        ImGui::SetNextItemWidth(340 * scale);
        ImGui::InputTextWithHint("启动命令", "例如 claude-agent-acp", &editAgentCommand_);
    }

    // Model dropdown strictly bound to THIS backend's own modelOptions (explicit, no vague "默认")
    ImGui::SetNextItemWidth(275 * scale);
    const std::string modelPreview = (probingThis && editAgentModel_.empty())
        ? "正在获取模型列表…"
        : prettyModelLabel(editingInfo, editAgentModel_);
    if (ImGui::BeginCombo("模型", modelPreview.c_str())) {
        if (!editingInfo->modelOptions.empty()) {
            for (const auto& opt : editingInfo->modelOptions) {
                const bool sel = (editAgentModel_ == opt.value);
                if (ImGui::Selectable((opt.label + "##" + opt.value).c_str(), sel)) {
                    editAgentModel_ = opt.value;
                    if (!opt.efforts.empty() &&
                        std::find(opt.efforts.begin(), opt.efforts.end(), editAgentEffort_) == opt.efforts.end()) {
                        editAgentEffort_ = !opt.defaultEffort.empty() ? opt.defaultEffort : opt.efforts.front();
                    }
                }
            }
        } else {
            ImGui::TextDisabled(probingThis ? "正在从后端获取可用模型列表…" : "暂未获取到模型列表，请点右侧「刷新模型」");
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(probingThis);
    if (ImGui::SmallButton(probingThis ? "查询中…" : "刷新模型")) probeAgentOptions(editingInfo->id);
    ImGui::EndDisabled();

    // Reasoning effort dropdown strictly bound to THIS backend / selected model (explicit levels only)
    std::vector<std::string> effortChoices;
    for (const auto& m : editingInfo->modelOptions) {
        if (!editAgentModel_.empty() && m.value == editAgentModel_ && !m.efforts.empty()) {
            effortChoices = m.efforts;
            break;
        }
    }
    if (effortChoices.empty() && !editingInfo->effortOptions.empty()) {
        for (const auto& e : editingInfo->effortOptions) effortChoices.push_back(e.value);
    }
    if (effortChoices.empty()) {
        if (editAgentKind_ == 1) effortChoices = {"off", "low", "high", "max"};
        else if (editAgentKind_ == 2) effortChoices = {"low", "medium", "high", "xhigh"};
        else effortChoices = {"low", "medium", "high", "xhigh", "max"};
    }
    if (editAgentEffort_.empty() && !effortChoices.empty()) {
        editAgentEffort_ = !editingInfo->defaultEffort.empty() ? editingInfo->defaultEffort : effortChoices.front();
    }
    ImGui::SetNextItemWidth(200 * scale);
    const std::string effortPreview = prettyEffortLabel(editAgentEffort_);
    if (ImGui::BeginCombo("思考强度", effortPreview.c_str())) {
        for (const auto& ev : effortChoices) {
            const bool sel = (editAgentEffort_ == ev);
            if (ImGui::Selectable((prettyEffortLabel(ev) + "##" + ev).c_str(), sel)) {
                editAgentEffort_ = ev;
            }
        }
        ImGui::EndCombo();
    }

    // Native per-backend permission mode dropdown
    std::vector<AgentOption> permChoices = editingInfo->permissionOptions;
    if (permChoices.empty()) {
        if (editAgentKind_ == 0) {
            permChoices = {
                {"read-only", "只读 · 询问审批 (read-only)", {}, ""},
                {"workspace-write", "工作区可写 · 询问审批 (workspace-write)", {}, ""},
                {"workspace-auto", "工作区可写 · 免审批 (workspace-write + never)", {}, ""},
                {"danger-full-access", "完全访问 · 免审批（慎用）(danger-full-access)", {}, ""},
            };
        } else if (editAgentKind_ == 1) {
            permChoices = {
                {"read-only", "只读 · 询问审批 (read-only)", {}, ""},
                {"workspace-write", "工作区可写 · 询问审批 (workspace-write)", {}, ""},
                {"danger-full-access", "完全访问 · 免审批（慎用）(danger-full-access)", {}, ""},
            };
        } else if (editAgentKind_ == 2) {
            permChoices = {
                {"default", "Default（编辑与命令前询问）", {}, ""},
                {"accept-edits", "Accept edits（自动同意文件编辑）", {}, ""},
                {"auto", "Auto（自动同意编辑与安全命令）", {}, ""},
                {"plan", "Plan（仅规划不执行）", {}, ""},
                {"bypass", "跳过全部权限确认（慎用）", {}, ""},
            };
        } else {
            permChoices = {
                {"ask", "按需弹窗审批 (ask)", {}, ""},
                {"auto-approve", "自动批准所有工具权限（慎用）", {}, ""},
            };
        }
    }
    if (editAgentPermission_.empty() && !permChoices.empty()) {
        editAgentPermission_ = !editingInfo->defaultPermission.empty()
            ? editingInfo->defaultPermission : permChoices.front().value;
    }
    ImGui::SetNextItemWidth(275 * scale);
    const std::string permPreview = prettyPermissionLabel(editingInfo, editAgentPermission_);
    if (ImGui::BeginCombo("权限模式", permPreview.c_str())) {
        for (const auto& opt : permChoices) {
            const bool sel = (editAgentPermission_ == opt.value);
            if (ImGui::Selectable((opt.label + "##" + opt.value).c_str(), sel)) {
                editAgentPermission_ = opt.value;
            }
        }
        ImGui::EndCombo();
    }
    if (editAgentPermission_ == "danger-full-access" || editAgentPermission_ == "bypass" ||
        editAgentPermission_ == "auto-approve") {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.72f, 0.42f, 1.0f));
        ImGui::TextWrapped("注意：该模式会自动放行文件修改与命令执行，请仅在受信任的工作目录中使用。");
        ImGui::PopStyleColor();
    }

    ImGui::Checkbox("启用 MCP（允许控制桌宠动作与保存长期记忆）", &editAgentInjectMcp_);

    if (ImGui::TreeNode("高级选项（自定义路径 / 手动填模型）")) {
        ImGui::SetNextItemWidth(260 * scale);
        ImGui::InputTextWithHint("手动模型 ID", "留空使用上方下拉选择", &editAgentModel_);
        if (!isCustomAcp) {
            ImGui::SetNextItemWidth(260 * scale);
            const char* exeHint = editAgentKind_ == 0 ? "留空自动查找 codex"
                : (editAgentKind_ == 1 ? "留空自动查找 dsh" : "留空自动查找 agy.exe");
            ImGui::InputTextWithHint("可执行文件路径", exeHint, &editAgentExecutable_);
        }
        ImGui::TreePop();
    }

    ImGui::Spacing();
    const bool canSave = !isCustomAcp || !editAgentCommand_.empty();
    ImGui::BeginDisabled(!canSave);
    if (primaryButton("保存并立即生效", 140 * scale)) {
        Json payload{
            {"id", editingInfo->id},
            {"label", isCustomAcp ? editAgentLabel_ : editingInfo->label},
            {"model", editAgentModel_},
            {"reasoningEffort", editAgentEffort_},
            {"permissionMode", editAgentPermission_},
            {"injectMcp", editAgentInjectMcp_},
        };
        if (editingInfo->type == "codex") {
            payload["type"] = "codex";
            payload["executable"] = editAgentExecutable_;
            payload["openUrlTemplate"] = editingInfo->openUrlTemplate.empty()
                ? "codex://threads/{externalId}" : editingInfo->openUrlTemplate;
        } else if (!editingInfo->preset.empty()) {
            payload["type"] = "acp";
            payload["preset"] = editingInfo->preset;
            payload["executable"] = editAgentExecutable_;
        } else {
            payload["type"] = "acp";
            payload["command"] = editAgentCommand_;
        }
        upsertConfiguredAgent(payload);
        editAgentOriginalId_.clear();
    }
    ImGui::EndDisabled();
}

AgentPanel::Action AgentPanel::drawActivityMemoryTab(float scale)
{
    auto action = Action::none;
    if (memoryDirty_) {
        memoryCache_ = localServer_.listMemory();
        memoryDirty_ = false;
    }

    ImGui::TextDisabled("跨 Agent 共享的艾莲长期记忆（%zu 条）", memoryCache_.size());
    ImGui::SameLine();
    if (ImGui::SmallButton("刷新")) memoryDirty_ = true;
    ImGui::Spacing();

    ImGui::SetNextItemWidth(110 * scale);
    ImGui::Combo("##memCat", &newMemCategoryIdx_, memoryCategoryLabels.data(), int(memoryCategoryLabels.size()));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120 * scale);
    ImGui::InputTextWithHint("##memKey", "主题键（如饮品偏好）", &newMemKey_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-72 * scale);
    ImGui::InputTextWithHint("##memVal", "记住的内容…", &newMemValue_);
    ImGui::SameLine();
    const bool canAdd = !newMemKey_.empty() && !newMemValue_.empty();
    ImGui::BeginDisabled(!canAdd);
    if (ImGui::Button("添加", {64 * scale, 0})) action = Action::addMemory;
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const float memListH = std::max(ImGui::GetContentRegionAvail().y, 200.f * scale);
    if (ImGui::BeginChild("##memoryList", {0, memListH}, ImGuiChildFlags_Borders)) {
        if (memoryCache_.empty()) {
            ImGui::TextDisabled("还没有长期记忆。你可以直接告诉艾莲记住你的偏好，或在这里手动添加。");
        }
        for (const auto& item : memoryCache_) {
            ImGui::PushID(item.id.c_str());
            if (ImGui::SmallButton("删除")) {
                pendingDeleteMemId_ = item.id;
                action = Action::deleteMemory;
            }
            ImGui::SameLine();
            ImGui::Text("[%s] %s：%s", item.category.c_str(), item.key.c_str(), item.value.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", item.source.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    return action;
}

void AgentPanel::apply(Action action)
{
    if (action != Action::none) panelNote_.clear();
    switch (action) {
    case Action::endVoice:
        pendingVoiceEdit_ = false;
        stopVoice();
        break;
    case Action::openSettings:
        dockPopup_ = DockPopup::none;
        settingsToggleRequested_ = true;
        break;
    case Action::toggleVoiceManual:
        inputBarOpen_ = !inputBarOpen_;
        if (inputBarOpen_) {
            focusPrompt_ = true;
            controls_.showOverlay(true);
        }
        break;
    case Action::toggleBackendPicker:
        tryEnsureHost();
        dockPopup_ = (dockPopup_ == DockPopup::backend) ? DockPopup::none : DockPopup::backend;
        break;
    case Action::toggleHistoryPicker:
        tryEnsureHost();
        dockPopup_ = (dockPopup_ == DockPopup::history) ? DockPopup::none : DockPopup::history;
        break;
    case Action::newTask:
        pendingVoiceEdit_ = false;
        closeSettingsRequested_ = true;
        openChatDock(nullptr, /*startListening=*/ false, /*showInputBar=*/ true);
        break;
    case Action::deleteSession:
        if (selected_ && !selected_->active()) {
            auto* doomed = selected_;
            if (renamingSessionId_ == doomed->id) renamingSessionId_.clear();
            if (followUp_ == doomed) followUp_ = nullptr;
            if (voiceSession_ == doomed) voiceSession_ = nullptr;
            const auto logPath = sessionLogPath(doomed->id);
            if (!logPath.empty()) {
                std::error_code ec;
                fs::remove(logPath, ec);
            }
            std::erase_if(sessions_, [&](const auto& s) { return s.get() == doomed; });
            selected_ = nullptr;
            syncSelectionToActiveBackend();
            saveSessions();
        }
        break;
    case Action::clearSessions: {
        renamingSessionId_.clear();
        std::erase_if(sessions_, [&](const auto& s) {
            if (s->active()) return false;
            if (followUp_ == s.get()) followUp_ = nullptr;
            if (voiceSession_ == s.get()) voiceSession_ = nullptr;
            if (selected_ == s.get()) selected_ = nullptr;
            const auto logPath = sessionLogPath(s->id);
            if (!logPath.empty()) {
                std::error_code ec;
                fs::remove(logPath, ec);
            }
            return true;
        });
        syncSelectionToActiveBackend();
        saveSessions();
        break;
    }
    case Action::setModeCompanion:
        workModeEnabled_ = false;
        sessionsDirty_ = true;
        break;
    case Action::setModeWorkspace:
        if (workspace_.empty()) {
            startWorkspacePicker();
        } else {
            workModeEnabled_ = true;
            sessionsDirty_ = true;
        }
        break;
    case Action::pickWorkspace:
        startWorkspacePicker();
        break;
    case Action::clearWorkspace:
        workspace_.clear();
        workModeEnabled_ = false;
        sessionsDirty_ = true;
        break;
    case Action::start: {
        dockPopup_ = DockPopup::none;
        const bool shouldSpeak = !voice_.speakerMuted();
        const bool wasVoiceEdit = std::exchange(pendingVoiceEdit_, false);
        Session* target = voiceSession_ ? voiceSession_ : followUp_;
        startTurn(prompt_, target, shouldSpeak);
        prompt_.clear();
        voice_.clearNote();
        // Stay on the newly created/continued session for smooth multi-turn conversation
        followUp_ = selected_;
        voiceSession_ = selected_;
        if (wasVoiceEdit && voice_.micMuted()) {
            voice_.toggleMicMute();
        }
        if (inputBarOpen_) focusPrompt_ = true;
        break;
    }
    case Action::stop:
        if (selected_ && host_.exists()) {
            host_.write({{"op", "session.interrupt"}, {"sessionId", selected_->id}, {"agentId", selected_->agentId}});
            selected_->updateState(AgentState::stopping);
            sessionsDirty_ = true;
        }
        break;
    case Action::accept:
    case Action::decline:
        if (selected_ && !selected_->approvals.empty() && host_.exists()) {
            host_.write({
                {"op", "approval.resolve"},
                {"sessionId", selected_->id},
                {"agentId", selected_->agentId},
                {"id", selected_->approvals.front().id},
                {"decision", action == Action::accept ? "accept" : "decline"},
            });
            selected_->approvals.front().answered = true;
        }
        break;
    case Action::toggleMic:
        tryEnsureHost();
        voice_.toggleMicMute();
        break;
    case Action::mute:
        voice_.toggleSpeakerMute();
        break;
    case Action::addMemory:
        try {
            const auto catIdx = std::clamp(newMemCategoryIdx_, 0, int(memoryCategories.size()) - 1);
            localServer_.upsertMemory(newMemKey_, newMemValue_, memoryCategories[std::size_t(catIdx)], "ui");
            newMemKey_.clear();
            newMemValue_.clear();
            memoryDirty_ = true;
        } catch (const std::exception& e) {
            panelNote_ = e.what();
        }
        break;
    case Action::deleteMemory:
        if (!pendingDeleteMemId_.empty()) {
            try {
                localServer_.deleteMemory(pendingDeleteMemId_);
                memoryDirty_ = true;
            } catch (const std::exception& e) {
                panelNote_ = e.what();
            }
            pendingDeleteMemId_.clear();
        }
        break;
    case Action::none: break;
    }
}

} // namespace zzz
