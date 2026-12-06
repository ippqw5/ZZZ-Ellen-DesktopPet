#include "local_server.h"
#include "chat_process.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <wincrypt.h>

#include <json.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace zzz {
namespace {
namespace fs = std::filesystem;

std::string generateRandomHexToken()
{
    std::array<std::uint8_t, 16> bytes{};
    bool ok = false;
    HCRYPTPROV provider = 0;
    if (CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        ok = CryptGenRandom(provider, DWORD(bytes.size()), bytes.data()) != FALSE;
        CryptReleaseContext(provider, 0);
    }
    if (!ok) {
        std::random_device rd;
        for (auto& b : bytes) b = static_cast<std::uint8_t>(rd() & 0xffu);
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (auto b : bytes) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0f]);
    }
    return out;
}

std::string isoTimestampNow()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm localTm{};
    localtime_s(&localTm, &tt);
    char buf[64]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &localTm);
    return std::string(buf);
}

std::int64_t unixMillisNow()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string trimWhitespace(std::string_view text)
{
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n'))
        ++start;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
        --end;
    return std::string(text.substr(start, end - start));
}

std::string lowerAscii(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return out;
}

std::string urlDecode(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '+') {
            out.push_back(' ');
        } else if (input[i] == '%' && i + 2 < input.size()) {
            const auto hexVal = [](char ch) -> int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                return -1;
            };
            const int hi = hexVal(input[i + 1]);
            const int lo = hexVal(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(char((hi << 4) | lo));
                i += 2;
                continue;
            }
            out.push_back(input[i]);
        } else {
            out.push_back(input[i]);
        }
    }
    return out;
}

std::string queryParam(std::string_view query, std::string_view targetKey)
{
    std::size_t pos = 0;
    while (pos < query.size()) {
        const auto amp = query.find('&', pos);
        const auto part = query.substr(pos, amp == std::string_view::npos ? std::string_view::npos : amp - pos);
        const auto eq = part.find('=');
        if (eq != std::string_view::npos) {
            if (urlDecode(part.substr(0, eq)) == targetKey)
                return urlDecode(part.substr(eq + 1));
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return {};
}

void writeJsonAtomic(const fs::path& path, const Json& value)
{
    if (path.empty()) return;
    fs::create_directories(path.parent_path());
    auto tmp = path;
    tmp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << value.dump(2) << '\n';
        out.close();
        if (!out) throw std::runtime_error("Failed to write " + path.string());
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw std::runtime_error("Failed to replace " + path.string());
    }
}

fs::path localAppDataRuntimePath()
{
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &value)))
        return {};
    fs::path p = fs::path(value) / "ZZZ-Ellen-DesktopPet" / "ellen" / "runtime.json";
    CoTaskMemFree(value);
    return p;
}

bool pathsEquivalent(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    if (fs::equivalent(a, b, ec) && !ec) return true;
    return lowerAscii(utf8(a.lexically_normal().native())) == lowerAscii(utf8(b.lexically_normal().native()));
}

void sendHttpResponse(SOCKET sock, int status, std::string_view reason, const Json& body)
{
    const std::string payload = body.dump(-1, ' ', false, Json::error_handler_t::replace);
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status << ' ' << reason << "\r\n"
        << "Content-Type: application/json; charset=utf-8\r\n"
        << "Content-Length: " << payload.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << payload;
    const std::string response = oss.str();
    std::size_t sent = 0;
    while (sent < response.size()) {
        const int n = send(sock, response.data() + sent, int(response.size() - sent), 0);
        if (n <= 0) break;
        sent += std::size_t(n);
    }
}

Json serializeMemory(const std::vector<MemoryItem>& items)
{
    Json arr = Json::array();
    for (const auto& item : items) {
        arr.push_back({
            {"id", item.id},
            {"category", item.category},
            {"key", item.key},
            {"value", item.value},
            {"source", item.source},
            {"updatedAt", item.updatedAt},
        });
    }
    return {{"version", 2}, {"items", std::move(arr)}};
}

bool isUsableExternalWindow(HWND hwnd, DWORD selfPid)
{
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == selfPid) return false;
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_TOOLWINDOW) return false;
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    if ((rc.right - rc.left) < 48 || (rc.bottom - rc.top) < 48) return false;
    wchar_t className[64]{};
    if (GetClassNameW(hwnd, className, 64) > 0) {
        if (wcscmp(className, L"Progman") == 0 || wcscmp(className, L"WorkerW") == 0 ||
            wcscmp(className, L"Shell_TrayWnd") == 0 || wcscmp(className, L"Shell_SecondaryTrayWnd") == 0)
            return false;
    }
    return true;
}

