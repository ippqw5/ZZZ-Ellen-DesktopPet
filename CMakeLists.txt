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
    src/character.cpp
    src/characters/ellen.cpp
    src/scene_rig.cpp
    src/scene_loader.cpp
    src/spring_bones.cpp
    src/renderer.cpp
    src/renderer_camera.cpp
    src/desktop_window.cpp
    src/desktop_playback.cpp
    src/desktop_settings_ui.cpp
    src/desktop_about.cpp
    src/desktop_smoke.cpp
    src/desktop_layer.cpp
    src/profile.cpp
    src/voice.cpp
    src/chat_process.cpp
    src/local_server.cpp
    src/voice_loop.cpp
    src/agent_panel.cpp
    src/microphone.cpp
    src/ui_window.cpp
    src/app.rc)
target_compile_features(zzz-ellen-desktop-pet PRIVATE cxx_std_20)
set_target_properties(zzz-ellen-desktop-pet PROPERTIES WIN32_EXECUTABLE TRUE)
target_link_options(zzz-ellen-desktop-pet PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
target_compile_definitions(zzz-ellen-desktop-pet PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE ELLEN_DESKTOP_VERSION="${PROJECT_VERSION}")
target_compile_options(zzz-ellen-desktop-pet PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
target_include_directories(zzz-ellen-desktop-pet SYSTEM PRIVATE "${ellen_tinygltf_SOURCE_DIR}")
target_link_libraries(zzz-ellen-desktop-pet PRIVATE
    slang-rhi slang::slang ellen_imgui d3d11 d3d12 dxgi dcomp user32 gdi32 gdiplus dwmapi shell32 comdlg32 ole32 uuid xaudio2 crypt32 ws2_32 winhttp)
add_custom_command(TARGET zzz-ellen-desktop-pet POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ELLEN_SLANG_RUNTIME}" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>"
    COMMAND_EXPAND_LISTS VERBATIM
)
add_custom_target(ellen_runtime_files
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ellen.slang" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/ellen.slang"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/shaders/InternalLut_Char_1024x32.png" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/InternalLut_Char_1024x32.png"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tools/agent_bridge.py" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/agent_bridge.py"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tools/ellen_mcp.py" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/ellen_mcp.py"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tools/agent_adapters" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/agent_adapters"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${ellen_agent_python_SOURCE_DIR}" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/agent-python"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ellen_python_pth}" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/agent-python/python313._pth"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tools/tts_server.py" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/tts_server.py"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tools/stt_server.py" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/stt_server.py"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/knowledge" "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/knowledge"
    VERBATIM
)
add_dependencies(zzz-ellen-desktop-pet ellen_runtime_files)

set(ELLEN_ASSET_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets" CACHE PATH "Ellen runtime assets root")
set(ellen_assets "${ELLEN_ASSET_SOURCE}/ellen")

install(TARGETS zzz-ellen-desktop-pet RUNTIME DESTINATION .)
install(FILES ${ELLEN_SLANG_RUNTIME} shaders/ellen.slang shaders/InternalLut_Char_1024x32.png
    tools/agent_bridge.py tools/ellen_mcp.py tools/tts_server.py tools/stt_server.py
    tools/setup-python.ps1 tools/setup-python.bat
    README.md LICENSE DESTINATION .)
install(FILES tools/requirements-stt.txt tools/requirements-stt-cuda.txt DESTINATION tools)
install(DIRECTORY tools/agent_adapters DESTINATION .
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
install(DIRECTORY "${ellen_agent_python_SOURCE_DIR}/" DESTINATION agent-python
    PATTERN "python313._pth" EXCLUDE)
install(FILES "${ellen_python_pth}" DESTINATION agent-python)
install(DIRECTORY tools/hooks DESTINATION tools
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
install(DIRECTORY knowledge DESTINATION .)
install(FILES "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>/WinPixEventRuntime.dll" DESTINATION . OPTIONAL)
install(DIRECTORY "${ellen_assets}/models" DESTINATION assets/ellen OPTIONAL
    FILES_MATCHING PATTERN "*.glb" PATTERN "*.json" PATTERN "*.png"
    PATTERN "render-*.png" EXCLUDE)
install(DIRECTORY "${ellen_assets}/textures" DESTINATION assets/ellen OPTIONAL
    FILES_MATCHING PATTERN "*.png")
install(DIRECTORY "${ellen_assets}/voices" DESTINATION assets/ellen OPTIONAL
    FILES_MATCHING PATTERN "*.wav" PATTERN "*.json")
