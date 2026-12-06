include(FetchContent)

find_package(slang CONFIG QUIET)
if(NOT TARGET slang::slang)
    file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" slang_sdk)
    if(NOT EXISTS "${slang_sdk}/Include/slang/slang.h")
        message(FATAL_ERROR "Set slang_DIR or install Slang with the Windows Vulkan SDK.")
    endif()
    if(EXISTS "${slang_sdk}/Lib/slang-compiler.lib")
        set(slang_library slang-compiler)
    else()
        set(slang_library slang)
    endif()
    add_library(slang::slang SHARED IMPORTED)
    set_target_properties(slang::slang PROPERTIES
        IMPORTED_IMPLIB "${slang_sdk}/Lib/${slang_library}.lib"
        IMPORTED_LOCATION "${slang_sdk}/Bin/${slang_library}.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${slang_sdk}/Include/slang"
        INTERFACE_COMPILE_DEFINITIONS SLANG_DYNAMIC
    )
    add_executable(slang::slangc IMPORTED)
    set_target_properties(slang::slangc PROPERTIES
        IMPORTED_LOCATION "${slang_sdk}/Bin/slangc.exe")
endif()

if(NOT TARGET slang)
    add_library(slang ALIAS slang::slang)
endif()
set(ELLEN_SLANG_RUNTIME "$<TARGET_FILE:slang::slang>")
find_file(ELLEN_DXC_DLL dxcompiler.dll HINTS "$ENV{VULKAN_SDK}/Bin" ENV PATH)
set(SLANG_RHI_BUILD_FROM_SLANG_REPO ON)
set(SLANG_RHI_FETCH_SLANG OFF CACHE BOOL "" FORCE)
set(SLANG_RHI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SLANG_RHI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SLANG_RHI_INSTALL OFF CACHE BOOL "" FORCE)
foreach(backend CPU CUDA OPTIX WGPU METAL VULKAN D3D11 AGILITY_SDK NVAPI AFTERMATH)
    set(SLANG_RHI_ENABLE_${backend} OFF CACHE BOOL "" FORCE)
endforeach()
set(SLANG_RHI_ENABLE_D3D12 ON CACHE BOOL "" FORCE)
if(ELLEN_DXC_DLL)
    set(SLANG_RHI_FETCH_DXC OFF CACHE BOOL "" FORCE)
    list(APPEND ELLEN_SLANG_RUNTIME "${ELLEN_DXC_DLL}")
    get_filename_component(ellen_dxc_directory "${ELLEN_DXC_DLL}" DIRECTORY)
    file(GLOB ellen_windows_kit_bins LIST_DIRECTORIES true
        "C:/Program Files (x86)/Windows Kits/10/bin/*/x64"
        "C:/Program Files/Windows Kits/10/bin/*/x64")
    list(SORT ellen_windows_kit_bins ORDER DESCENDING)
    find_file(ELLEN_DXIL_DLL dxil.dll
        HINTS "${ellen_dxc_directory}" ${ellen_windows_kit_bins} ENV PATH)
    if(ELLEN_DXIL_DLL)
        list(APPEND ELLEN_SLANG_RUNTIME "${ELLEN_DXIL_DLL}")
    endif()
else()
    set(SLANG_RHI_FETCH_DXC ON CACHE BOOL "" FORCE)
endif()

FetchContent_Declare(slang_rhi
    GIT_REPOSITORY https://github.com/shader-slang/slang-rhi.git
    GIT_TAG 82c03494bed8e2d42d65555e33b30a18d3d8f071
)
FetchContent_Declare(ellen_tinygltf
    GIT_REPOSITORY https://github.com/syoyo/tinygltf.git
    GIT_TAG 488a70a3df62a4df1a736e9e56fb8836580c4888
    SOURCE_SUBDIR headers-only
)
FetchContent_Declare(dear_imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG 8936b58fe26e8c3da834b8f60b06511d537b4c63
)
FetchContent_MakeAvailable(slang_rhi ellen_tinygltf dear_imgui)
if(SLANG_RHI_FETCH_DXC)
    list(APPEND ELLEN_SLANG_RUNTIME "${slang_rhi_BINARY_DIR}/dxcompiler.dll" "${slang_rhi_BINARY_DIR}/dxil.dll")
endif()

add_library(ellen_imgui STATIC
    "${dear_imgui_SOURCE_DIR}/imgui.cpp"
    "${dear_imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${dear_imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${dear_imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${dear_imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${dear_imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
    "${dear_imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp"
)
target_include_directories(ellen_imgui SYSTEM PUBLIC "${dear_imgui_SOURCE_DIR}")
target_link_libraries(ellen_imgui PRIVATE d3d11 d3dcompiler dwmapi)
