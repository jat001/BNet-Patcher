# Runs MSBuild for the WinUI project, keeping full logs on disk while printing concise
# progress on success and complete captured output on failure.

set(args
    "${BNP_PROJECT}"
    "-t:${BNP_MODE}"
    "-m"
    "-nodeReuse:false"
    "-nologo"
    "-v:minimal"
    "-p:Configuration=${BNP_CONFIG}"
    "-p:Platform=x64"
    "-p:PlatformToolset=${BNP_TOOLSET}"
    "-p:BaseIntermediateOutputPath=${BNP_INT}/"
    "-p:BnpIntDir=${BNP_INT}/"
    "-p:BnpOutDir=${BNP_OUT}/"
    "-p:BnpSourceDir=${BNP_SOURCE_DIR}"
    "-p:BnpUiDir=${BNP_UI_DIR}"
    "-p:BnpCoreLibPath=${BNP_CORE_LIB}"
    "-p:BnpJsonIncludeDir=${BNP_JSON_INCLUDE}"
)

file(MAKE_DIRECTORY "${BNP_LOG_DIR}")
set(stdout_log "${BNP_LOG_DIR}/msbuild-${BNP_MODE}.stdout.log")
set(stderr_log "${BNP_LOG_DIR}/msbuild-${BNP_MODE}.stderr.log")

execute_process(
    COMMAND "${BNP_MSBUILD}" ${args}
    RESULT_VARIABLE result
    OUTPUT_FILE "${stdout_log}"
    ERROR_FILE "${stderr_log}"
)

if(NOT result EQUAL 0)
    message("MSBuild ${BNP_MODE} failed with exit code ${result}. Stdout log: ${stdout_log}")
    if(EXISTS "${stdout_log}")
        file(READ "${stdout_log}" stdout_text)
        message("${stdout_text}")
    endif()
    if(EXISTS "${stderr_log}")
        file(READ "${stderr_log}" stderr_text)
        message("${stderr_text}")
    endif()
    message(FATAL_ERROR "MSBuild ${BNP_MODE} failed")
endif()

message(STATUS "MSBuild ${BNP_MODE} succeeded (logs in ${BNP_LOG_DIR})")
