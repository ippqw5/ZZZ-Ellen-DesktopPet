cmake_minimum_required(VERSION 3.28)
project(ZZZ-Ellen-DesktopPet VERSION 1.1.0 LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "ZZZ-Ellen-DesktopPet currently requires Windows.")
endif()

include(cmake/Dependencies.cmake)

FetchContent_Declare(ellen_agent_python
    URL https://www.python.org/ftp/python/3.13.17/python-3.13.17-embeddable-amd64.zip
    URL_HASH SHA256=0ba1ee4bfcbdc3a559d27e2e9ce76d04a7839947a23f46375872c755c0d463b8
)
FetchContent_MakeAvailable(ellen_agent_python)
# The bridge and its adapters live alongside the desktop executable.
set(ellen_python_pth "${CMAKE_CURRENT_BINARY_DIR}/python313._pth")
file(CONFIGURE OUTPUT "${ellen_python_pth}" CONTENT "python313.zip\n.\n..\n")

add_executable(zzz-ellen-desktop-pet
    src/main.cpp
    src/agent/agent_panel.cpp
    src/agent/chat_process.cpp
    src/agent/local_server.cpp
    src/characters/character.cpp
    src/characters/ellen.cpp
    src/desktop/app.rc
    src/desktop/desktop_about.cpp
    src/desktop/desktop_layer.cpp
    src/desktop/desktop_playback.cpp
    src/desktop/desktop_settings_ui.cpp
    src/desktop/desktop_smoke.cpp
    src/desktop/desktop_window.cpp
    src/desktop/profile.cpp
    src/desktop/ui_window.cpp
    src/render/renderer.cpp
    src/render/renderer_camera.cpp
    src/scene/scene_loader.cpp
    src/scene/scene_rig.cpp
    src/scene/spring_bones.cpp
    src/voice/microphone.cpp
    src/voice/voice.cpp
    src/voice/voice_loop.cpp)
target_compile_features(zzz-ellen-desktop-pet PRIVATE cxx_std_20)
set_target_properties(zzz-ellen-desktop-pet PROPERTIES WIN32_EXECUTABLE TRUE)
target_link_options(zzz-ellen-desktop-pet PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
target_compile_definitions(zzz-ellen-desktop-pet PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE ELLEN_DESKTOP_VERSION="${PROJECT_VERSION}")
target_compile_options(zzz-ellen-desktop-pet PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
target_include_directories(zzz-ellen-desktop-pet PRIVATE src)
target_include_directories(zzz-ellen-desktop-pet SYSTEM PRIVATE "${ellen_tinygltf_SOURCE_DIR}")
target_link_libraries(zzz-ellen-desktop-pet PRIVATE
    slang-rhi slang::slang ellen_imgui d3d11 d3d12 dxgi dcomp user32 gdi32 gdiplus dwmapi shell32 comdlg32 ole32 uuid xaudio2 crypt32 ws2_32 winhttp)

include(cmake/Runtime.cmake)
