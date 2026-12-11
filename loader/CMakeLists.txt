cmake_minimum_required(VERSION 3.20)
project(sensecore_loader LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/dependencies/imgui")

option(SC_PRODUCTION "Build with production TLS/API defaults" OFF)
option(USE_VMPROTECT "Link VMProtect SDK markers (pack the output afterwards)" OFF)
set(VMPROTECT_ROOT "" CACHE PATH
    "VMProtect Ultimate installation directory")

add_executable(loader WIN32
    main.cpp
    stb_impl.cpp
    src/net/api_client.cpp
    src/security/anti_debug.cpp
    src/security/crypto.cpp
    src/security/hwid.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_impl_dx9.cpp
    ${IMGUI_DIR}/imgui_impl_win32.cpp)

target_include_directories(loader PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/dependencies
    ${IMGUI_DIR})

if(SC_PRODUCTION)
    target_compile_definitions(loader PRIVATE SC_PRODUCTION=1)
endif()

if(USE_VMPROTECT)
    target_include_directories(loader PRIVATE "${VMPROTECT_ROOT}/Include/C")
    target_compile_definitions(loader PRIVATE USE_VMPROTECT=1)
    target_link_libraries(loader PRIVATE
        "${VMPROTECT_ROOT}/Lib/Windows/MinGW/VMProtectSDK32.a")
endif()

target_link_libraries(loader PRIVATE
    d3d9
    dwmapi
    dxguid
    winmm
    imm32
    windowscodecs
    shlwapi
    ole32
    advapi32
    winhttp
    bcrypt
    crypt32)

if(MINGW)
    target_link_options(loader PRIVATE -mwindows -static -static-libgcc -static-libstdc++)
endif()
