#include "dd1_crash.hpp"
#include "dd1_probe.hpp"

#include <dbghelp.h>
#include <atomic>
#include <bit>
#include <cstring>

namespace dd1 {
namespace {
std::atomic_flag reporting{};
LPTOP_LEVEL_EXCEPTION_FILTER previous{};
decltype(&MiniDumpWriteDump) writeDump{};
wchar_t logPath[32768]{}, dumpPath[32768]{};

void report(EXCEPTION_POINTERS* exception) noexcept {
    const auto& record = *exception->ExceptionRecord;
    const auto address = reinterpret_cast<std::uintptr_t>(record.ExceptionAddress);
    HMODULE module{};
    char path[MAX_PATH]{};
    const char* name = "unknown";
    unsigned rva{};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module)) {
        rva = address - reinterpret_cast<std::uintptr_t>(module);
        if (GetModuleFileNameA(module, path, MAX_PATH)) {
            path[MAX_PATH - 1] = '\0';
            const auto slash = std::strrchr(path, '\\');
            name = slash ? slash + 1 : path;
        }
    }
    Log log(logPath);
    log.write("event=dd1_fatal_exception code=0x%08X addr=%08X module=%s rva=0x%08X",
              static_cast<unsigned>(record.ExceptionCode), address, name, rva);
    if (!writeDump) return;
    const HANDLE file = CreateFileW(dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), exception, FALSE};
    if (!writeDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, &info, nullptr, nullptr))
        log.write("WARN MiniDumpWriteDump failed (%lu)", GetLastError());
    CloseHandle(file);
}

LONG WINAPI fatalException(EXCEPTION_POINTERS* exception) {
    if (reporting.test_and_set()) return EXCEPTION_CONTINUE_SEARCH;
    __try {
        if (exception && exception->ExceptionRecord) report(exception);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // A failure in diagnostics must still reach the previous filter.
    }
    const LONG result = previous ? previous(exception) : EXCEPTION_CONTINUE_SEARCH;
    reporting.clear();
    return result;
}
} // namespace

void installCrashDiagnostics(const std::filesystem::path& directory) {
    if (wcscpy_s(logPath, (directory / L"dd1_coop.log").c_str()) ||
        wcscpy_s(dumpPath, (directory / L"dd1_coop_crash.dmp").c_str())) return;
    // The process filter can outlive the monitor. Resolve DbgHelp before any fault.
    HMODULE pinned{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&previous), &pinned)) return;
    if (auto module = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        writeDump = std::bit_cast<decltype(writeDump)>(GetProcAddress(module, "MiniDumpWriteDump"));
    previous = SetUnhandledExceptionFilter(fatalException);
}
} // namespace dd1