HWND findActiveExternalWindow()
{
    const DWORD selfPid = GetCurrentProcessId();
    HWND fg = GetForegroundWindow();
    if (isUsableExternalWindow(fg, selfPid)) return fg;
    for (HWND cur = GetTopWindow(nullptr); cur != nullptr; cur = GetWindow(cur, GW_HWNDNEXT)) {
        if (isUsableExternalWindow(cur, selfPid)) return cur;
    }
    return nullptr;
}

std::string windowTitleUtf8(HWND hwnd)
{
    if (!hwnd) return {};
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring buf(std::size_t(len) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    if (copied <= 0) return {};
    buf.resize(std::size_t(copied));
    return utf8(buf);
}

void cleanupOldCaptures(const fs::path& dir, std::size_t keepCount)
{
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        if (lowerAscii(utf8(entry.path().extension().native())) != ".png") continue;
        files.emplace_back(entry.last_write_time(ec), entry.path());
    }
    if (files.size() <= keepCount) return;
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (std::size_t i = keepCount; i < files.size(); ++i) {
        fs::remove(files[i].second, ec);
    }
}

Json captureDesktopScreen(std::string_view requestedTarget, int maxWidth)
{
    std::string target = lowerAscii(trimWhitespace(requestedTarget));
    if (target != "active_window" && target != "virtual") target = "screen";
    maxWidth = std::clamp(maxWidth, 320, 2560);

    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) throw std::runtime_error("Desktop screen dimensions unavailable");
    const RECT virtualRect{vx, vy, vx + vw, vy + vh};

    HWND activeHwnd = findActiveExternalWindow();
    const std::string activeTitle = windowTitleUtf8(activeHwnd);

    RECT captureRect = virtualRect;
    if (target == "active_window" && activeHwnd) {
        RECT winRect{};
        if (FAILED(DwmGetWindowAttribute(activeHwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &winRect, sizeof(winRect)))) {
            GetWindowRect(activeHwnd, &winRect);
        }
        RECT clipped{};
        if (IntersectRect(&clipped, &winRect, &virtualRect) &&
            (clipped.right - clipped.left) >= 48 && (clipped.bottom - clipped.top) >= 48) {
            captureRect = clipped;
        } else {
            target = "screen";
        }
    }
    if (target == "screen") {
        HMONITOR mon = activeHwnd
            ? MonitorFromWindow(activeHwnd, MONITOR_DEFAULTTONEAREST)
            : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi) &&
            (mi.rcMonitor.right - mi.rcMonitor.left) > 0 && (mi.rcMonitor.bottom - mi.rcMonitor.top) > 0) {
            captureRect = mi.rcMonitor;
        }
    }

    const int srcW = captureRect.right - captureRect.left;
    const int srcH = captureRect.bottom - captureRect.top;
    if (srcW <= 0 || srcH <= 0) throw std::runtime_error("Invalid screen capture rectangle");

    int dstW = srcW;
    int dstH = srcH;
    if (srcW > maxWidth) {
        dstW = maxWidth;
        dstH = std::max(1, int(std::lround(double(srcH) * double(dstW) / double(srcW))));
    }

    struct DibHolder {
        HDC dc = nullptr;
        HBITMAP bmp = nullptr;
        HGDIOBJ prev = nullptr;
        void* bits = nullptr;
        ~DibHolder() {
            if (dc && prev) SelectObject(dc, prev);
            if (bmp) DeleteObject(bmp);
            if (dc) DeleteDC(dc);
        }
    };

    auto createDib = [](HDC refDc, int w, int h, DibHolder& out) -> bool {
        out.dc = CreateCompatibleDC(refDc);
        if (!out.dc) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        out.bmp = CreateDIBSection(refDc, &bmi, DIB_RGB_COLORS, &out.bits, nullptr, 0);
        if (!out.bmp || !out.bits) return false;
        out.prev = SelectObject(out.dc, out.bmp);
        return out.prev != nullptr;
    };

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) throw std::runtime_error("Failed to acquire desktop DC");

    DibHolder srcDib;
    DibHolder dstDib;
    const void* finalBits = nullptr;
    bool bltOk = false;
    DWORD lastErr = 0;
    if (createDib(screenDc, srcW, srcH, srcDib)) {
        SetLastError(0);
        bltOk = BitBlt(srcDib.dc, 0, 0, srcW, srcH, screenDc, captureRect.left, captureRect.top,
            SRCCOPY | CAPTUREBLT) != FALSE;
        if (!bltOk) {
            SetLastError(0);
            bltOk = BitBlt(srcDib.dc, 0, 0, srcW, srcH, screenDc, captureRect.left, captureRect.top,
                SRCCOPY) != FALSE;
        }
        if (!bltOk) lastErr = GetLastError();
        if (bltOk) {
            if (dstW != srcW || dstH != srcH) {
                if (createDib(screenDc, dstW, dstH, dstDib)) {
                    SetStretchBltMode(dstDib.dc, HALFTONE);
                    SetBrushOrgEx(dstDib.dc, 0, 0, nullptr);
                    SetLastError(0);
                    bltOk = StretchBlt(dstDib.dc, 0, 0, dstW, dstH, srcDib.dc, 0, 0, srcW, srcH, SRCCOPY) != FALSE;
                    if (!bltOk) lastErr = GetLastError();
                    finalBits = dstDib.bits;
                } else {
                    lastErr = GetLastError();
                    bltOk = false;
                }
            } else {
                finalBits = srcDib.bits;
            }
        }
        if (bltOk) GdiFlush();
    } else {
        lastErr = GetLastError();
    }
    ReleaseDC(nullptr, screenDc);

    if (!bltOk || !finalBits) {
        throw std::runtime_error("Win32 screen BitBlt capture failed (err=" + std::to_string(lastErr) +
            "; screen may be locked or running on a non-interactive desktop)");
    }

    std::vector<std::uint8_t> rgb(std::size_t(dstW) * std::size_t(dstH) * 3u);
    const auto* bgra = static_cast<const std::uint8_t*>(finalBits);
    const std::size_t pixelCount = std::size_t(dstW) * std::size_t(dstH);
    for (std::size_t i = 0; i < pixelCount; ++i) {
        rgb[i * 3 + 0] = bgra[i * 4 + 2];
        rgb[i * 3 + 1] = bgra[i * 4 + 1];
        rgb[i * 3 + 2] = bgra[i * 4 + 0];
    }

    std::vector<std::uint8_t> png;
    png.reserve(pixelCount / 2);
    auto writeCallback = [](void* context, void* data, int size) {
        if (!context || !data || size <= 0) return;
        auto* out = static_cast<std::vector<std::uint8_t>*>(context);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        out->insert(out->end(), bytes, bytes + size);
    };
    if (!stbi_write_png_to_func(writeCallback, &png, dstW, dstH, 3, rgb.data(), dstW * 3) || png.empty()) {
        throw std::runtime_error("Failed to encode screen capture PNG");
    }

    std::error_code ec;
    const fs::path captureDir = fs::temp_directory_path(ec) / "zzz-ellen-screen-captures";
    if (ec) throw std::runtime_error("Failed to resolve temp directory for screen capture");
    fs::create_directories(captureDir, ec);
    const fs::path outPath = captureDir / ("screen_" + std::to_string(unixMillisNow()) + ".png");
    {
        std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
        if (!out) throw std::runtime_error("Failed to write screen capture PNG");
    }
    cleanupOldCaptures(captureDir, 5);

    return {
        {"ok", true},
        {"path", utf8(outPath.native())},
        {"mimeType", "image/png"},
        {"width", dstW},
        {"height", dstH},
        {"sourceWidth", srcW},
        {"sourceHeight", srcH},
        {"bytes", png.size()},
        {"target", target},
        {"activeWindow", activeTitle},
    };
}

} // namespace

