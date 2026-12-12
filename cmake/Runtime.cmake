set(ellen_runtime_sources
    ${ELLEN_SLANG_RUNTIME}
    "${slang_rhi_BINARY_DIR}/WinPixEventRuntime.dll"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ellen.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/InternalLut_Char_1024x32.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/agent_bridge.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/ellen_mcp.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/stt_server.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/tts_server.py"
)
set(ellen_runtime_dir "$<TARGET_FILE_DIR:zzz-ellen-desktop-pet>")
set(ellen_adapter_dir "${CMAKE_CURRENT_SOURCE_DIR}/tools/agent_adapters")
set(ellen_knowledge_dir "${CMAKE_CURRENT_SOURCE_DIR}/knowledge")

# Refresh runtime files on incremental builds too, even if the executable does not relink.
add_custom_target(ellen_runtime_files
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ellen_runtime_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ellen_runtime_sources} "${ellen_runtime_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${ellen_adapter_dir}" "${ellen_runtime_dir}/agent_adapters"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${ellen_agent_python_SOURCE_DIR}" "${ellen_runtime_dir}/agent-python"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ellen_python_pth}" "${ellen_runtime_dir}/agent-python/python313._pth"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${ellen_knowledge_dir}" "${ellen_runtime_dir}/knowledge"
    COMMAND_EXPAND_LISTS VERBATIM
)
add_dependencies(ellen_runtime_files slang-rhi-copy-files)
add_dependencies(zzz-ellen-desktop-pet ellen_runtime_files)

set(ELLEN_ASSET_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets" CACHE PATH "Ellen runtime assets root")
set(ellen_assets "${ELLEN_ASSET_SOURCE}/ellen")

install(TARGETS zzz-ellen-desktop-pet RUNTIME DESTINATION .)
install(FILES ${ellen_runtime_sources} tools/setup-python.ps1 tools/setup-python.bat README.md LICENSE DESTINATION .)
install(DIRECTORY docs DESTINATION . FILES_MATCHING PATTERN "*.md")
install(DIRECTORY media DESTINATION . FILES_MATCHING PATTERN "*.webp" PATTERN "ellen-icon.png")
install(FILES tools/requirements-stt.txt tools/requirements-stt-cuda.txt DESTINATION tools)
install(DIRECTORY "${ellen_adapter_dir}" DESTINATION .
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
install(DIRECTORY "${ellen_agent_python_SOURCE_DIR}/" DESTINATION agent-python
    PATTERN "python313._pth" EXCLUDE)
install(FILES "${ellen_python_pth}" DESTINATION agent-python)
install(DIRECTORY tools/hooks DESTINATION tools
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
install(DIRECTORY "${ellen_knowledge_dir}" DESTINATION .)
install(DIRECTORY "${ellen_assets}/models" DESTINATION assets/ellen OPTIONAL
    FILES_MATCHING PATTERN "*.glb" PATTERN "*.json" PATTERN "*.png"
    PATTERN "render-*.png" EXCLUDE)
install(DIRECTORY "${ellen_assets}/textures" DESTINATION assets/ellen OPTIONAL
    FILES_MATCHING PATTERN "*.png")
install(DIRECTORY "${ellen_assets}/voices" DESTINATION assets/ellen OPTIONAL
    FILES_MATCHING PATTERN "*.wav" PATTERN "*.json")
