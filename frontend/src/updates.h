#pragma once

// Increase once per public package. app.rc embeds this in the EXE for Package.cs.
#define CV1_BUILD 2002

#ifndef RC_INVOKED
#include "common.h"
#include <winhttp.h>
#include <shellapi.h>
#include <msi.h>
#include <atomic>
#include <thread>
#include <system_error>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "msi.lib")

namespace Updates {
constexpr wchar_t Product[] = L"{9D2827CA-498F-48BC-AD82-62352AB5D037}";
inline std::atomic<int> available{0};

inline int NewerBuild(const char* data, size_t n) {
    while (n && (data[n-1] == '\r' || data[n-1] == '\n')) --n;
    if (!n || n > 5) return 0;
    int build = 0;
    for (size_t i = 0; i < n; ++i) {
        if (data[i] < '0' || data[i] > '9') return 0;
        build = build * 10 + data[i] - '0';
    }
    return build > CV1_BUILD && build <= 65535 ? build : 0;
}

struct Http {
    HINTERNET h;
    ~Http() { if (h) WinHttpCloseHandle(h); }
};

inline int Check() {
    Http session{WinHttpOpen(L"CV1Redone", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h || !WinHttpSetTimeouts(session.h, 4000, 4000, 4000, 5000)) return 0;
    Http host{WinHttpConnect(session.h, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!host.h) return 0;
    // The raw branch URL can serve a superseded version after a rollback.
    // Read the file directly by repository ID with a fresh cache key per check.
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    wchar_t path[128];
    swprintf_s(path, L"/repositories/1517421953/contents/version.txt?ref=packages&check=%08lx%08lx",
               now.dwHighDateTime, now.dwLowDateTime);
    Http request{WinHttpOpenRequest(host.h, L"GET", path,
                                    nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH)};
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!request.h || !WinHttpSetOption(request.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        !WinHttpSendRequest(request.h, L"Accept: application/vnd.github.raw+json\r\nCache-Control: no-cache\r\n",
                            (DWORD)-1L, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr)) return 0;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &size, nullptr) || status != 200) return 0;
    char text[16];
    DWORD used = 0, got = 0;
    while (used < sizeof(text) && WinHttpReadData(request.h, text + used, sizeof(text) - used, &got)) {
        if (!got) return NewerBuild(text, used);
        used += got;
    }
    return 0;
}

inline void Start() {
    try { std::thread([] { available.store(Check()); }).detach(); }
    catch (const std::system_error&) {} // Optional check. Startup must still work offline.
}

inline bool WebInstall() {
    wchar_t path[MAX_PATH]{};
    DWORD n = MAX_PATH;
    if (MsiGetProductInfoW(Product, L"InstallLocation", path, &n) != ERROR_SUCCESS ||
        !n || n >= MAX_PATH) return false;
    while (n && path[n-1] == L'\\') path[--n] = 0;
    return n && _wcsicmp(path, util::ExeDir().c_str()) == 0;
}

inline bool Install() {
    // Repair runs the cached web MSI's verified download and rollback actions.
    // Never take a command, URL or path from the version file.
    wchar_t dir[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (!n || n >= MAX_PATH || !WebInstall()) return false;
    const std::wstring exe = std::wstring(dir) + L"\\msiexec.exe";
    const std::wstring args = std::wstring(L"/fomus ") + Product + L" /qb+ /norestart";
    return (INT_PTR)ShellExecuteW(nullptr, L"runas", exe.c_str(), args.c_str(), dir, SW_SHOWNORMAL) > 32;
}
}
#endif