LocalServer::LocalServer(const ProfilePaths& profile, bool smokeTest)
    : profile_(profile), smokeTest_(smokeTest), token_(generateRandomHexToken())
{
    start();
}

LocalServer::~LocalServer()
{
    stop();
}

void LocalServer::start()
{
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "LocalServer: WSAStartup failed\n");
        return;
    }
    wsaInitialized_ = true;

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        std::fprintf(stderr, "LocalServer: socket() failed\n");
        return;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // ephemeral port

    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::fprintf(stderr, "LocalServer: bind() failed (%d)\n", WSAGetLastError());
        closesocket(sock);
        return;
    }

    int addrLen = sizeof(addr);
    if (getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &addrLen) == SOCKET_ERROR) {
        closesocket(sock);
        return;
    }

    if (listen(sock, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(sock);
        return;
    }

    listenSocket_.store(static_cast<std::uintptr_t>(sock), std::memory_order_release);
    port_ = ntohs(addr.sin_port);
    stopRequested_.store(false, std::memory_order_release);

    writeRuntimeFiles();
    serverThread_ = std::thread([this] { serveLoop(); });
}

void LocalServer::stop()
{
    stopRequested_.store(true, std::memory_order_release);
    const auto sock = listenSocket_.exchange(~std::uintptr_t{0}, std::memory_order_acq_rel);
    if (sock != ~std::uintptr_t{0}) {
        closesocket(static_cast<SOCKET>(sock));
    }
    if (serverThread_.joinable()) serverThread_.join();
    removeRuntimeFiles();
    port_ = 0;
    if (wsaInitialized_) {
        WSACleanup();
        wsaInitialized_ = false;
    }
}

