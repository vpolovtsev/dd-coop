#pragma once

#include <windows.h>

namespace dd1 {
// A locked trigger stays pending. Only a successful delete consumes a request.
inline bool consumeDumpTrigger(const wchar_t* path) noexcept {
    const DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
           DeleteFileW(path) != FALSE;
}

// Internal, asynchronous and idempotent. The worker owns the drain and releases
// its DLL reference after shutdown. Keep the proxy's public export list intact.
void requestMonitorStop() noexcept;
} // namespace dd1
