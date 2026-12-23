cmake_minimum_required(VERSION 3.24)
project(BnpNativePayload LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "The Agent payload must be built for Win32/x86")
endif()
if(NOT DETOURS_SOURCE_DIR OR NOT BNP_SOURCE_DIR)
    message(FATAL_ERROR "DETOURS_SOURCE_DIR and BNP_SOURCE_DIR are required")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(detours STATIC
    "${DETOURS_SOURCE_DIR}/src/detours.cpp"
    "${DETOURS_SOURCE_DIR}/src/modules.cpp"
    "${DETOURS_SOURCE_DIR}/src/disasm.cpp"
    "${DETOURS_SOURCE_DIR}/src/image.cpp"
    "${DETOURS_SOURCE_DIR}/src/disolx86.cpp"
    "${DETOURS_SOURCE_DIR}/src/disolx64.cpp"
    "${DETOURS_SOURCE_DIR}/src/disolia64.cpp"
    "${DETOURS_SOURCE_DIR}/src/disolarm.cpp"
    "${DETOURS_SOURCE_DIR}/src/disolarm64.cpp"
)
target_include_directories(detours PUBLIC "${DETOURS_SOURCE_DIR}/src")
target_compile_definitions(detours PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(detours PRIVATE /W3 /EHsc /utf-8)

add_library(agent-hook-x86 SHARED agent_hook.cpp)
target_include_directories(agent-hook-x86 PRIVATE "${BNP_SOURCE_DIR}/src")
target_link_libraries(agent-hook-x86 PRIVATE detours)
target_compile_definitions(agent-hook-x86 PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(agent-hook-x86 PRIVATE /W4 /permissive- /EHsc /utf-8)

add_library(native-injection-probe SHARED tests/probe.cpp)
target_compile_definitions(native-injection-probe PRIVATE UNICODE _UNICODE)
set_target_properties(native-injection-probe PROPERTIES OUTPUT_NAME "native-injection-probe")

add_executable(native-test-target tests/target.cpp)
target_compile_definitions(native-test-target PRIVATE UNICODE _UNICODE)

add_executable(native-policy-tests tests/policy_tests.cpp)
target_include_directories(native-policy-tests PRIVATE "${BNP_SOURCE_DIR}/src")
target_link_libraries(native-policy-tests PRIVATE detours)
target_compile_definitions(native-policy-tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(native-policy-tests PRIVATE /W4 /permissive- /EHsc /utf-8)
