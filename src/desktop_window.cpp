#include "desktop_internal.h"
#include "resource.h"

#include <windowsx.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace zzz {
namespace {
int nextMaskBit(const std::uint32_t* row, int width, int start, bool covered)
{
    const auto invert = covered ? std::uint32_t(0) : ~std::uint32_t(0);
    const int count = hitMaskWordsPerRow(width);
    auto word = start / 32;
    auto bits = (row[word] ^ invert) & (~std::uint32_t(0) << (start % 32));
    while (!bits && ++word < count) bits = row[word] ^ invert;
    return std::min(width, word * 32 + std::countr_zero(bits));
}

bool expandHitRegion(HRGN region)
{
    const auto shifted = CreateRectRgn(0, 0, 0, 0);
    if (!shifted) return false;
    const auto extend = [&](int x, int y) {
        return CombineRgn(shifted, region, nullptr, RGN_COPY) != ERROR &&
            OffsetRgn(shifted, -x, -y) != ERROR && CombineRgn(region, region, shifted, RGN_OR) != ERROR &&
            OffsetRgn(shifted, 2 * x, 2 * y) != ERROR && CombineRgn(region, region, shifted, RGN_OR) != ERROR;
    };
    const bool success = extend(1, 0) && extend(1, 0) && extend(0, 1) && extend(0, 1);
    DeleteObject(shifted);
    return success;
}

LRESULT windowMessage(DesktopPlayback& playback, HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_NCHITTEST:
        if (playback.settings.clickThrough) return HTTRANSPARENT;
        if (!playback.framed) return HTCAPTION;
        break;
    case WM_MOUSEACTIVATE:
        if (playback.settings.clickThrough) return MA_NOACTIVATE;
        break;
    case WM_NCLBUTTONDOWN:
        if (wparam == HTCAPTION &&
            playback.startPointerDrag({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) return 0;
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (playback.pointerDrag) {
            POINT cursor{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (ClientToScreen(window, &cursor)) playback.dragPointerTo(cursor);
            if (message == WM_LBUTTONUP) playback.endPointerDrag();
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (playback.pointerDrag) playback.endPointerDrag();
        break;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE && playback.pointerDrag) {
            playback.endPointerDrag(true);
            return 0;
        }
        if (wparam == VK_SPACE || wparam == VK_RETURN || wparam == 'S') {
            playback.select(toggleRest);
            playback.move(window, playback.lastSeatSeconds.value_or(playback.elapsed()));
            return 0;
        }
        if (playback.settings.classroomBackground && (wparam == VK_ESCAPE || wparam == VK_BACK)) {
            playback.select(toggleClassroom);
            return 0;
        }
        break;
    case WM_ENTERSIZEMOVE:
        if (!playback.framed && !playback.settings.classroomBackground && !playback.settings.clickThrough)
            playback.pickup.setHeld(playback.elapsed(), true);
        return 0;
    case WM_MOVING:
        if (!playback.settings.classroomBackground) playback.beginMovement(playback.elapsed());
        return TRUE;
    case WM_EXITSIZEMOVE:
        if (!playback.settings.classroomBackground) playback.finishMovement(playback.elapsed());
        return 0;
    case WM_WINDOWPOSCHANGED:
        if (playback.settings.showFps) {
            const auto flags = reinterpret_cast<const WINDOWPOS*>(lparam)->flags;
            constexpr UINT unchanged = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER;
            if ((flags & unchanged) != unchanged || (flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)))
                playback.placeFpsOverlay();
        }
        break;
    case frameMessage:
        playback.tickFrame();
        return 0;
    case frameReadyMessage:
        playback.finishPendingFrame(false);
        return 0;
    case WM_MOUSEWHEEL:
        playback.zoom(GET_WHEEL_DELTA_WPARAM(wparam), {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    case WM_NCRBUTTONUP:
        if (!playback.framed) {
            playback.menu(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            return 0;
        }
        break;
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
        playback.menu();
        return 0;
    case WM_COMMAND:
        playback.select(LOWORD(wparam));
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_GETMINMAXINFO: {
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lparam);
        // The caption and borders can extend beyond a monitor even when the avatar fits.
        const auto frame = avatarWindowFrame(DWORD(GetWindowLongPtrW(window, GWL_STYLE)),
            DWORD(GetWindowLongPtrW(window, GWL_EXSTYLE)), GetDpiForWindow(window));
        limits.ptMaxTrackSize.x = std::max(limits.ptMaxTrackSize.x, frame.right - frame.left);
        limits.ptMaxTrackSize.y = std::max(limits.ptMaxTrackSize.y, frame.bottom - frame.top);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    if (auto* playback = reinterpret_cast<DesktopPlayback*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
        try {
            return windowMessage(*playback, window, message, wparam, lparam);
        } catch (...) {
            playback->failure = std::current_exception();
            DestroyWindow(window);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK controlProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    auto* playback = reinterpret_cast<DesktopPlayback*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!playback) return DefWindowProcW(window, message, wparam, lparam);
    try {
        if (message == taskbarCreated()) playback->addTrayIcon();
        else if (message == trayMessage && HIWORD(lparam) == playback->tray.uID) {
            const auto event = LOWORD(lparam);
            if (event == WM_CONTEXTMENU || event == NIN_SELECT || event == NIN_KEYSELECT)
                playback->menu(POINT{GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)}, true);
        } else if (message == WM_HOTKEY && !playback->settings.clickThrough && !playback->settingsDialog) {
            const auto matches = [&](Hotkey key) {
                return LOWORD(lparam) == key.modifiers && HIWORD(lparam) == key.key;
            };
            if (wparam == menuHotkeyId && playback->hotkeyRegistered && matches(playback->settings.menu)) {
                if (playback->menuOpen) EndMenu();
                else playback->menu();
            } else if (wparam == voiceHotkeyId && playback->voiceHotkeyRegistered &&
                playback->voiceInputActive() && matches(playback->settings.voice) && playback->chat) {
                if (playback->menuOpen) EndMenu();
                playback->chat->toggleMicrophone(playback->avatar, playback->outfit);
            }
        } else return DefWindowProcW(window, message, wparam, lparam);
    } catch (...) {
        playback->failure = std::current_exception();
        DestroyWindow(playback->avatar);
    }
    return 0;
}
} // namespace

WindowSize projectionAtScale(float scale)
{
    return {int(std::lround(desktopReferenceWidth * scale)), int(std::lround(desktopReferenceHeight * scale))};
}

RECT avatarWindowFrame(DWORD style, DWORD exStyle, UINT dpi)
{
    RECT rect{0, 0, avatarClientSize.width, avatarClientSize.height};
    AdjustWindowRectExForDpi(&rect, style, FALSE, exStyle, dpi);
    return rect;
}

UINT taskbarCreated()
{
    static const auto message = RegisterWindowMessageW(L"TaskbarCreated");
    return message;
}

WindowSize clientSize(HWND window)
{
    RECT rect{};
    GetClientRect(window, &rect);
    return {int(rect.right), int(rect.bottom)};
}

void applyHitRegion(HWND window, RenderArea image, RECT displayed, WindowSize client,
    const std::vector<std::uint32_t>& mask, bool filteredHandoff)
{
    std::vector<RECT> runs;
    const auto words = hitMaskWordsPerRow(image.width);
    const auto rowBytes = std::size_t(words) * sizeof(std::uint32_t);
    const auto width = displayed.right - displayed.left, height = displayed.bottom - displayed.top;
    for (int y = 0; y < image.height;) {
        const auto* row = mask.data() + std::size_t(y) * words;
        int bottom = y + 1;
        while (bottom < image.height &&
            std::memcmp(row, mask.data() + std::size_t(bottom) * words, rowBytes) == 0)
            ++bottom;
        const LONG topEdge = displayed.top + y * height / image.height;
        const LONG bottomEdge = displayed.top + bottom * height / image.height;
        int x = 0;
        while (x < image.width) {
            const int start = nextMaskBit(row, image.width, x, true);
            if (start == image.width) break;
            x = nextMaskBit(row, image.width, start, false);
            runs.push_back({displayed.left + start * width / image.width, topEdge,
                displayed.left + x * width / image.width, bottomEdge});
        }
        y = bottom;
    }
    if (runs.empty()) throw std::runtime_error("The rendered avatar has an empty alpha mask");
    const auto bytes = sizeof(RGNDATAHEADER) + runs.size() * sizeof(RECT);
    std::vector<DWORD> data((bytes + sizeof(DWORD) - 1) / sizeof(DWORD));
    auto* regionData = reinterpret_cast<RGNDATA*>(data.data());
    regionData->rdh = {sizeof(RGNDATAHEADER), RDH_RECTANGLES, DWORD(runs.size()),
        DWORD(runs.size() * sizeof(RECT)), {0, 0, client.width, client.height}};
    std::memcpy(regionData->Buffer, runs.data(), runs.size() * sizeof(RECT));
    const auto region = ExtCreateRegion(nullptr, DWORD(bytes), regionData);
    if (!region) throw std::runtime_error("Could not create the alpha hit region");
    // DWM's scaled image can contribute fractional-alpha pixels beyond the texel mask.
    if (filteredHandoff && !expandHitRegion(region)) {
        DeleteObject(region);
        throw std::runtime_error("Could not cover the filtered pickup edge");
    }
    // DirectComposition presents the matching frame after the region update.
    if (!SetWindowRgn(window, region, FALSE)) {
        DeleteObject(region);
        throw std::runtime_error("Could not apply the alpha hit region");
    }
}

rhi::ComPtr<rhi::ITexture> getBackBuffer(Renderer& renderer, IDXGISwapChain3* chain, UINT index, int width, int height)
{
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    check(chain->GetBuffer(index, IID_PPV_ARGS(&buffer)), "get composition backbuffer");
    rhi::TextureDesc desc;
    desc.size = {std::uint32_t(width), std::uint32_t(height), 1};
    desc.format = rhi::Format::BGRA8Unorm;
    desc.mipCount = 1;
    desc.usage = rhi::TextureUsage::CopyDestination | rhi::TextureUsage::Present;
    desc.defaultState = rhi::ResourceState::Present;
    rhi::ComPtr<rhi::ITexture> image;
    const rhi::NativeHandle handle{rhi::NativeHandleType::D3D12Resource, std::uint64_t(buffer.Get())};
    check(renderer.device()->createTextureFromNativeHandle(handle, desc, image.writeRef()),
        "wrap composition backbuffer");
    return image;
}

Microsoft::WRL::ComPtr<IDXGISwapChain3> makeSwapChain(Renderer& renderer, IDXGIFactory2* factory, int width, int height)
{
    rhi::NativeHandle queue;
    check(renderer.queue()->getNativeHandle(&queue), "get D3D12 command queue");
    if (queue.type != rhi::NativeHandleType::D3D12CommandQueue || !queue.value)
        throw std::runtime_error("Expected a D3D12 graphics queue for desktop composition");
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> created;
    check(factory->CreateSwapChainForComposition(reinterpret_cast<ID3D12CommandQueue*>(queue.value),
        &desc, nullptr, &created), "create transparent DXGI composition chain");
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    check(created.As(&chain), "get composition buffer indices");
    return chain;
}

FrameTimer::FrameTimer(HWND window)
{
    constexpr DWORD access = TIMER_MODIFY_STATE | SYNCHRONIZE;
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, access);
    if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, access);
    if (!timer_) throw std::runtime_error("Could not create the animation timer");
    wait_ = CreateThreadpoolWait([](PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
        PostMessageW(static_cast<HWND>(context), frameMessage, 0, 0);
    }, window, nullptr);
    if (!wait_) {
        CloseHandle(timer_);
        throw std::runtime_error("Could not register the animation timer");
    }
}

FrameTimer::~FrameTimer()
{
    SetThreadpoolWait(wait_, nullptr, nullptr);
    WaitForThreadpoolWaitCallbacks(wait_, TRUE);
    CloseThreadpoolWait(wait_);
    CloseHandle(timer_);
}

void FrameTimer::schedule(std::chrono::steady_clock::duration delay)
{
    using Ticks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::max<LONGLONG>(1, std::chrono::ceil<Ticks>(delay).count());
    if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE))
        throw std::runtime_error("Could not schedule the next animation frame");
    SetThreadpoolWait(wait_, timer_, nullptr);
}

GpuFrameReady::GpuFrameReady(rhi::IDevice* device, HWND window) : device_(device)
{
    check(device_->createFence(rhi::FenceDesc{}, fence_.writeRef()), "create frame completion fence");
    rhi::NativeHandle handle;
    check(fence_->getNativeHandle(&handle), "get frame completion fence");
    if (handle.type != rhi::NativeHandleType::D3D12Fence || !handle.value)
        throw std::runtime_error("Expected a D3D12 frame completion fence");
    native_ = reinterpret_cast<ID3D12Fence*>(handle.value);
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) throw std::runtime_error("Could not create the frame completion event");
    wait_ = CreateThreadpoolWait([](PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
        PostMessageW(static_cast<HWND>(context), frameReadyMessage, 0, 0);
    }, window, nullptr);
    if (!wait_) {
        CloseHandle(event_);
        throw std::runtime_error("Could not register frame completion");
    }
}

