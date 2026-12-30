// hid.h - finding and reading the headset's USB parts.
#pragma once
#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <string>
#include <vector>

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE handle) : h(handle) {}
    ~Handle() { if (ok()) CloseHandle(h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    bool ok() const { return h && h != INVALID_HANDLE_VALUE; }
};

// Windows gives lists as texts one after the other, ending with an empty one.
inline std::vector<std::wstring> Split(const std::wstring& all) {
    std::vector<std::wstring> list;
    for (const wchar_t* p = all.c_str(); *p; p += wcslen(p) + 1) list.push_back(p);
    return list;
}

// One of the headset's two USB parts: mi_00 is the headset itself, mi_01 its radio.
// Empty if it is not plugged in. pid_1031 is a headset stuck in its recovery mode.
inline std::wstring FindHeadset(const wchar_t* part, const wchar_t* id = L"vid_2833&pid_0031") {
    GUID g;
    HidD_GetHidGuid(&g);
    ULONG n = 0;
    if (CM_Get_Device_Interface_List_SizeW(&n, &g, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || n < 2) return {};
    std::wstring all(n, L'\0');
    if (CM_Get_Device_Interface_ListW(&g, nullptr, all.data(), n, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return {};
    for (const std::wstring& path : Split(all)) {
        std::wstring low(path);
        CharLowerW(low.data());
        if (low.find(id) != std::wstring::npos && low.find(part) != std::wstring::npos) return path;
    }
    return {};
}

inline HANDLE OpenHeadset(const wchar_t* part, DWORD access, DWORD flags) {
    const std::wstring path = FindHeadset(part);
    return path.empty() ? INVALID_HANDLE_VALUE : CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
}

// Has the headset say how it moves 500 times a second, as Meta's does while it is used. When it is not, Meta's turns that down
// to 50, and the headset stays that way: every report still has only the last two samples, so nine of ten would be missing.
// Everything else in this setting stays as it is. was: every how many ms it did, -1 if it does not say.
inline bool FullRate(HANDLE headset, int* was = nullptr) {
    constexpr BYTE kEvery = 2;   // ms
    BYTE r[64] = { 2 };
    if (was) *was = -1;
    if (!HidD_GetFeature(headset, r, sizeof(r))) return false;
    if (was) *was = r[4] + 1;
    if (r[4] == kEvery - 1) return true;
    BYTE w[64] = { 2, 0, 0, r[3], kEvery - 1, r[5], r[6] };
    if (!HidD_SetFeature(headset, w, sizeof(w))) return false;
    BYTE now[64] = { 2 };
    return HidD_GetFeature(headset, now, sizeof(now)) && now[4] == kEvery - 1;
}

// Reads one kind of report over and over without waiting.
struct Reader {
    HANDLE h;
    Handle event{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
    OVERLAPPED ov{};
    BYTE report[64]{};
    bool pending = false;
    explicit Reader(HANDLE handle) : h(handle) {}
    ~Reader() { if (pending) { DWORD got = 0; CancelIoEx(h, &ov); GetOverlappedResult(h, &ov, &got, TRUE); } }
    bool Ask() {
        ov = {};
        ov.hEvent = event.h;
        ResetEvent(event.h);
        return pending = ReadFile(h, report, sizeof(report), nullptr, &ov) || GetLastError() == ERROR_IO_PENDING;
    }
    bool Take(DWORD& got) { pending = false; return GetOverlappedResult(h, &ov, &got, TRUE) != 0; }
};