void LocalServer::writeRuntimeFiles()
{
    runtimePaths_.clear();
    if (!profile_.native.empty()) {
        primaryRuntimePath_ = profile_.native / "runtime.json";
        runtimePaths_.push_back(primaryRuntimePath_);
    }
    if (!smokeTest_) {
        const auto appData = localAppDataRuntimePath();
        if (!appData.empty() && (primaryRuntimePath_.empty() || !pathsEquivalent(primaryRuntimePath_, appData))) {
            runtimePaths_.push_back(appData);
            if (primaryRuntimePath_.empty()) primaryRuntimePath_ = appData;
        }
    }
    const Json payload{
        {"port", port_},
        {"token", token_},
        {"pid", std::uint32_t(GetCurrentProcessId())},
        {"profile", utf8(profile_.native.native())},
    };
    for (const auto& path : runtimePaths_) {
        try {
            writeJsonAtomic(path, payload);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "LocalServer: %s\n", e.what());
        }
    }
}

void LocalServer::removeRuntimeFiles()
{
    const auto myPid = std::uint32_t(GetCurrentProcessId());
    for (const auto& path : runtimePaths_) {
        try {
            if (!fs::is_regular_file(path)) continue;
            std::ifstream in(path, std::ios::binary);
            const auto doc = Json::parse(in, nullptr, false);
            in.close();
            if (doc.is_object() && doc.value("pid", std::uint32_t{0}) == myPid) {
                std::error_code ec;
                fs::remove(path, ec);
            }
        } catch (...) {}
    }
    runtimePaths_.clear();
}

void LocalServer::serveLoop()
{
    while (!stopRequested_.load(std::memory_order_acquire)) {
        const auto rawSock = listenSocket_.load(std::memory_order_acquire);
        if (rawSock == ~std::uintptr_t{0}) break;
        SOCKET listenSock = static_cast<SOCKET>(rawSock);
        sockaddr_in clientAddr{};
        int clientLen = sizeof(clientAddr);
        SOCKET client = accept(listenSock, reinterpret_cast<sockaddr*>(&clientAddr), &clientLen);
        if (client == INVALID_SOCKET) {
            if (stopRequested_.load(std::memory_order_acquire)) break;
            continue;
        }
        // Only accept strict loopback peer
        if (clientAddr.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
            closesocket(client);
            continue;
        }
        handleClient(static_cast<std::uintptr_t>(client));
        closesocket(client);
    }
}

