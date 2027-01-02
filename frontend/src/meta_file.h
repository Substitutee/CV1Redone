#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include "../../driver/redone/src/data_path.h"
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

// Meta's tracking is in Meta's own Rift.dll. It is not ours to hand out, so everyone uses their own copy.
namespace MetaFile {
struct Build { const char* sha256; unsigned factory, addition, headset, manager; };   // where its tables are
inline constexpr Build kBuilds[] = {
    { "bbd60aa946740c2b4ceaa84e52e368686dc220cc6c3fe875425013a6ca0b9302", 0x46f700, 0x45a078, 0x44bfb0, 0x576d00 },
    { "92c00d16230e20f6b1a095bfffa1549f051313334fe22429cc9509d9ad20f910", 0x4767a0, 0x462038, 0x453f70, 0x57ffb0 },   // the Meta app of December 2026
};

// The build it is, or null. Only these were looked at; another one could do anything.
inline const Build* Known(HANDLE file) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart > 64 << 20) return nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0)) return nullptr;
    static unsigned char block[65536];
    DWORD got = 0;
    bool ok = true;
    while ((ok = ReadFile(file, block, sizeof(block), &got, nullptr) != 0) && got) BCryptHashData(hash, block, got, 0);
    unsigned char sum[32]{};
    ok = BCryptFinishHash(hash, sum, sizeof(sum), 0) == 0 && ok;
    BCryptDestroyHash(hash);
    char text[65]{};
    for (int i = 0; i < 32; ++i) snprintf(text + 2 * i, 3, "%02x", sum[i]);
    if (ok) for (const Build& b : kBuilds) if (!strcmp(text, b.sha256)) return &b;
    return nullptr;
}
inline bool Known(const std::wstring& path) {
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const bool yes = Known(f) != nullptr;
    CloseHandle(f);
    return yes;
}

// Takes it from the Meta app if that is installed, else asks for it. True once our copy is there.
inline bool Get(const std::wstring& to, HWND window) {
    if (Known(to)) return true;
    std::wstring from;
    wchar_t base[MAX_PATH]{};
    DWORD size = sizeof(base);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Oculus VR, LLC\\Oculus", L"Base", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, base, &size) == ERROR_SUCCESS) {
        std::error_code e;
        for (std::filesystem::recursive_directory_iterator i(std::filesystem::path(base) / L"Support", std::filesystem::directory_options::skip_permission_denied, e), end; !e && i != end; i.increment(e))
            if (!_wcsicmp(i->path().filename().c_str(), L"Rift.dll") && Known(i->path().wstring())) { from = i->path().wstring(); break; }
    }
    while (from.empty()) {
        if (MessageBoxW(window, L"This mode runs Meta's own tracking. It needs the file Rift.dll from the Meta app, which we are not allowed to include.\n\n"
                                L"With the Meta app installed it is found by itself. You can uninstall the app afterwards.\n\nChoose the file yourself?",
                        L"Meta tracking", MB_YESNO | MB_ICONINFORMATION) != IDYES) return false;
        IFileOpenDialog* dialog = nullptr;
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool chosen = false;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
            const COMDLG_FILTERSPEC only{ L"Rift.dll", L"Rift.dll" };
            dialog->SetFileTypes(1, &only);
            IShellItem* item = nullptr;
            PWSTR path = nullptr;
            if (SUCCEEDED(dialog->Show(window)) && SUCCEEDED(dialog->GetResult(&item))) {
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { from = path; chosen = true; CoTaskMemFree(path); }
                item->Release();
            }
            dialog->Release();
        }
        if (SUCCEEDED(com)) CoUninitialize();
        if (!chosen) return false;
        if (!Known(from)) {
            from.clear();
            MessageBoxW(window, L"This Rift.dll is a version we have not tried, so it is not used.", L"Meta tracking", MB_OK | MB_ICONWARNING);
        }
    }
    std::error_code e;
    std::filesystem::create_directories(std::filesystem::path(to).parent_path(), e);
    if (CopyFileW(from.c_str(), to.c_str(), FALSE) && Known(to)) return true;
    MessageBoxW(window, L"Could not copy Rift.dll.", L"Meta tracking", MB_OK | MB_ICONWARNING);
    return false;
}
}