GpuFrameReady::~GpuFrameReady()
{
    SetThreadpoolWait(wait_, nullptr, nullptr);
    WaitForThreadpoolWaitCallbacks(wait_, TRUE);
    CloseThreadpoolWait(wait_);
    CloseHandle(event_);
}

void GpuFrameReady::notify()
{
    ResetEvent(event_);
    check(native_->SetEventOnCompletion(value_, event_), "signal ready avatar frame");
    SetThreadpoolWait(wait_, event_, nullptr);
}

void GpuFrameReady::wait() const
{
    auto* fence = fence_.get();
    check(device_->waitForFences(1, &fence, &value_, true, rhi::kTimeoutInfinite), "finish pending avatar frame");
}

bool HeadPat::sample(std::optional<Point> cursor, float radius, double seconds)
{
    if (!cursor || std::hypot(cursor->x, cursor->y) > radius) {
        *this = {};
        return false;
    }
    if (latched) return false;
    if (seconds >= expires) *this = {};
    if (!previous) {
        previous = cursor;
        expires = seconds + .6;
        return false;
    }
    const Point move{cursor->x - previous->x, cursor->y - previous->y};
    const float length = std::hypot(move.x, move.y);
    if (length < 4.f) return false;
    if (std::max(std::hypot(cursor->x, cursor->y), std::hypot(previous->x, previous->y)) >= 12.f) {
        const auto turn = std::atan2(cursor->y, cursor->x) - std::atan2(previous->y, previous->x);
        angle += std::abs(std::remainder(turn, 2.f * std::numbers::pi_v<float>));
    }
    const float priorLength = std::hypot(previousMotion.x, previousMotion.y);
    if (priorLength > 0 &&
        (move.x * previousMotion.x + move.y * previousMotion.y) < -.2f * length * priorLength) ++reversals;
    distance += length;
    previous = cursor;
    previousMotion = move;
    expires = seconds + .6;
    latched = angle >= 3.f * std::numbers::pi_v<float> || (distance >= 180 && reversals >= 3);
    return latched;
}