void LocalServer::handleClient(std::uintptr_t clientSocket)
{
    SOCKET sock = static_cast<SOCKET>(clientSocket);
    DWORD timeoutMs = 5000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    std::string buffer;
    buffer.reserve(4096);
    std::array<char, 4096> chunk{};
    std::size_t headerEnd = std::string::npos;
    std::size_t contentLength = 0;

    while (buffer.size() < 2 * 1024 * 1024) {
        const int n = recv(sock, chunk.data(), int(chunk.size()), 0);
        if (n <= 0) break;
        buffer.append(chunk.data(), std::size_t(n));
        if (headerEnd == std::string::npos) {
            headerEnd = buffer.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                const std::string_view headers(buffer.data(), headerEnd);
                std::size_t pos = headers.find("\r\n");
                while (pos != std::string_view::npos) {
                    pos += 2;
                    const auto next = headers.find("\r\n", pos);
                    const auto line = headers.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos);
                    const auto colon = line.find(':');
                    if (colon != std::string_view::npos && lowerAscii(trimWhitespace(line.substr(0, colon))) == "content-length") {
                        try {
                            contentLength = std::stoull(trimWhitespace(line.substr(colon + 1)));
                        } catch (...) {
                            contentLength = 0;
                        }
                        if (contentLength > 1024 * 1024) {
                            sendHttpResponse(sock, 413, "Payload Too Large", {{"ok", false}, {"error", "Payload too large"}});
                            return;
                        }
                    }
                    pos = next;
                }
            }
        }
        if (headerEnd != std::string::npos && buffer.size() >= headerEnd + 4 + contentLength) break;
    }

    if (headerEnd == std::string::npos) {
        sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Malformed HTTP request"}});
        return;
    }

    const std::string_view headerPart(buffer.data(), headerEnd);
    const auto firstEol = headerPart.find("\r\n");
    const std::string_view requestLine = headerPart.substr(0, firstEol);
    const auto sp1 = requestLine.find(' ');
    const auto sp2 = sp1 == std::string_view::npos ? std::string_view::npos : requestLine.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Invalid request line"}});
        return;
    }

    const std::string method(requestLine.substr(0, sp1));
    const std::string_view rawTarget = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
    const auto qPos = rawTarget.find('?');
    const std::string path(rawTarget.substr(0, qPos));
    const std::string_view query = qPos == std::string_view::npos ? std::string_view{} : rawTarget.substr(qPos + 1);

    std::string authHeader;
    if (firstEol != std::string_view::npos) {
        std::size_t pos = firstEol + 2;
        while (pos < headerPart.size()) {
            const auto next = headerPart.find("\r\n", pos);
            const auto line = headerPart.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos);
            const auto colon = line.find(':');
            if (colon != std::string_view::npos && lowerAscii(trimWhitespace(line.substr(0, colon))) == "authorization") {
                authHeader = trimWhitespace(line.substr(colon + 1));
                break;
            }
            if (next == std::string_view::npos) break;
            pos = next + 2;
        }
    }

    const std::string body = buffer.substr(headerEnd + 4, contentLength);

    if (method == "GET" && path == "/v1/health") {
        sendHttpResponse(sock, 200, "OK", {{"ok", true}, {"pid", std::uint32_t(GetCurrentProcessId())}});
        return;
    }

    if (authHeader != "Bearer " + token_) {
        sendHttpResponse(sock, 401, "Unauthorized", {{"ok", false}, {"error", "Unauthorized"}});
        return;
    }

    if (method == "POST" && path == "/v1/control") {
        const auto doc = Json::parse(body, nullptr, false);
        if (!doc.is_object()) {
            sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Expected JSON object"}});
            return;
        }
        LocalControlCommand cmd;
        if (doc.contains("pose") && doc["pose"].is_string()) cmd.pose = doc["pose"].get<std::string>();
        if (doc.contains("outfit") && doc["outfit"].is_string()) cmd.outfit = doc["outfit"].get<std::string>();
        if (doc.contains("bubble") && doc["bubble"].is_string()) cmd.bubble = doc["bubble"].get<std::string>();
        if (doc.contains("speak")) {
            if (doc["speak"].is_string()) {
                cmd.speakText = doc["speak"].get<std::string>();
            } else if (doc["speak"].is_object()) {
                cmd.speakText = doc["speak"].value("text", "");
                cmd.speakEmotion = doc["speak"].value("emotion", "");
            }
        }
        {
            std::lock_guard lock(controlMutex_);
            controls_.push_back(std::move(cmd));
        }
        sendHttpResponse(sock, 200, "OK", {{"ok", true}});
        return;
    }

    if (method == "POST" && path == "/v1/events") {
        const auto doc = Json::parse(body, nullptr, false);
        if (!doc.is_object()) {
            sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Expected JSON object"}});
            return;
        }
        ObservedSessionEvent ev;
        ev.agent = doc.value("agent", doc.value("agentId", "external"));
        ev.externalId = doc.value("externalId", doc.value("session", ""));
        ev.title = doc.value("title", "");
        ev.state = doc.value("state", "idle");
        ev.workspace = doc.value("workspace", "");
        ev.openUrl = doc.value("openUrl", "");
        ev.pid = doc.value("pid", std::uint32_t{0});
        ev.ttlMs = doc.value("ttlMs", std::int64_t{600000});
        ev.updatedMs = doc.value("updatedMs", unixMillisNow());
        if (ev.externalId.empty()) {
            sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Missing externalId"}});
            return;
        }
        {
            std::lock_guard lock(eventMutex_);
            events_.push_back(std::move(ev));
        }
        sendHttpResponse(sock, 200, "OK", {{"ok", true}});
        return;
    }

    if (path == "/v1/memory") {
        if (method == "GET") {
            const auto items = listMemory();
            sendHttpResponse(sock, 200, "OK", serializeMemory(items));
            return;
        }
        if (method == "POST") {
            const auto doc = Json::parse(body, nullptr, false);
            if (!doc.is_object()) {
                sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Expected JSON object"}});
                return;
            }
            const auto key = trimWhitespace(doc.value("key", ""));
            const auto value = trimWhitespace(doc.value("value", ""));
            if (key.empty() || value.empty()) {
                sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Missing key or value"}});
                return;
            }
            try {
                const auto saved = upsertMemory(
                    key, value,
                    doc.value("category", "preference"),
                    doc.value("source", "api"));
                sendHttpResponse(sock, 200, "OK", {
                    {"ok", true},
                    {"item", {
                        {"id", saved.id},
                        {"category", saved.category},
                        {"key", saved.key},
                        {"value", saved.value},
                        {"source", saved.source},
                        {"updatedAt", saved.updatedAt},
                    }},
                });
            } catch (const std::exception& e) {
                sendHttpResponse(sock, 500, "Internal Server Error", {{"ok", false}, {"error", e.what()}});
            }
            return;
        }
        if (method == "DELETE") {
            std::string target = queryParam(query, "id");
            if (target.empty()) target = queryParam(query, "key");
            if (target.empty() && !body.empty()) {
                const auto doc = Json::parse(body, nullptr, false);
                if (doc.is_object()) {
                    target = trimWhitespace(doc.value("id", ""));
                    if (target.empty()) target = trimWhitespace(doc.value("key", ""));
                }
            }
            if (target.empty()) {
                sendHttpResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Missing key or id"}});
                return;
            }
            try {
                const bool removed = deleteMemory(target);
                sendHttpResponse(sock, 200, "OK", {{"ok", true}, {"removed", removed}});
            } catch (const std::exception& e) {
                sendHttpResponse(sock, 500, "Internal Server Error", {{"ok", false}, {"error", e.what()}});
            }
            return;
        }
    }

    if (method == "POST" && path == "/v1/screen/capture") {
        if (!screenCaptureAllowed_.load(std::memory_order_acquire)) {
            sendHttpResponse(sock, 403, "Forbidden", {
                {"ok", false},
                {"error", "用户在艾莲桌宠设置中关闭了截屏看屏幕权限（设置 → Agent → 允许 Agent 截屏看屏幕）。"},
            });
            return;
        }
        std::string target = "screen";
        int maxWidth = 1600;
        if (!body.empty()) {
            const auto doc = Json::parse(body, nullptr, false);
            if (doc.is_object()) {
                if (doc.contains("target") && doc["target"].is_string()) {
                    target = doc["target"].get<std::string>();
                }
                if (doc.contains("maxWidth") && doc["maxWidth"].is_number_integer()) {
                    maxWidth = doc["maxWidth"].get<int>();
                }
            }
        }
        try {
            sendHttpResponse(sock, 200, "OK", captureDesktopScreen(target, maxWidth));
        } catch (const std::exception& e) {
            sendHttpResponse(sock, 500, "Internal Server Error", {{"ok", false}, {"error", e.what()}});
        }
        return;
    }

    sendHttpResponse(sock, 404, "Not Found", {{"ok", false}, {"error", "Not found"}});
}

