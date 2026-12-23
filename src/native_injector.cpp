#include "native_injector.hpp"

#include "utility.hpp"

#include <Windows.h>
#include <TlHelp32.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>

namespace bnp::native {
namespace {

struct Section {
    std::uint32_t rva = 0;
    std::uint32_t rawOffset = 0;
    std::uint32_t rawSize = 0;
};

std::uint16_t read16(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(bytes[offset + 1] << 8U);
}

std::uint32_t read32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
}

struct PeView {
    const std::vector<std::uint8_t>& bytes;
    std::vector<Section> sections;
    std::uint32_t exportRva = 0;
    std::uint32_t exportSize = 0;

    std::optional<std::size_t> offset(std::uint32_t rva, std::size_t length = 1) const {
        for (const auto& section : sections) {
            if (rva < section.rva) continue;
            const std::uint64_t relative = static_cast<std::uint64_t>(rva) - section.rva;
            if (relative + length > section.rawSize) continue;
            const std::uint64_t result = static_cast<std::uint64_t>(section.rawOffset) + relative;
            if (result + length > bytes.size()) return std::nullopt;
            return static_cast<std::size_t>(result);
        }
        return std::nullopt;
    }
};

std::optional<PeView> parsePe(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 0x100 || bytes[0] != 'M' || bytes[1] != 'Z') return std::nullopt;
    const auto pe = static_cast<std::size_t>(read32(bytes, 0x3c));
    if (pe > bytes.size() || bytes.size() - pe < 24 ||
        std::memcmp(bytes.data() + pe, "PE\0\0", 4) != 0 || read16(bytes, pe + 4) != IMAGE_FILE_MACHINE_I386) {
        return std::nullopt;
    }
    const auto count = static_cast<std::size_t>(read16(bytes, pe + 6));
    const auto optionalSize = static_cast<std::size_t>(read16(bytes, pe + 20));
    if (count == 0 || count > 96 || optionalSize < 104 || pe + 24 > bytes.size() ||
        bytes.size() - (pe + 24) < optionalSize || read16(bytes, pe + 24) != 0x10b) return std::nullopt;
    const auto table = pe + 24 + optionalSize;
    if (table > bytes.size() || bytes.size() - table < count * 40) return std::nullopt;
    PeView view{bytes, {}, read32(bytes, pe + 24 + 96), read32(bytes, pe + 24 + 100)};
    for (std::size_t i = 0; i < count; ++i) {
        const auto entry = table + i * 40;
        Section section{read32(bytes, entry + 12), read32(bytes, entry + 20), read32(bytes, entry + 16)};
        if (!section.rawSize) continue;
        if (section.rawOffset > bytes.size() || section.rawSize > bytes.size() - section.rawOffset) return std::nullopt;
        view.sections.push_back(section);
    }
    return view;
}

struct RemoteModule {
    std::uint32_t base = 0;
    std::filesystem::path path;
};

std::vector<RemoteModule> modules(HANDLE snapshot) {
    std::vector<RemoteModule> result;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Module32FirstW(snapshot, &entry)) return result;
    do {
        if (reinterpret_cast<std::uintptr_t>(entry.modBaseAddr) <= std::numeric_limits<std::uint32_t>::max()) {
            result.push_back({static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(entry.modBaseAddr)), entry.szExePath});
        }
    } while (Module32NextW(snapshot, &entry));
    return result;
}

const RemoteModule* findModule(const std::vector<RemoteModule>& modules, std::wstring_view name) {
    for (const auto& module : modules) {
        if (_wcsicmp(module.path.filename().c_str(), std::wstring(name).c_str()) == 0) return &module;
    }
    return nullptr;
}

bool snapshotModules(std::uint32_t pid, std::vector<RemoteModule>& result, std::string& error) {
    for (unsigned attempt = 0; attempt < 150; ++attempt) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snapshot == INVALID_HANDLE_VALUE) {
            const auto snapshotError = GetLastError();
            if (snapshotError == ERROR_BAD_LENGTH || snapshotError == ERROR_PARTIAL_COPY ||
                snapshotError == ERROR_NO_MORE_FILES) {
                Sleep(10);
                continue;
            }
            error = "remote_module_snapshot_failed:" + std::to_string(GetLastError());
            return false;
        }
        result = modules(snapshot);
        const auto readError = GetLastError();
        CloseHandle(snapshot);
        if (!result.empty()) return true;
        if (readError == ERROR_BAD_LENGTH || readError == ERROR_PARTIAL_COPY ||
            readError == ERROR_NO_MORE_FILES) {
            Sleep(10);
            continue;
        }
        error = "remote_module_enumeration_failed:" + std::to_string(readError);
        return false;
    }
    error = "remote_module_snapshot_timeout";
    return false;
}

