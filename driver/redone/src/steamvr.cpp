// steamvr.cpp - for the app: what the SteamVR driver is doing, its settings, and putting it into SteamVR.
#include "steamvr.h"
#include "tether.h"
#include "headset.h"
#include <windows.h>
#include <atomic>
#include <fstream>
#include <sstream>
#include <vector>

namespace {
std::atomic<bool> g_steamvr{ false }, g_installed{ false }, g_loose{ false };

std::wstring Wide(const std::string& s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
    return w;
}
bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool Same(const std::wstring& a, const std::wstring& b) { return lstrcmpiW(a.c_str(), b.c_str()) == 0; }

// The driver's folder, without a backslash at the end.
std::wstring DriverFolder() { return SteamDriverPath(); }

// SteamVR's list of where it and its extra drivers are.
struct Paths { std::wstring steamvr; std::vector<std::wstring> drivers; };

std::vector<std::wstring> Texts(const std::string& json, const char* name) {
    std::vector<std::wstring> list;
    size_t i = json.find("\"" + std::string(name) + "\"");
    if (i == std::string::npos || (i = json.find_first_of("[,}", i)) == std::string::npos || json[i] != '[') return list;
    std::string text;
    for (bool in = false; ++i < json.size() && (in || json[i] != ']');) {
        const char c = json[i];
        if (in && c == '\\' && i + 1 < json.size()) text += json[++i];
        else if (c == '"') { if (in) list.push_back(Wide(text)); text.clear(); in = !in; }
        else if (in) text += c;
    }
    return list;
}

Paths ReadPaths() {
    wchar_t local[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    std::ifstream f((std::wstring(local) + L"\\openvr\\openvrpaths.vrpath").c_str(), std::ios::binary);
    std::stringstream all;
    all << f.rdbuf();
    Paths p;
    for (const std::wstring& s : Texts(all.str(), "runtime")) if (p.steamvr.empty() && Exists(s + L"\\bin\\win64\\vrpathreg.exe")) p.steamvr = s;
    p.drivers = Texts(all.str(), "external_drivers");
    return p;
}

bool Listed(const Paths& p, const std::wstring& folder) {
    for (const std::wstring& d : p.drivers) if (Same(d, folder)) return true;
    return false;
}

// SteamVR's own tool for its driver list.
void PathReg(const Paths& p, const wchar_t* what, const std::wstring& folder) {
    const std::wstring exe = p.steamvr + L"\\bin\\win64\\vrpathreg.exe";
    std::wstring line = L"\"" + exe + L"\" " + what + L" \"" + folder;
    if (!folder.empty() && folder.back() == L'\\') line += L'\\';   // or it would swallow the quote after it
    line += L'"';
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return;
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

}  // namespace

void LookAtSteamVr() {
    const Paths p = ReadPaths();
    g_steamvr = !p.steamvr.empty();
    g_installed = Listed(p, DriverFolder());
    g_loose = CableLoose();
}

CV1_API void Cv1ReadHeadset(Cv1Headset* out) {
    *out = {};
    out->steamvr = g_steamvr;
    out->installed = g_installed;
    out->loose = g_loose;
    ReadUsbDriver(out);
    const HANDLE memory = OpenFileMappingW(FILE_MAP_READ, FALSE, kDriverMemory);
    if (!memory) return;
    if (const DriverState* s = (const DriverState*)MapViewOfFile(memory, FILE_MAP_READ, 0, 0, sizeof(DriverState))) {
        out->in_steamvr = s->version == kDriverVersion && s->called && GetTickCount64() - s->called < 3000;
        if (s->version == kDriverVersion && GetTickCount64() - s->tick < 2000) {
            out->running = true;
            out->connected = s->connected != 0; out->worn = s->worn != 0;
            out->proximity = s->proximity;
            out->slider = s->slider;
            out->no_picture = s->no_picture != 0;
        }
        UnmapViewOfFile(s);
    }
    CloseHandle(memory);
}

// What the running driver says about the controllers; it has the headset then, so nobody else can ask them.
bool DriverTouches(DriverTouch (&touch)[2]) {
    const HANDLE memory = OpenFileMappingW(FILE_MAP_READ, FALSE, kDriverMemory);
    if (!memory) return false;
    bool good = false;
    if (const DriverState* s = (const DriverState*)MapViewOfFile(memory, FILE_MAP_READ, 0, 0, sizeof(DriverState))) {
        good = s->version == kDriverVersion && GetTickCount64() - s->tick < 2000 && s->connected;
        for (int t = 0; good && t < 2; ++t) {
            touch[t].state = s->touch[t].state;
            touch[t].mv = s->touch[t].mv;
            strncpy_s(touch[t].serial, s->touch[t].serial, _TRUNCATE);
        }
        UnmapViewOfFile(s);
    }
    CloseHandle(memory);
    return good;
}

bool DriverTurnOff(int touch) {
    DriverTouch known[2];
    if (!DriverTouches(known)) return false;
    const HANDLE memory = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, kDriverMemory);
    if (!memory) return false;
    DriverState* s = (DriverState*)MapViewOfFile(memory, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(DriverState));
    if (s) { InterlockedExchange(&s->turn_off[touch], 1); UnmapViewOfFile(s); }
    CloseHandle(memory);
    return s != nullptr;
}

CV1_API void Cv1GetSettings(Cv1Settings* settings) { *settings = LoadSettings(); }
CV1_API void Cv1SetSettings(const Cv1Settings* settings) { SaveSettings(*settings); UseSettings(*settings); }

CV1_API const char* Cv1Install(bool on) {
    const Paths p = ReadPaths();
    const std::wstring mine = DriverFolder();
    if (p.steamvr.empty()) return "SteamVR is not installed.";
    if (on && !Exists(mine + L"\\bin\\win64\\driver_cv1.dll")) return "The driver's files are missing.";
    // Another copy of it, from another folder: SteamVR takes only one.
    if (on) for (const std::wstring& d : p.drivers) {
        const std::wstring end = L"\\driver\\redone\\steamvr";
        if (!Same(d, mine) && d.size() > end.size() && Same(d.substr(d.size() - end.size()), end)) PathReg(p, L"removedriver", d);
    }
    PathReg(p, on ? L"adddriver" : L"removedriver", mine);
    LookAtSteamVr();
    return g_installed == on ? nullptr : "SteamVR did not take the change.";
}
