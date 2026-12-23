# Stages the minimal framework-dependent application directory from MSBuild output.
# Only allowlisted runtime files are copied (no PDB, .winmd intermediate, or WebView2 copy-local files).

set(required_from_bin
    "BNet-Patcher.exe"
    "Microsoft.WindowsAppRuntime.Bootstrap.dll"
    "App.xbf"
    "MainWindow.xbf"
    "BNet-Patcher.pri"
)

foreach(name IN LISTS required_from_bin)
    if(NOT EXISTS "${BNP_BIN_DIR}/${name}")
        message(FATAL_ERROR "WinUI build output is missing required runtime file: ${BNP_BIN_DIR}/${name}")
    endif()
endforeach()

if(NOT EXISTS "${BNP_PAYLOAD_DLL}")
    message(FATAL_ERROR "Native x86 payload DLL is missing: ${BNP_PAYLOAD_DLL}")
endif()

file(REMOVE_RECURSE "${BNP_STAGE_DIR}")
file(MAKE_DIRECTORY "${BNP_STAGE_DIR}/signatures")

foreach(name IN LISTS required_from_bin)
    file(COPY_FILE "${BNP_BIN_DIR}/${name}" "${BNP_STAGE_DIR}/${name}")
    # Also place the runnable set next to CMake's root build directory for scripts that use it directly.
    file(COPY_FILE "${BNP_BIN_DIR}/${name}" "${BNP_ROOT_DIR}/${name}" ONLY_IF_DIFFERENT)
endforeach()

file(COPY_FILE "${BNP_PAYLOAD_DLL}" "${BNP_STAGE_DIR}/agent-hook-x86.dll")
file(COPY_FILE "${BNP_PAYLOAD_DLL}" "${BNP_ROOT_DIR}/agent-hook-x86.dll" ONLY_IF_DIFFERENT)

file(MAKE_DIRECTORY "${BNP_ROOT_DIR}/signatures")
file(GLOB signature_files "${BNP_SOURCE_DIR}/signatures/*.json")
foreach(path IN LISTS signature_files)
    get_filename_component(file_name "${path}" NAME)
    file(COPY_FILE "${path}" "${BNP_STAGE_DIR}/signatures/${file_name}")
    file(COPY_FILE "${path}" "${BNP_ROOT_DIR}/signatures/${file_name}" ONLY_IF_DIFFERENT)
endforeach()

message(STATUS "Staged WinUI app directory: ${BNP_STAGE_DIR}")
