#include "adapter.hpp"
#include "bootstrap.hpp"
#include "i18n.hpp"
#include "logger.hpp"
#include "settings.hpp"
#include "tray.hpp"
#include "ui_host.hpp"
#include "utility.hpp"

#include <Windows.h>
#include <Shellapi.h>
#include <MddBootstrap.h>

#include <filesystem>
#include <string>
#include <vector>

namespace bnp {
namespace {

std::filesystem::path executablePath() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length == path.size()) return {};
    path.resize(length);
    return path;
}

int reportError(StrId id, const std::string& detail = {}) {
    const std::wstring text = detail.empty() ? tr(id) : trFormat(id, {widen(detail)});
    MessageBoxW(nullptr, text.c_str(), L"BNet-Patcher", MB_OK | MB_ICONERROR);
    return 1;
}

// CLI diagnostic stdout/stderr stays English-only (not localized), like build scripts and logs.
void commandOutput(std::string_view message, bool error = false) {
    const HANDLE handle = GetStdHandle(error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (!handle || handle == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(handle, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
}

int commandError(std::string_view message) {
    const std::string text = std::string(message) + "\n";
    commandOutput(text, true);
    return 1;
}

void prepareCommandConsole() {
    if (!GetStdHandle(STD_OUTPUT_HANDLE)) AttachConsole(ATTACH_PARENT_PROCESS);
}

int scanCommand(const std::vector<std::wstring>& arguments, const std::filesystem::path& directory) {
    auto loaded = loadSettings(directory);
    if (!loaded.error.empty()) return commandError("Failed to load settings: " + loaded.error);
    auto settings = loaded.settings;
    std::filesystem::path output;
    for (std::size_t i = 2; i < arguments.size(); ++i) {
        if (i + 1 >= arguments.size()) return commandError("Missing path value for scan argument.");
        if (arguments[i] == L"--product-db") settings.productDatabase = arguments[++i];
        else if (arguments[i] == L"--cache") settings.configurationCache = arguments[++i];
        else if (arguments[i] == L"--output") output = arguments[++i];
        else return commandError("Unknown scan argument.");
    }
    const auto result = readOnlyScan(settings).dump(2) + "\n";
    if (!output.empty() && !writeTextAtomic(output, result)) return commandError("Failed to write scan output file.");
    if (output.empty()) commandOutput(result);
    return 0;
}

int verifyCommand(const std::vector<std::wstring>& arguments, const std::filesystem::path& directory) {
    if (arguments.size() < 3) return commandError("Path to the Agent.exe to verify read-only is required.");
    const auto signatureDirectory = arguments.size() >= 4
        ? std::filesystem::path(arguments[3]) : directory / L"signatures";
    const auto result = verifyAgentAdapter(arguments[2], signatureDirectory);
    if (!result.adapter) return commandError("Agent verification failed: " + result.error);
    commandOutput("Agent " + result.adapter->version + " adapter verification passed.\n");
    return 0;
}

void notifyExistingInstance() {
    HWND existing = nullptr;
    for (int attempt = 0; attempt < 50; ++attempt) {
        existing = FindWindowW(L"BNet-Patcher.MessageWindow", L"BNet-Patcher");
        if (existing) break;
        Sleep(100);
    }
    if (existing) SendNotifyMessageW(existing, WM_SHOW_STATUS_MESSAGE, 0, 0);
}

} // namespace
} // namespace bnp

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argumentCount = 0;
    const auto rawArguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    if (!rawArguments) return bnp::reportError(bnp::StrId::MsgCommandLineParse);
    std::vector<std::wstring> arguments(rawArguments, rawArguments + argumentCount);
    LocalFree(rawArguments);
    const auto executable = bnp::executablePath();
    if (executable.empty()) return bnp::reportError(bnp::StrId::MsgExeDirUnknown);
    const auto directory = executable.parent_path();

    // Read-only CLI diagnostics run before single-instance, WinUI and Runtime bootstrap.
    if (arguments.size() > 1 && arguments[1] == L"--scan") {
        bnp::prepareCommandConsole();
        return bnp::scanCommand(arguments, directory);
    }
    if (arguments.size() > 1 && arguments[1] == L"--verify-agent") {
        bnp::prepareCommandConsole();
        return bnp::verifyCommand(arguments, directory);
    }

    const HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\BNet-Patcher.SingleInstance");
    if (!mutex) return bnp::reportError(bnp::StrId::MsgMutexCreateFailed);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        bnp::notifyExistingInstance();
        CloseHandle(mutex);
        return 0;
    }

    std::string error;
    if (!bnp::ensurePortableDirectories(directory, error)) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return bnp::reportError(bnp::StrId::MsgDirNotWritable, error);
    }
    auto loaded = bnp::loadSettings(directory);
    if (!loaded.error.empty()) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return bnp::reportError(bnp::StrId::MsgSettingsLoadFailed, loaded.error);
    }
    bnp::setActiveUiLanguage(bnp::resolveUiLanguage(loaded.settings.uiLanguage));

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const auto bootstrap = bnp::initializeAppRuntime(&MddBootstrapInitialize2, true);
    if (!bootstrap.initialized) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return 1;
    }

    const int exitCode = bnp::runWinUiHost(instance, loaded.settings, directory, executable);
    MddBootstrapShutdown();
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return exitCode;
}
