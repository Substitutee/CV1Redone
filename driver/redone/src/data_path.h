#pragma once
#include <windows.h>
#include <filesystem>
#include <string>

namespace Cv1Paths {
// Setup creates a writable Data directory. Portable copies keep adjacent files.
inline std::wstring DataRoot(const std::wstring& root) {
    const std::wstring data = root + L"\\Data";
    DWORD attrs = GetFileAttributesW(data.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return root;
    std::error_code error;
    std::filesystem::create_directories(data + L"\\driver\\redone\\steamvr\\resources\\input", error);
    return data;
}
inline std::wstring RedoneData(const std::filesystem::path& redone) {
    const auto root = redone.parent_path().parent_path().wstring();
    const auto data = DataRoot(root);
    return data == root ? redone.wstring() : data + L"\\driver\\redone";
}
}