std::optional<std::uint32_t> resolveExport(const std::vector<RemoteModule>& remoteModules,
    std::wstring_view moduleName, std::string_view exportName, unsigned depth, std::string& error) {
    if (depth > 3) {
        error = "remote_export_forwarding_too_deep";
        return std::nullopt;
    }
    const auto* module = findModule(remoteModules, moduleName);
    if (!module) {
        error = "remote_module_not_found:" + narrow(std::wstring(moduleName));
        return std::nullopt;
    }
    const auto bytes = readFileBytes(module->path, 64 * 1024 * 1024);
    if (!bytes) {
        error = "remote_module_file_unreadable";
        return std::nullopt;
    }
    const auto rva = peExportRva(*bytes, exportName);
    if (!rva) {
        error = "remote_export_not_found";
        return std::nullopt;
    }
    const auto view = parsePe(*bytes);
    if (!view) {
        error = "remote_module_invalid_pe";
        return std::nullopt;
    }
    if (view->exportRva && *rva >= view->exportRva && *rva - view->exportRva < view->exportSize) {
        const auto offset = view->offset(*rva);
        if (!offset) {
            error = "remote_export_forwarder_invalid";
            return std::nullopt;
        }
        const char* text = reinterpret_cast<const char*>(bytes->data() + *offset);
        const std::size_t remaining = bytes->size() - *offset;
        const auto length = strnlen_s(text, std::min<std::size_t>(remaining, 128));
        if (length == 0 || length >= 128) {
            error = "remote_export_forwarder_invalid";
            return std::nullopt;
        }
        const std::string forwarder(text, length);
        const auto dot = forwarder.find('.');
        if (dot == std::string::npos) {
            error = "remote_export_forwarder_invalid";
            return std::nullopt;
        }
        auto forwardedModule = widen(forwarder.substr(0, dot));
        forwardedModule += L".dll";
        const auto forwardedExport = forwarder.substr(dot + 1);
        if (forwardedExport.starts_with('#')) {
            error = "remote_ordinal_forwarder_unsupported";
            return std::nullopt;
        }
        return resolveExport(remoteModules, forwardedModule, forwardedExport, depth + 1, error);
    }
    if (*rva > std::numeric_limits<std::uint32_t>::max() - module->base) {
        error = "remote_export_address_overflow";
        return std::nullopt;
    }
    return module->base + *rva;
}

} // namespace

bool validX86DllFile(const std::filesystem::path& path) {
    const auto bytes = readFileBytes(path, 16 * 1024 * 1024);
    if (!bytes || bytes->size() < 0x100 || (*bytes)[0] != 'M' || (*bytes)[1] != 'Z') return false;
    const auto pe = static_cast<std::size_t>(read32(*bytes, 0x3c));
    if (pe > bytes->size() || bytes->size() - pe < 24 ||
        std::memcmp(bytes->data() + pe, "PE\0\0", 4) != 0) return false;
    return read16(*bytes, pe + 4) == IMAGE_FILE_MACHINE_I386 &&
        (read16(*bytes, pe + 22) & IMAGE_FILE_DLL) != 0;
}

