cmake_minimum_required(VERSION 3.24)
project(BNetPatcher VERSION 0.3.0 LANGUAGES CXX)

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
    src/accounts.cpp
)
target_include_directories(bnp_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(bnp_core PUBLIC nlohmann_json::nlohmann_json bcrypt crypt32 advapi32 shell32)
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
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif()

    set(BNP_MSBUILD_EXE "" CACHE FILEPATH "Path to MSBuild.exe used to build the WinUI 3 frontend")
    if(NOT BNP_MSBUILD_EXE)
        set(_msbuild_candidates
            "$ENV{VSINSTALLDIR}/MSBuild/Current/Bin/MSBuild.exe"
        )
        foreach(candidate IN LISTS _msbuild_candidates)
            if(EXISTS "${candidate}")
                set(BNP_MSBUILD_EXE "${candidate}" CACHE FILEPATH "Path to MSBuild.exe used to build the WinUI 3 frontend" FORCE)
                break()
            endif()
        endforeach()
    endif()
    if(NOT BNP_MSBUILD_EXE)
        set(_vswhere "$ENV{ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe")
        if(EXISTS "${_vswhere}")
            execute_process(
                COMMAND "${_vswhere}" -latest -products * -requires Microsoft.Component.MSBuild -property installationPath
                OUTPUT_VARIABLE _vs_install_dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
            )
            if(_vs_install_dir AND EXISTS "${_vs_install_dir}/MSBuild/Current/Bin/MSBuild.exe")
                set(BNP_MSBUILD_EXE "${_vs_install_dir}/MSBuild/Current/Bin/MSBuild.exe" CACHE FILEPATH "Path to MSBuild.exe used to build the WinUI 3 frontend" FORCE)
            endif()
        endif()
    endif()
    if(NOT BNP_MSBUILD_EXE OR NOT EXISTS "${BNP_MSBUILD_EXE}")
        message(FATAL_ERROR "MSBuild.exe is required to build the WinUI 3 frontend (set BNP_MSBUILD_EXE)")
    endif()

    set(BNP_PLATFORM_TOOLSET "" CACHE STRING "MSVC PlatformToolset for the WinUI vcxproj")
    if(NOT BNP_PLATFORM_TOOLSET)
        if(MSVC_VERSION GREATER_EQUAL 1950)
            set(BNP_PLATFORM_TOOLSET "v145" CACHE STRING "MSVC PlatformToolset for the WinUI vcxproj" FORCE)
        else()
            set(BNP_PLATFORM_TOOLSET "v143" CACHE STRING "MSVC PlatformToolset for the WinUI vcxproj" FORCE)
        endif()
    endif()

    # Require Microsoft's official MSBuild C++ XAML targets and Windows Store application-type props.
    # The UI project follows Microsoft's official WinUI C++ unpackaged model and is imported by VC targets.
    get_filename_component(_bnp_vs_bin_dir "${BNP_MSBUILD_EXE}" DIRECTORY)
    get_filename_component(_bnp_vs_current_dir "${_bnp_vs_bin_dir}" DIRECTORY)
    get_filename_component(_bnp_vs_msbuild_dir "${_bnp_vs_current_dir}" DIRECTORY)
    get_filename_component(_bnp_vs_install_dir "${_bnp_vs_msbuild_dir}" DIRECTORY)
    file(GLOB _bnp_official_xaml_targets
        "${_bnp_vs_install_dir}/MSBuild/Microsoft/WindowsXaml/v*/Microsoft.Windows.UI.Xaml.CPP.Targets")
    file(GLOB _bnp_store_default_props
        "${_bnp_vs_install_dir}/MSBuild/Microsoft/VC/v*/Application Type/Windows Store/10.0/Default.props")
    if(NOT _bnp_official_xaml_targets OR NOT _bnp_store_default_props)
        message(FATAL_ERROR
            "Microsoft official MSBuild C++ XAML targets are not installed in this Visual Studio instance "
            "(expected MSBuild/Microsoft/WindowsXaml/v*/Microsoft.Windows.UI.Xaml.CPP.Targets and "
            "MSBuild/Microsoft/VC/v*/Application Type/Windows Store/10.0/Default.props under ${_bnp_vs_install_dir}).\n"
            "Recommended: run the project's dependency check/install script (shares checks with scripts/build.ps1, installs only missing items): "
            "pwsh -File scripts/install-build-deps.ps1 (or powershell.exe -File scripts/install-build-deps.ps1 on Windows PowerShell 5.1).\n"
            "Manual minimal-closure install via Microsoft's official installer (close any open VS Installer window first):\n"
            "  \"C:/Program Files (x86)/Microsoft Visual Studio/Installer/setup.exe\" modify --installPath \"${_bnp_vs_install_dir}\" "
            "--add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive\n"
            "(component type is Component, not Workload; ~347 MiB download closure; does not pull C# Roslyn, .NET 4.8 SDK or ClickOnce).\n"
            "GUI-only alternative: Visual Studio Installer -> Modify -> Individual components (单个组件), check "
            "'.NET WinUI 应用开发工具' (Microsoft.VisualStudio.Component.WindowsAppSdkSupport.CSharp), noting it pulls many C#/.NET "
            "sub-components (~8 GB preview space). This project uses Microsoft's official XAML targets only; custom "
            "NativeXaml.targets orchestration has been removed and is not used as a fallback.")
    endif()

    set(BNP_WINUI_PROJ "${CMAKE_CURRENT_SOURCE_DIR}/ui/BNet-Patcher.WinUI.vcxproj")
    set(BNP_WINUI_INT_DIR "${CMAKE_CURRENT_BINARY_DIR}/winui-obj")
    set(BNP_WINUI_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/winui-bin")
    set(BNP_APP_DIR "${CMAKE_CURRENT_BINARY_DIR}/app")
    set(BNP_WINUI_STAMP "${CMAKE_CURRENT_BINARY_DIR}/winui-build.stamp")

    set(BNP_MSBUILD_PROPERTIES
        "-p:Configuration=${CMAKE_BUILD_TYPE}"
        "-p:Platform=x64"
        "-p:PlatformToolset=${BNP_PLATFORM_TOOLSET}"
        "-p:BaseIntermediateOutputPath=${BNP_WINUI_INT_DIR}/"
        "-p:BnpIntDir=${BNP_WINUI_INT_DIR}/"
        "-p:BnpOutDir=${BNP_WINUI_BIN_DIR}/"
        "-p:BnpSourceDir=${CMAKE_CURRENT_SOURCE_DIR}/src"
        "-p:BnpUiDir=${CMAKE_CURRENT_SOURCE_DIR}/ui"
        "-p:BnpCoreLibPath=${CMAKE_CURRENT_BINARY_DIR}/bnp_core.lib"
        "-p:BnpJsonIncludeDir=${nlohmann_json_SOURCE_DIR}/include"
    )

    # Restore once at configure time so Foundation/Runtime headers and Bootstrap.lib are
    # available for compiling and linking the native Bootstrapper unit test target.
    execute_process(
        COMMAND "${BNP_MSBUILD_EXE}" "${BNP_WINUI_PROJ}" -t:Restore -m -nodeReuse:false -nologo -v:minimal
            ${BNP_MSBUILD_PROPERTIES}
        RESULT_VARIABLE _restore_result
        OUTPUT_VARIABLE _restore_stdout
        ERROR_VARIABLE _restore_stderr
    )
    if(NOT _restore_result EQUAL 0)
        message(FATAL_ERROR "WinUI NuGet restore failed (${_restore_result}):\n${_restore_stdout}\n${_restore_stderr}")
    endif()

    if(DEFINED ENV{NUGET_PACKAGES} AND NOT "$ENV{NUGET_PACKAGES}" STREQUAL "")
        set(_nuget_root "$ENV{NUGET_PACKAGES}")
    else()
        set(_nuget_root "$ENV{USERPROFILE}/.nuget/packages")
    endif()
    cmake_path(CONVERT "${_nuget_root}" TO_CMAKE_PATH_LIST _pkg_folder NORMALIZE)

    set(BNP_WASDK_FOUNDATION_DIR "${_pkg_folder}/microsoft.windowsappsdk.foundation/1.8.250906002")
    set(BNP_WASDK_RUNTIME_DIR "${_pkg_folder}/microsoft.windowsappsdk.runtime/1.8.250907003")
    set(BNP_WASDK_BOOTSTRAP_INCLUDE "${BNP_WASDK_FOUNDATION_DIR}/include;${BNP_WASDK_RUNTIME_DIR}/include")
    set(BNP_WASDK_BOOTSTRAP_LIB "${BNP_WASDK_FOUNDATION_DIR}/lib/native/x64/Microsoft.WindowsAppRuntime.Bootstrap.lib")
    set(BNP_WASDK_BOOTSTRAP_DLL "${BNP_WASDK_FOUNDATION_DIR}/runtimes/win-x64/native/Microsoft.WindowsAppRuntime.Bootstrap.dll")
    if(NOT EXISTS "${BNP_WASDK_BOOTSTRAP_LIB}" OR NOT EXISTS "${BNP_WASDK_BOOTSTRAP_DLL}")
        message(FATAL_ERROR "Windows App SDK Foundation NuGet binaries are incomplete under ${_pkg_folder}")
    endif()

    add_custom_target(copy_native_payload ALL
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${BNP_PAYLOAD_BINARY_DIR}/$<CONFIG>/agent-hook-x86.dll"
            "${CMAKE_CURRENT_BINARY_DIR}/agent-hook-x86.dll"
    )
    add_dependencies(copy_native_payload native_payload)

    set(BNP_WINUI_OUTPUTS
        "${BNP_APP_DIR}/BNet-Patcher.exe"
        "${BNP_APP_DIR}/Microsoft.WindowsAppRuntime.Bootstrap.dll"
        "${BNP_APP_DIR}/App.xbf"
        "${BNP_APP_DIR}/MainWindow.xbf"
        "${BNP_APP_DIR}/BNet-Patcher.pri"
        "${BNP_APP_DIR}/agent-hook-x86.dll"
        "${CMAKE_CURRENT_BINARY_DIR}/BNet-Patcher.exe"
        "${CMAKE_CURRENT_BINARY_DIR}/Microsoft.WindowsAppRuntime.Bootstrap.dll"
    )

    set(BNP_MSBUILD_RUN_COMMON
        "-DBNP_MSBUILD=${BNP_MSBUILD_EXE}"
        "-DBNP_PROJECT=${BNP_WINUI_PROJ}"
        "-DBNP_CONFIG=$<CONFIG>"
        "-DBNP_TOOLSET=${BNP_PLATFORM_TOOLSET}"
        "-DBNP_INT=${BNP_WINUI_INT_DIR}"
        "-DBNP_OUT=${BNP_WINUI_BIN_DIR}"
        "-DBNP_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src"
        "-DBNP_UI_DIR=${CMAKE_CURRENT_SOURCE_DIR}/ui"
        "-DBNP_CORE_LIB=${CMAKE_CURRENT_BINARY_DIR}/bnp_core.lib"
        "-DBNP_JSON_INCLUDE=${nlohmann_json_SOURCE_DIR}/include"
        "-DBNP_LOG_DIR=${CMAKE_CURRENT_BINARY_DIR}/winui-logs"
    )

    add_custom_command(
        OUTPUT ${BNP_WINUI_OUTPUTS}
        BYPRODUCTS "${BNP_WINUI_STAMP}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${BNP_WINUI_INT_DIR}" "${BNP_WINUI_BIN_DIR}" "${BNP_APP_DIR}"
        COMMAND "${CMAKE_COMMAND}" "-DBNP_MODE=Restore" ${BNP_MSBUILD_RUN_COMMON}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunMsBuild.cmake"
        COMMAND "${CMAKE_COMMAND}" "-DBNP_MODE=Build" ${BNP_MSBUILD_RUN_COMMON}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunMsBuild.cmake"
        COMMAND "${CMAKE_COMMAND}"
            "-DBNP_BIN_DIR=${BNP_WINUI_BIN_DIR}"
            "-DBNP_PAYLOAD_DLL=${BNP_PAYLOAD_BINARY_DIR}/$<CONFIG>/agent-hook-x86.dll"
            "-DBNP_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DBNP_STAGE_DIR=${BNP_APP_DIR}"
            "-DBNP_ROOT_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageWinUiApp.cmake"
        COMMAND "${CMAKE_COMMAND}" -E touch "${BNP_WINUI_STAMP}"
        DEPENDS
            bnp_core
            copy_native_payload
            "${BNP_WINUI_PROJ}"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/packages.lock.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/App.xaml"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/MainWindow.xaml"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/MainWindow.idl"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/app.manifest"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageWinUiApp.cmake"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunMsBuild.cmake"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/bootstrap.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/bootstrap.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/tray.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/tray.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/ui_host.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/status_text.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/controller.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/agent.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/process.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/startup.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/accounts.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/accounts.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/app_host.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/ui_session.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/ui_session.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/host_context.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/App.xaml.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/App.xaml.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/MainWindow.xaml.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/MainWindow.xaml.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/pch.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/ui/pch.h"
        VERBATIM
    )
    add_custom_target(BNet-Patcher ALL DEPENDS ${BNP_WINUI_OUTPUTS})
    add_dependencies(BNet-Patcher bnp_core native_payload copy_native_payload)
endif()

if(BUILD_TESTING)
    add_executable(bnp_tests tests/test_main.cpp)
    target_link_libraries(bnp_tests PRIVATE bnp_core)
    target_compile_options(bnp_tests PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    add_test(NAME bnp_unit_tests COMMAND bnp_tests "${CMAKE_CURRENT_SOURCE_DIR}/signatures")

    add_executable(bnp_account_tests tests/account_tests.cpp)
    target_link_libraries(bnp_account_tests PRIVATE bnp_core)
    target_compile_options(bnp_account_tests PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
    add_test(NAME bnp_account_tests COMMAND bnp_account_tests)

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

    if(BNP_BUILD_APP)
        add_executable(bnp_bootstrap_tests tests/bootstrap_tests.cpp src/bootstrap.cpp)
        target_include_directories(bnp_bootstrap_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src" ${BNP_WASDK_BOOTSTRAP_INCLUDE}
        )
        target_compile_definitions(bnp_bootstrap_tests PRIVATE NOMINMAX UNICODE _UNICODE)
        target_link_libraries(bnp_bootstrap_tests PRIVATE "${BNP_WASDK_BOOTSTRAP_LIB}")
        target_compile_options(bnp_bootstrap_tests PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
        add_custom_command(TARGET bnp_bootstrap_tests POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${BNP_WASDK_BOOTSTRAP_DLL}"
                "$<TARGET_FILE_DIR:bnp_bootstrap_tests>/Microsoft.WindowsAppRuntime.Bootstrap.dll"
        )
        add_test(NAME bnp_bootstrap COMMAND bnp_bootstrap_tests)
    endif()
endif()
