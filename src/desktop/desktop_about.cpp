#include "desktop_internal.h"

#include <imgui.h>
#include <json.hpp>
#include <winhttp.h>

#include <algorithm>
#include <charconv>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace zzz {
namespace {
constexpr char repositoryUrl[] = "https://github.com/ippqw5/ZZZ-Ellen-DesktopPet";
constexpr wchar_t releasesUrl[] = L"https://github.com/ippqw5/ZZZ-Ellen-DesktopPet/releases";
constexpr char currentVersion[] = ELLEN_DESKTOP_VERSION;
constexpr int releasesPerPage = 100;

using Version = std::array<unsigned, 3>;
using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

std::optional<Version> parseVersion(std::string_view text)
{
    Version version{};
    for (std::size_t i = 0; i < version.size(); ++i) {
        const auto dot = text.find('.');
        if (text.empty() || (dot == text.npos) != (i == version.size() - 1)) return std::nullopt;
        const auto part = text.substr(0, dot);
        const auto end = part.data() + part.size();
        const auto [ptr, error] = std::from_chars(part.data(), end, version[i]);
        if (ptr != end || error != std::errc{}) return std::nullopt;
        if (dot != text.npos) text.remove_prefix(dot + 1);
    }
    return version;
}

std::optional<Version> parseWindowsTag(std::string_view tag)
{
    constexpr std::string_view prefix = "windows-v";
    if (!tag.starts_with(prefix)) return std::nullopt;
    return parseVersion(tag.substr(prefix.size()));
}

Json fetchReleases(HINTERNET connection, int page)
{
    const auto path = L"/repos/ippqw5/ZZZ-Ellen-DesktopPet/releases?per_page=" +
        std::to_wstring(releasesPerPage) + L"&page=" + std::to_wstring(page);
    InternetHandle request(WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    if (!request || !WinHttpSendRequest(request.get(), L"Accept: application/vnd.github+json\r\n", DWORD(-1),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr)) {
        throw std::runtime_error("GitHub Releases request failed");
    }
    DWORD status = 0, statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) || status != 200) {
        throw std::runtime_error("GitHub Releases returned an error");
    }
    std::string body;
    char buffer[8192];
    for (DWORD read = 0;;) {
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &read)) {
            throw std::runtime_error("GitHub Releases response was interrupted");
        }
        if (read == 0) break;
        body.append(buffer, read);
    }
    auto releases = Json::parse(body);
    if (!releases.is_array()) throw std::runtime_error("Invalid GitHub Releases response");
    return releases;
}

std::string latestWindowsRelease()
{
    InternetHandle session(WinHttpOpen(L"ZZZ-Ellen-DesktopPet",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 5000)) {
        throw std::runtime_error("Could not start the update check");
    }
    InternetHandle connection(WinHttpConnect(session.get(), L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0),
        WinHttpCloseHandle);
    if (!connection) throw std::runtime_error("Could not connect to GitHub");

    std::optional<Version> latest;
    std::string latestTag;
    for (int page = 1;; ++page) {
        const auto releases = fetchReleases(connection.get(), page);
        for (const auto& release : releases) {
            if (release.at("draft").get<bool>() || release.at("prerelease").get<bool>()) continue;
            const auto tag = release.at("tag_name").get<std::string>();
            const auto version = parseWindowsTag(tag);
            if (!version || (latest && *version <= *latest)) continue;

            const auto& assets = release.at("assets");
            const bool hasWindowsPackage = std::ranges::any_of(assets, [](const auto& asset) {
                return asset.at("name") == "ZZZ-Ellen-DesktopPet-win64.zip";
            });
            if (hasWindowsPackage) {
                latest = version;
                latestTag = tag;
            }
        }
        if (releases.size() < releasesPerPage) return latestTag;
    }
}
}

void DesktopPlayback::drawAbout()
{
    if (ImGui::BeginChild("##about", {0, -ImGui::GetFrameHeightWithSpacing()},
            ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
        if (windowsReleaseCheck.valid() &&
            windowsReleaseCheck.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                const auto latest = windowsReleaseCheck.get();
                if (latest.empty()) {
                    updateStatus = "暂无公开的 Windows 正式版。";
                } else if (parseWindowsTag(latest) > parseVersion(currentVersion)) {
                    windowsReleaseTag = latest;
                    updateStatus = "发现新版本 " + latest;
                } else {
                    updateStatus = "当前已是最新版本。";
                }
            } catch (const std::exception&) {
                updateStatus = "无法检查更新，请稍后重试。";
            }
        }

        const auto open = [&](const wchar_t* url) {
            ShellExecuteW(settingsUi.handle(), L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
        };
        ImGui::Spacing();
        ImGui::PushFont(nullptr, 23);
        ImGui::TextUnformatted("艾莲桌宠");
        ImGui::PopFont();
        ImGui::TextDisabled("Windows 版本 %s", currentVersion);
        ImGui::Spacing();
        ImGui::TextUnformatted("作者  b站 钱老黑呀");
        ImGui::TextUnformatted("GitHub 仓库");
        ImGui::SameLine();
        ImGui::TextLinkOpenURL(repositoryUrl);
        ImGui::TextWrapped("喜欢的话，请在 GitHub 给我点个 Star！");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const bool checking = windowsReleaseCheck.valid();
        ImGui::BeginDisabled(checking);
        if (primaryButton("检查更新", 0)) {
            try {
                std::packaged_task<std::string()> check(latestWindowsRelease);
                auto result = check.get_future();
                std::thread(std::move(check)).detach();
                windowsReleaseCheck = std::move(result);
                windowsReleaseTag.clear();
                updateStatus.clear();
            } catch (const std::exception&) {
                updateStatus = "无法检查更新，请稍后重试。";
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (windowsReleaseTag.empty()) {
            if (ImGui::TextLink("查看发布记录")) open(releasesUrl);
        } else if (ImGui::TextLink("查看新版")) {
            const std::wstring tag(windowsReleaseTag.begin(), windowsReleaseTag.end());
            open((std::wstring(releasesUrl) + L"/tag/" + tag).c_str());
        }
        if (checking) ImGui::TextUnformatted("正在检查更新…");
        else if (!updateStatus.empty()) ImGui::TextWrapped("%s", updateStatus.c_str());
    }
    ImGui::EndChild();
}

} // namespace zzz
