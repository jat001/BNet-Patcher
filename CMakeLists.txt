cmake_minimum_required(VERSION 3.24)
project(BNetPatcher VERSION 0.2.0 LANGUAGES CXX)

include(FetchContent)
include(ExternalProject)
include(CTest)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(BNP_BUILD_APP "Build the Windows tray application" ON)
if(NOT BNP_PAYLOAD_GENERATOR)
    if(MSVC_VERSION GREATER_EQUAL 1950)
        set(BNP_PAYLOAD_GENERATOR "Visual Studio 18 2026" CACHE STRING "Generator for the x86 payload")
    else()
        set(BNP_PAYLOAD_GENERATOR "Visual Studio 17 2022" CACHE STRING "Generator for the x86 payload")
    endif()
endif()

FetchContent_Declare(
    nlohmann_json
    URL "https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz"
    URL_HASH "SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

FetchContent_Declare(
    detours
    URL "https://github.com/microsoft/Detours/archive/refs/tags/v4.0.1.tar.gz"
    URL_HASH "SHA256=75df7f1f084acaf83c3b96a90328e93823c2506a97363d50556f1ee700c81f68"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _bnp_no_cmake
)
FetchContent_MakeAvailable(detours)

set(BNP_PAYLOAD_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/payload-build")
ExternalProject_Add(native_payload
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/payload"
    BINARY_DIR "${BNP_PAYLOAD_BINARY_DIR}"
    CMAKE_GENERATOR "${BNP_PAYLOAD_GENERATOR}"
    CMAKE_ARGS
        -A Win32
        "-DDETOURS_SOURCE_DIR=${detours_SOURCE_DIR}"
        "-DBNP_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
    BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --config $<CONFIG>
        --target agent-hook-x86 native-injection-probe native-test-target native-policy-tests
    INSTALL_COMMAND ""
    BUILD_ALWAYS TRUE
)

add_library(bnp_core
    src/utility.cpp
    src/product.cpp
    src/adapter.cpp
    src/settings.cpp
    src/logger.cpp
    src/native_injector.cpp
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
    if(NOT WIN32 OR NOT MSVC)
        message(FATAL_ERROR "The native tray application requires Windows and MSVC")
    endif()
    add_executable(BNet-Patcher WIN32
        src/main.cpp
        src/tray.cpp
        src/controller.cpp
        src/process.cpp
        src/agent.cpp
        src/startup.cpp
    )
    add_dependencies(BNet-Patcher native_payload)
    target_link_libraries(BNet-Patcher PRIVATE
        bnp_core comctl32 shell32 ole32 wbemuuid comsuppw user32 gdi32 advapi32
    )
    target_compile_options(BNet-Patcher PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    add_custom_target(copy_native_payload ALL
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${BNP_PAYLOAD_BINARY_DIR}/$<CONFIG>/agent-hook-x86.dll"
            "$<TARGET_FILE_DIR:BNet-Patcher>/agent-hook-x86.dll"
    )
    add_dependencies(copy_native_payload native_payload)
    add_dependencies(BNet-Patcher copy_native_payload)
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
    target_compile_options(bnp_tests PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    add_test(NAME bnp_unit_tests COMMAND bnp_tests "${CMAKE_CURRENT_SOURCE_DIR}/signatures")

    add_executable(bnp_native_injection_tests tests/native_injection_tests.cpp)
    target_link_libraries(bnp_native_injection_tests PRIVATE bnp_core)
    target_compile_options(bnp_native_injection_tests PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    add_dependencies(bnp_native_injection_tests native_payload)
    add_test(NAME bnp_native_injection
        COMMAND bnp_native_injection_tests
            "${BNP_PAYLOAD_BINARY_DIR}/$<CONFIG>/native-test-target.exe"
            "${BNP_PAYLOAD_BINARY_DIR}/$<CONFIG>/native-injection-probe.dll"
    )
    add_test(NAME bnp_native_policy
        COMMAND "${BNP_PAYLOAD_BINARY_DIR}/$<CONFIG>/native-policy-tests.exe"
    )
endif()
