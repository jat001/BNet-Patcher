cmake_minimum_required(VERSION 3.24)
project(BNetPatcher VERSION 0.1.0 LANGUAGES CXX)

include(FetchContent)
include(CTest)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(BNP_BUILD_APP "Build the Windows tray application" ON)
set(BNP_FRIDA_VERSION "17.32.1" CACHE STRING "frida-core devkit version")

FetchContent_Declare(
    nlohmann_json
    URL "https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz"
    URL_HASH "SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

add_library(bnp_core
    src/utility.cpp
    src/product.cpp
    src/adapter.cpp
    src/settings.cpp
    src/logger.cpp
)
target_include_directories(bnp_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(bnp_core PUBLIC nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(bnp_core PUBLIC
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
)
if(MSVC)
    target_compile_options(bnp_core PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
endif()

if(BNP_BUILD_APP)
    if(NOT WIN32)
        message(FATAL_ERROR "The tray application is only available on Windows")
    endif()

    FetchContent_Declare(
        frida_devkit
        URL "https://github.com/frida/frida/releases/download/${BNP_FRIDA_VERSION}/frida-core-devkit-${BNP_FRIDA_VERSION}-windows-x86_64.tar.xz"
        URL_HASH "SHA256=ca40704c18bc1a1993a47dce7564e91d8630a80192773085135060d6ba2d5511"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(frida_devkit)

    set(FRIDA_INCLUDE_DIR "${frida_devkit_SOURCE_DIR}" CACHE INTERNAL "")
    set(FRIDA_LIBRARY "${frida_devkit_SOURCE_DIR}/frida-core.lib" CACHE INTERNAL "")
    if(NOT EXISTS "${FRIDA_LIBRARY}")
        message(FATAL_ERROR "The frida-core devkit layout is not the expected static Windows x86_64 layout")
    endif()

    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/agent_hook.js" BNP_AGENT_HOOK_SOURCE)
    configure_file(src/agent_script.cpp.in "${CMAKE_CURRENT_BINARY_DIR}/agent_script.cpp" @ONLY)

    add_executable(BNet-Patcher WIN32
        src/main.cpp
        src/tray.cpp
        src/controller.cpp
        src/process.cpp
        src/agent.cpp
        src/startup.cpp
        "${CMAKE_CURRENT_BINARY_DIR}/agent_script.cpp"
    )
    target_include_directories(BNet-Patcher PRIVATE "${FRIDA_INCLUDE_DIR}")
    target_link_libraries(BNet-Patcher PRIVATE
        bnp_core "${FRIDA_LIBRARY}"
        comctl32 shell32 ole32 wbemuuid comsuppw setupapi user32 gdi32 advapi32
    )
    if(MSVC)
        target_compile_options(BNet-Patcher PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    endif()
    add_custom_command(TARGET BNet-Patcher POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:BNet-Patcher>/signatures"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/signatures"
            "$<TARGET_FILE_DIR:BNet-Patcher>/signatures"
    )
endif()

if(BUILD_TESTING)
    add_executable(bnp_tests tests/test_main.cpp)
    target_link_libraries(bnp_tests PRIVATE bnp_core)
    if(MSVC)
        target_compile_options(bnp_tests PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    endif()
    if(BUILD_TESTING)
        target_sources(bnp_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/agent_script.cpp")
    endif()
    add_test(NAME bnp_unit_tests COMMAND bnp_tests "${CMAKE_CURRENT_SOURCE_DIR}/signatures")
endif()