SmokeProfile::SmokeProfile(bool enabled)
{
    if (!enabled) return;
    const auto serial = std::chrono::steady_clock::now().time_since_epoch().count();
    directory = std::filesystem::temp_directory_path() /
        ("ZZZ-Ellen-DesktopPet-test-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(serial));
    if (!std::filesystem::create_directory(directory))
        throw std::runtime_error("Could not create an isolated desktop test profile");
}

SmokeProfile::~SmokeProfile()
{
    if (directory.empty()) return;
    std::error_code ec;
    for (const auto name : {"hotkeys.json", "config.json", "history.json", "memory.json", "tts.json", "stt.json", "chat-ui.json"})
        std::filesystem::remove(directory / "CodexChat" / name, ec);
    std::filesystem::remove(directory / "CodexChat", ec);
    std::filesystem::remove(directory / "persona.txt", ec);
    std::filesystem::remove(directory / "desktop-window.json", ec);
    std::filesystem::remove(directory / "Voices/mapping.json", ec);
    std::filesystem::remove(directory / "Voices", ec);
    std::filesystem::remove(directory, ec);
}

int showDesktop(const CharacterSpec& character, Renderer& renderer, Scene scene, const std::filesystem::path& assets,
    const std::filesystem::path& standingAssets, bool seated, const ProfilePaths& profile,
    DesktopSettings settings, DesktopCheck smoke,
    const std::filesystem::path& classroomAssets, bool startInClassroom)
{
    const bool smokeTest = smoke != DesktopCheck::none;
    const auto module = GetModuleHandleW(nullptr);
    WNDCLASSW klass{};
    klass.hInstance = module;
    klass.lpfnWndProc = windowProc;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hIcon = LoadIconW(module, MAKEINTRESOURCEW(IDI_APP_ICON));
    klass.lpszClassName = desktopClass;
    if (!RegisterClassW(&klass)) throw std::runtime_error("Could not register the desktop pet window class");
    klass.lpfnWndProc = controlProc;
    klass.lpszClassName = controlClass;
    if (!RegisterClassW(&klass)) throw std::runtime_error("Could not register the desktop pet controls class");

    RECT work{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        throw std::runtime_error("Could not get the Windows work area");
    const auto style = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | (settings.topmost ? WS_EX_TOPMOST : 0);
    const auto frame = avatarWindowFrame(captionedAvatarStyle, style, GetDpiForSystem());
    const int x = smokeTest ? work.left + 12 : std::max(work.left, work.right - avatarClientSize.width - 12);
    const int y = smokeTest ? work.top - frame.top + 4 :
        std::max(work.top - frame.top, work.bottom - avatarClientSize.height - 12);
    const std::wstring title(character.windowTitle);
    const HWND window = CreateWindowExW(style, desktopClass, title.c_str(),
        WS_POPUP, x, y, avatarClientSize.width, avatarClientSize.height,
        nullptr, nullptr, module, nullptr);
    if (!window) throw std::runtime_error("Could not create the desktop pet window");

    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "create DXGI factory");

    Microsoft::WRL::ComPtr<IDCompositionDevice> composition;
    check(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&composition)), "create DirectComposition device");
    Microsoft::WRL::ComPtr<IDCompositionTarget> target;
    Microsoft::WRL::ComPtr<IDCompositionVisual> root, visual;
    check(composition->CreateTargetForHwnd(window, TRUE, &target), "attach composer to desktop pet window");
    check(composition->CreateVisual(&visual), "create avatar visual");
    check(composition->CreateVisual(&root), "create the composition root");
    check(root->AddVisual(visual.Get(), FALSE, nullptr), "attach avatar to the composition root");
    check(target->SetRoot(root.Get()), "set composition root");
    const SmokeProfile smokeProfile(smokeTest);
    const auto writeProfile = smokeTest ? ProfilePaths{smokeProfile.directory} : profile;
    DesktopPlayback playback(character, renderer, std::move(scene), factory.Get(), composition.Get(), root.Get(), visual.Get(),
        window, assets, standingAssets, classroomAssets, writeProfile, settings, seated, startInClassroom);
    const auto voiceLibrary = character.voicesDir(assets);
    if (!smokeTest) {
        playback.speech.emplace(profile, voiceLibrary);
        playback.chat.emplace(character, profile, assets, *playback.speech);
        playback.chat->setVoiceFeatures(playback.voiceInputActive(), playback.voiceReplyActive());
    } else if (smoke == DesktopCheck::chat || smoke == DesktopCheck::microphone) {
        std::filesystem::create_directory(writeProfile.native / "CodexChat");
        const auto seed = [&](const char* path, std::string_view text) {
            std::ofstream out(writeProfile.native / path);
            if (!(out << text)) throw std::runtime_error("Could not seed the chat test profile");
        };
        seed("persona.txt", "你是一位中文桌宠。用简短的中文台词回答验收问题。");
        seed("CodexChat/config.json", R"({"webSearchEnabled":false,"timeoutSeconds":45})");
        seed("CodexChat/history.json", R"({"sessionId":"","messages":[],"contextStartIndex":0})");
        seed("CodexChat/memory.json", R"({"items":[]})");
        playback.settings.chatEnabled = true;
        playback.settings.voiceInputEnabled = true;
        playback.settings.voiceReplyEnabled = true;
        playback.speech.emplace(ProfilePaths{}, voiceLibrary);
        playback.chat.emplace(character, writeProfile, assets, *playback.speech);
        playback.chat->setVoiceFeatures(true, true);
    }
    check(composition->Commit(), "commit desktop visual");
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&playback));
    playback.controls = CreateWindowExW(WS_EX_TOOLWINDOW, controlClass, L"ZZZ-Ellen-DesktopPet", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, module, nullptr);
    if (!playback.controls) throw std::runtime_error("Could not create the tray and hotkey window");
    SetWindowLongPtrW(playback.controls, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&playback));
    playback.tray.cbSize = sizeof(playback.tray);
    playback.tray.hWnd = playback.controls;
    playback.tray.uID = 1;
    playback.tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    playback.tray.uCallbackMessage = trayMessage;
    playback.trayIconOwned = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    playback.tray.hIcon = playback.trayIconOwned ? playback.trayIconOwned : LoadIconW(nullptr, IDI_APPLICATION);
    const std::wstring trayTip = L"ZZZ-Ellen-DesktopPet · " + std::wstring(character.displayNameWide);
    wcsncpy_s(playback.tray.szTip, trayTip.c_str(), _TRUNCATE);
    playback.addTrayIcon();
    if (playback.settings.clickThrough && !playback.trayReady) playback.settings.clickThrough = false;
    playback.registerHotkeys();
    playback.hitRegionDirty = true;
    playback.move(window, 0);
    if (!playback.settings.clickThrough) ShowWindow(window, SW_SHOWNOACTIVATE);
    playback.startFrames();
    if (!smokeTest && playback.chat && playback.voiceReplyActive()) playback.chat->warmSpeech();
    if (smokeTest) {
        if (playback.settings.clickThrough) {
            checkLockedPixels(playback);
            playback.select(toggleClickThrough, true);
        }
        if (smoke == DesktopCheck::classroom) {
            checkClassroom(window, playback);
        } else if (smoke == DesktopCheck::chat) {
            playback.select(openChat);
            checkPanelDrag(playback);
            std::puts("Desktop controls: verified dragging with chat open");
            playback.chat->tick(playback.outfit);
            playback.showSettings();
            playback.drawSettings();
            checkPanelFollow(playback);
            playback.closeSettings();
            playback.chat->check(window, playback.outfit, [&] {
                const auto action = wearOutfitBase + UINT(playback.alternateOutfit());
                SendMessageW(window, WM_COMMAND, action, 0);
                if (playback.failure) std::rethrow_exception(playback.failure);
            });
        } else if (smoke == DesktopCheck::voice) checkEventVoices(playback, voiceLibrary);
        else if (smoke == DesktopCheck::microphone) {
            const auto shortcut = [&] {
                const auto binding = playback.settings.voice;
                SendMessageW(playback.controls, WM_HOTKEY, voiceHotkeyId, MAKELPARAM(binding.modifiers, binding.key));
            };
            playback.chat->checkMicrophone(window, playback.outfit, shortcut, voiceLibrary / "your_choice.wav");
        } else {
            const auto native = clientSize(window);
            std::printf("DirectComposition: native window %dx%d, render target %dx%d\n",
                native.width, native.height, playback.image.width, playback.image.height);
            checkDesktop(playback);
            checkAnimatedHitRegion(window, playback);
            checkDesktop(playback);
            checkAnimationTimer(playback);
            checkDesktop(playback);
            if (playback.canStand()) checkStateSwitches(window, playback);
            checkControls(window, playback);
        }
        check(renderer.queue()->waitOnHost(), "finish desktop presentation");
        DestroyWindow(window);
        return 0;
    }

    MSG message;
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (playback.failure) std::rethrow_exception(playback.failure);
    check(renderer.queue()->waitOnHost(), "finish desktop presentation");
    return result < 0 ? 1 : int(message.wParam);
}

} // namespace zzz