std::vector<LocalControlCommand> LocalServer::drainControls()
{
    std::lock_guard lock(controlMutex_);
    return std::exchange(controls_, {});
}

std::vector<ObservedSessionEvent> LocalServer::drainEvents()
{
    std::lock_guard lock(eventMutex_);
    return std::exchange(events_, {});
}

std::vector<MemoryItem> LocalServer::loadMemoryUnlocked()
{
    std::vector<MemoryItem> items;
    if (profile_.native.empty()) return items;
    const auto path = profile_.native / "chat" / "memory.json";
    if (!fs::is_regular_file(path)) return items;

    std::ifstream in(path, std::ios::binary);
    const auto doc = Json::parse(in, nullptr, false);
    if (!doc.is_object() || !doc.contains("items") || !doc["items"].is_array()) return items;

    bool migrated = false;
    const auto now = isoTimestampNow();
    int idx = 0;
    for (const auto& entry : doc["items"]) {
        ++idx;
        if (entry.is_object()) {
            const auto key = trimWhitespace(entry.value("key", ""));
            const auto val = trimWhitespace(entry.value("value", ""));
            if (key.empty() || val.empty()) continue;
            items.push_back(MemoryItem{
                entry.value("id", "m_" + std::to_string(idx)),
                entry.value("category", "preference"),
                key,
                val,
                entry.value("source", "legacy"),
                entry.value("updatedAt", now),
            });
        } else if (entry.is_string()) {
            const auto raw = trimWhitespace(entry.get<std::string>());
            if (raw.empty()) continue;
            migrated = true;
            std::string key = "记忆" + std::to_string(idx);
            std::string val = raw;
            const auto colon = raw.find(':');
            const auto fullColon = raw.find("：");
            std::size_t split = std::string::npos;
            std::size_t sepLen = 0;
            if (colon != std::string::npos && (fullColon == std::string::npos || colon < fullColon)) {
                split = colon;
                sepLen = 1;
            } else if (fullColon != std::string::npos) {
                split = fullColon;
                sepLen = 3; // UTF-8 "：" is 3 bytes
            }
            if (split != std::string::npos && split > 0 && split <= 36) {
                key = trimWhitespace(std::string_view(raw).substr(0, split));
                val = trimWhitespace(std::string_view(raw).substr(split + sepLen));
            }
            items.push_back(MemoryItem{
                "m_migrated_" + std::to_string(idx),
                "preference",
                key,
                val,
                "migrated",
                now,
            });
        }
    }
    if (migrated && doc.value("version", 1) != 2) {
        try {
            saveMemoryUnlocked(items);
        } catch (...) {}
    }
    return items;
}

