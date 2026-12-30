// usbdriver.cpp - for the app: the Windows driver of the sensors (OCUSBVID, by Oculus, signed). The one part of Meta's that is
// still needed, and it works without the rest. Windows' own tool puts it in and takes it out; that needs an administrator, so
// Windows asks.
#include "steamvr.h"
#include "headset.h"
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {
enum { kIdle, kBusy, kRestart, kFailed, kMissing };
std::atomic<bool> g_there{ false }, g_meta{ false };
std::atomic<int> g_state{ kIdle };
std::atomic<unsigned long> g_error{ 0 };

std::wstring Files() {   // driver\redone\steamvr -> driver\meta\sensor\OCUSBVID.inf
    std::wstring s = SteamDriverPath();
    for (int i = 0; i < 2; ++i) s = s.substr(0, s.find_last_of(L'\\'));
    return s + L"\\meta\\sensor\\OCUSBVID.inf";
}

// Windows keeps every driver's description as oem<number>.inf. The names of those that are this one.
std::vector<std::wstring> Installed() {
    wchar_t windows[MAX_PATH]{};
    GetWindowsDirectoryW(windows, MAX_PATH);
    const std::wstring folder = std::wstring(windows) + L"\\INF\\";
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW d{};
    const HANDLE all = FindFirstFileW((folder + L"oem*.inf").c_str(), &d);
    if (all == INVALID_HANDLE_VALUE) return names;
    do {
        if (d.nFileSizeHigh || d.nFileSizeLow > 100000) continue;   // it has 5 KB
        std::ifstream f((folder + d.cFileName).c_str(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        text.erase(std::remove(text.begin(), text.end(), '\0'), text.end());   // some are in UTF-16
        if (text.find("CatalogFile=OCUSBVID.cat") != std::string::npos) names.push_back(d.cFileName);
    } while (FindNextFileW(all, &d));
    FindClose(all);
    return names;
}

// Its answer; ERROR_CANCELLED if the user said no.
DWORD PnpUtil(const std::wstring& what) {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring exe = std::wstring(system) + L"\\pnputil.exe";
    SHELLEXECUTEINFOW e{ sizeof(e) };
    e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    e.lpVerb = L"runas";
    e.lpFile = exe.c_str();
    e.lpParameters = what.c_str();
    e.nShow = SW_HIDE;
    if (!ShellExecuteExW(&e)) return GetLastError();
    DWORD code = ERROR_GEN_FAILURE;
    if (e.hProcess) {
        WaitForSingleObject(e.hProcess, INFINITE);
        GetExitCodeProcess(e.hProcess, &code);
        CloseHandle(e.hProcess);
    }
    return code;
}

void Work(bool on) {
    DWORD code = 0;
    if (on) code = PnpUtil(L"/add-driver \"" + Files() + L"\" /install");
    else for (const std::wstring& name : Installed()) {
        const DWORD c = PnpUtil(L"/delete-driver " + name + L" /uninstall");
        if (c && code != ERROR_CANCELLED) code = c;
        if (c == ERROR_CANCELLED) break;
    }
    g_there = !Installed().empty();
    g_error = code;
    // No sensor plugged in, or it already had it: "no more items". That is fine too.
    g_state = code == ERROR_CANCELLED ? kIdle : code == ERROR_SUCCESS_REBOOT_REQUIRED || code == ERROR_SUCCESS_REBOOT_INITIATED ? kRestart
        : g_there == on ? kIdle : kFailed;
}

// How Windows would uninstall Meta's app, or empty. Its developer tools and games have other names and are left alone.
std::wstring MetaUninstaller() {
    const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
    for (const REGSAM view : views) {
        HKEY all = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | view, &all)) continue;
        std::wstring found;
        wchar_t key[256];
        for (DWORD i = 0, n = 256; found.empty() && RegEnumKeyExW(all, i, key, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, n = 256) {
            wchar_t name[256]{}, line[1024]{};
            DWORD a = sizeof(name) - 2, b = sizeof(line) - 2;
            if (RegGetValueW(all, key, L"DisplayName", RRF_RT_REG_SZ, nullptr, name, &a)) continue;
            bool meta = false;
            for (const wchar_t* one : { L"Meta Horizon Link", L"Meta Quest Link", L"Meta Horizon", L"Oculus" }) meta |= !lstrcmpiW(name, one);
            if (meta && !RegGetValueW(all, key, L"UninstallString", RRF_RT_REG_SZ, nullptr, line, &b)) found = line;
        }
        RegCloseKey(all);
        if (!found.empty()) return found;
    }
    return {};
}
}  // namespace

void LookAtUsbDriver() {
    static int turn = 0;
    if (g_state != kBusy && turn++ % 5 == 0) { g_there = !Installed().empty(); g_meta = !MetaUninstaller().empty(); }   // they seldom change
}

void ReadUsbDriver(Cv1Headset* out) {
    out->usb_driver = g_there;
    out->meta_app = g_meta;
    out->usb_busy = g_state == kBusy;
    out->usb_restart = g_state == kRestart;
    out->usb_missing = g_state == kMissing;
    out->usb_error = g_state == kFailed ? std::max(1ul, g_error.load()) : 0;
}

CV1_API void Cv1UsbDriver(bool on) {
    if (g_state.exchange(kBusy) == kBusy) return;
    if (on && GetFileAttributesW(Files().c_str()) == INVALID_FILE_ATTRIBUTES) { g_state = kMissing; return; }
    std::thread(Work, on).detach();   // it waits for the user
}

CV1_API void Cv1UninstallMeta() {   // "C:\Program Files\Meta Horizon\Setup.exe /uninstall", without quotes
    std::wstring line = MetaUninstaller();
    line.erase(std::remove(line.begin(), line.end(), L'"'), line.end());
    size_t end = std::wstring::npos;
    for (size_t i = 0; i + 4 <= line.size() && end == std::wstring::npos; ++i) if (!lstrcmpiW(line.substr(i, 4).c_str(), L".exe")) end = i + 4;
    if (end == std::wstring::npos) return;
    const std::wstring exe = line.substr(0, end), rest = line.substr(end);
    ShellExecuteW(nullptr, L"open", exe.c_str(), rest.c_str(), nullptr, SW_SHOWNORMAL);
}