std::optional<std::uint32_t> peExportRva(const std::vector<std::uint8_t>& bytes, std::string_view exportName) {
    const auto view = parsePe(bytes);
    if (!view || !view->exportRva) return std::nullopt;
    const auto directoryOffset = view->offset(view->exportRva, 40);
    if (!directoryOffset) return std::nullopt;
    const auto directory = *directoryOffset;
    const auto count = read32(bytes, directory + 20);
    const auto functionsRva = read32(bytes, directory + 28);
    const auto namesRva = read32(bytes, directory + 32);
    const auto ordinalsRva = read32(bytes, directory + 36);
    if (count == 0 || count > 1024 * 1024) return std::nullopt;
    const auto namesOffset = view->offset(namesRva);
    const auto ordinalsOffset = view->offset(ordinalsRva);
    const auto functionsOffset = view->offset(functionsRva);
    if (!namesOffset || !ordinalsOffset || !functionsOffset) return std::nullopt;
    const auto nameCount = read32(bytes, directory + 24);
    if (nameCount > count || nameCount > 1024 * 1024) return std::nullopt;
    for (std::uint32_t i = 0; i < nameCount; ++i) {
        if (*namesOffset + static_cast<std::uint64_t>(i) * 4 + 4 > bytes.size() ||
            *ordinalsOffset + static_cast<std::uint64_t>(i) * 2 + 2 > bytes.size()) return std::nullopt;
        const auto nameRva = read32(bytes, *namesOffset + i * 4);
        const auto nameOffset = view->offset(nameRva);
        if (!nameOffset) return std::nullopt;
        const auto remaining = bytes.size() - *nameOffset;
        const auto length = strnlen_s(reinterpret_cast<const char*>(bytes.data() + *nameOffset),
            std::min<std::size_t>(remaining, 256));
        if (length != exportName.size() || length == 0 || length >= 256) continue;
        if (std::memcmp(bytes.data() + *nameOffset, exportName.data(), length) != 0) continue;
        const auto ordinal = read16(bytes, *ordinalsOffset + i * 2);
        if (ordinal >= count || *functionsOffset + static_cast<std::uint64_t>(ordinal) * 4 + 4 > bytes.size()) {
            return std::nullopt;
        }
        return read32(bytes, *functionsOffset + ordinal * 4);
    }
    return std::nullopt;
}

bool resolveAgentAddresses(std::uint32_t pid, const std::filesystem::path& agentPath,
    std::uint32_t& agentBase, std::uint32_t& loadLibrary, std::string& error) {
    std::vector<RemoteModule> remoteModules;
    if (!snapshotModules(pid, remoteModules, error)) return false;
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(agentPath, ec);
    if (ec) {
        error = "agent_path_canonicalization_failed";
        return false;
    }
    bool foundAgent = false;
    for (const auto& module : remoteModules) {
        const auto modulePath = std::filesystem::weakly_canonical(module.path, ec);
        if (!ec && _wcsicmp(modulePath.c_str(), canonical.c_str()) == 0) {
            agentBase = module.base;
            foundAgent = true;
            break;
        }
    }
    if (!foundAgent || !agentBase) {
        error = "remote_agent_module_not_found";
        return false;
    }
    const auto address = resolveExport(remoteModules, L"kernel32.dll", "LoadLibraryW", 0, error);
    if (!address) return false;
    loadLibrary = *address;
    return true;
}

bool injectX86Dll(HANDLE process, const std::filesystem::path& payloadPath,
    std::uint32_t loadLibraryAddress, std::uint32_t& moduleBase, std::string& error) {
    const auto payload = std::filesystem::weakly_canonical(payloadPath).wstring();
    if (payload.empty() || payload.size() > 32760 || !loadLibraryAddress) {
        error = "native_payload_path_invalid";
        return false;
    }
    const auto bytes = (payload.size() + 1) * sizeof(wchar_t);
    void* remotePath = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remotePath) {
        error = "native_remote_path_allocation_failed:" + std::to_string(GetLastError());
        return false;
    }
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, remotePath, payload.c_str(), bytes, &written) || written != bytes) {
        error = "native_remote_path_write_failed:" + std::to_string(GetLastError());
        VirtualFreeEx(process, remotePath, 0, MEM_RELEASE);
        return false;
    }
    HANDLE thread = CreateRemoteThread(process, nullptr, 0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(static_cast<std::uintptr_t>(loadLibraryAddress)),
        remotePath, 0, nullptr);
    if (!thread) {
        error = "native_remote_loader_thread_failed:" + std::to_string(GetLastError());
        VirtualFreeEx(process, remotePath, 0, MEM_RELEASE);
        return false;
    }
    const auto wait = WaitForSingleObject(thread, 10000);
    DWORD exitCode = 0;
    if (wait == WAIT_OBJECT_0 && GetExitCodeThread(thread, &exitCode) && exitCode) {
        moduleBase = exitCode;
        CloseHandle(thread);
        VirtualFreeEx(process, remotePath, 0, MEM_RELEASE);
        return true;
    }
    error = wait == WAIT_TIMEOUT ? "native_remote_loader_timeout"
        : "native_remote_loader_failed:" + std::to_string(exitCode ? exitCode : GetLastError());
    if (wait == WAIT_OBJECT_0) VirtualFreeEx(process, remotePath, 0, MEM_RELEASE);
    CloseHandle(thread);
    return false;
}

} // namespace bnp::native