void LocalServer::saveMemoryUnlocked(const std::vector<MemoryItem>& items)
{
    if (profile_.native.empty()) return;
    writeJsonAtomic(profile_.native / "chat" / "memory.json", serializeMemory(items));
}

std::vector<MemoryItem> LocalServer::listMemory()
{
    std::lock_guard lock(memoryMutex_);
    return loadMemoryUnlocked();
}

MemoryItem LocalServer::upsertMemory(std::string key, std::string value, std::string category, std::string source)
{
    std::lock_guard lock(memoryMutex_);
    key = trimWhitespace(key);
    value = trimWhitespace(value);
    category = trimWhitespace(category);
    source = trimWhitespace(source);
    if (category.empty()) category = "preference";
    if (source.empty()) source = "ui";

    auto items = loadMemoryUnlocked();
    const auto now = isoTimestampNow();
    const auto keyLower = lowerAscii(key);
    for (auto& item : items) {
        if (lowerAscii(item.key) == keyLower) {
            item.key = key;
            item.value = value;
            item.category = category;
            item.source = source;
            item.updatedAt = now;
            saveMemoryUnlocked(items);
            return item;
        }
    }
    MemoryItem created{
        "m_" + std::to_string(unixMillisNow()) + "_" + std::to_string(items.size() + 1),
        category,
        key,
        value,
        source,
        now,
    };
    items.push_back(created);
    if (items.size() > 64) items.erase(items.begin(), items.begin() + std::ptrdiff_t(items.size() - 64));
    saveMemoryUnlocked(items);
    return created;
}

bool LocalServer::deleteMemory(std::string_view keyOrId)
{
    std::lock_guard lock(memoryMutex_);
    const auto target = trimWhitespace(keyOrId);
    if (target.empty()) return false;
    const auto targetLower = lowerAscii(target);

    auto items = loadMemoryUnlocked();
    const auto before = items.size();
    std::erase_if(items, [&](const MemoryItem& item) {
        return item.id == target || lowerAscii(item.key) == targetLower;
    });
    if (items.size() == before) return false;
    saveMemoryUnlocked(items);
    return true;
}

bool LocalServer::isProcessAlive(std::uint32_t pid)
{
    if (pid == 0) return true;
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!handle) {
        const DWORD err = GetLastError();
        // If access is denied, the process exists under another privilege level.
        return err == ERROR_ACCESS_DENIED;
    }
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(handle, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(handle);
    return alive;
}

} // namespace zzz
