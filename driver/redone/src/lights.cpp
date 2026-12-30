#include "lights.h"
#include "data_path.h"
#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace {
using Report = unsigned char[64];

// Only one program at a time may talk to the headset. Several at once can crash it into its recovery mode.
struct OnlyOne {
    HANDLE m = CreateMutexW(nullptr, FALSE, L"Local\\CV1RedoneHeadset");
    bool mine = false;
    OnlyOne() { const DWORD w = m ? WaitForSingleObject(m, 0) : WAIT_FAILED; mine = w == WAIT_OBJECT_0 || w == WAIT_ABANDONED; }
    ~OnlyOne() { if (mine) ReleaseMutex(m); if (m) CloseHandle(m); }
    OnlyOne(const OnlyOne&) = delete;
    OnlyOne& operator=(const OnlyOne&) = delete;
};

// Our SteamVR driver needs the headset for itself.
bool SteamVrHasIt() {
    const HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\CV1RedoneDriver");
    if (h) CloseHandle(h);
    return h != nullptr;
}

// Is a USB device with this id plugged in?
bool Present(const wchar_t* id) {
    ULONG n = 0;
    const ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    if (CM_Get_Device_ID_List_SizeW(&n, L"USB", flags) != CR_SUCCESS || n < 2) return false;
    std::wstring all(n, L'\0');
    if (CM_Get_Device_ID_ListW(L"USB", all.data(), n, flags) != CR_SUCCESS) return false;
    return all.find(id) != std::wstring::npos;
}

struct Hid {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Hid(const wchar_t* part) {
        GUID g; HidD_GetHidGuid(&g);
        ULONG n = 0;
        if (CM_Get_Device_Interface_List_SizeW(&n, &g, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || n < 2) return;
        std::wstring all(n, L'\0');
        if (CM_Get_Device_Interface_ListW(&g, nullptr, all.data(), n, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return;
        for (const wchar_t* p = all.c_str(); *p; p += wcslen(p) + 1) {
            std::wstring low(p); CharLowerW(low.data());
            if (low.find(L"vid_2833&pid_0031") == std::wstring::npos || low.find(part) == std::wstring::npos) continue;
            h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) return;
        }
    }
    ~Hid() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    Hid(const Hid&) = delete;
    Hid& operator=(const Hid&) = delete;
    bool Get(BYTE id, Report& r) { std::memset(r, 0, sizeof(r)); r[0] = id; return HidD_GetFeature(h, r, sizeof(r)) != 0; }
    bool Set(std::initializer_list<BYTE> b) { Report r{}; std::copy(b.begin(), b.end(), r); return HidD_SetFeature(h, r, sizeof(r)) != 0; }
};

template <class T> T At(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof(v)); return v; }

// The headset's 44 lights, and the blink code each one repeats every ten flashes.
Model HeadsetLights(Hid& hid) {
    Model m;
    Report r;
    for (int i = 0, first = -1; i < 100 && hid.Get(0x0F, r); ++i) {
        const int at = r[24], count = r[26];
        if (at == first) break;
        if (first < 0) first = at;
        if (m.size() < (size_t)count) m.resize(count);
        if (r[3] != 2 || at >= (int)m.size()) continue;   // 1 is the motion sensor
        m[at].pos = V3{ (double)At<int>(r + 4), (double)At<int>(r + 8), (double)At<int>(r + 12) } * 1e-6;
        m[at].facing = Unit({ (double)At<short>(r + 16), (double)At<short>(r + 18), (double)At<short>(r + 20) });
    }
    for (int i = 0, first = -1; i < 100 && hid.Get(0x10, r); ++i) {
        const int at = At<unsigned short>(r + 8);
        if (at == first) break;
        if (first < 0) first = at;
        if (at >= (int)m.size() || r[3] != 10) continue;
        const unsigned steps = At<unsigned>(r + 4);   // two bits a step: 1 dim, 3 bright
        m[at].code = 0;
        for (int s = 0; s < 10; ++s) m[at].code |= (int)(steps >> (2 * s + 1) & 1) << s;
    }
    m.erase(std::remove_if(m.begin(), m.end(), [](const Light& l) { return l.code < 0 || Len(l.facing) < 0.5; }), m.end());
    return m;
}

bool RadioCommand(Hid& hid, BYTE a, BYTE b, BYTE c) {
    if (!hid.Set({ 0x1A, 0, 0, a, b, c })) return false;
    Report r;
    for (const ULONGLONG until = GetTickCount64() + 1000; GetTickCount64() < until;) {   // each question takes the headset about a millisecond
        if (!hid.Get(0x1A, r)) return false;
        if (!(r[3] & 0x80)) return !(r[3] & 0x08);   // 8: no answer
    }
    return false;
}

// Part of what a Touch has stored, read over the headset's radio.
bool TouchRead(Hid& radio, BYTE touch, int at, int count, char* out) {
    Report r;
    if (!radio.Set({ 0x1B, 0, 0, (BYTE)at, (BYTE)(at >> 8), (BYTE)count, 0 }) || !RadioCommand(radio, 3, 0x0A, touch) ||
        !radio.Get(0x1B, r) || At<unsigned short>(r + 3) != at) return false;
    std::memcpy(out, r + 7, count);
    return true;
}

// Reading a whole layout takes some seconds, so it is kept next to the DLL, named after the Touch's own checksum of it.
std::wstring SavedPath(const char sum[16]) {
    HMODULE me = nullptr;
    wchar_t path[MAX_PATH]{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&SavedPath, &me);
    GetModuleFileNameW(me, path, MAX_PATH);
    std::wstring s(path);
    const auto folder = std::filesystem::path(s).parent_path();
    const auto redone = folder.filename() == L"win64" ? folder.parent_path().parent_path().parent_path() : folder;
    s = Cv1Paths::RedoneData(redone) + L"\\touch-";
    for (int i = 0; i < 16; ++i) { s += L"0123456789abcdef"[(BYTE)sum[i] >> 4]; s += L"0123456789abcdef"[sum[i] & 15]; }
    return s + L".json";
}

// Position and direction of each light, from the calibration text stored in the Touch.
Model TouchLights(const std::string& text) {
    Model m;
    for (int i = 0; i < 64; ++i) {
        const std::string key = "\"Point" + std::to_string(i) + "\"";
        size_t p = text.find(key);
        if (p == std::string::npos || (p = text.find('[', p)) == std::string::npos) break;
        double v[6]{};
        const char* c = text.c_str() + p + 1;
        for (double& x : v) { char* end; x = std::strtod(c, &end); c = end + strspn(end, " ,\r\n\t"); }
        m.push_back({ { v[0], v[1], v[2] }, Unit({ v[3], v[4], v[5] }), -1 });
    }
    return m;
}
}  // namespace

bool LightsOn(Model& lights, unsigned char radio_id[5], LightsBefore& before) {
    Hid head(L"mi_00"), radio(L"mi_01");
    if (head.h == INVALID_HANDLE_VALUE || radio.h == INVALID_HANDLE_VALUE) return false;
    Report was, parts, r;
    if (!head.Get(0x0C, was) || !head.Get(0x1D, parts)) return false;
    lights = HeadsetLights(head);
    if (lights.empty() || !RadioCommand(radio, 5, 3, 5) || !radio.Get(0x1B, r)) return false;
    std::memcpy(radio_id, r + 3, 5);
    if (!before.known) { std::memcpy(before.blink, was, sizeof(was)); before.known = true; }
    return head.Set({ 0x1D, 0, 0, (BYTE)(parts[3] | 4) }) &&
           head.Set({ 0x0C, 0, 0, 0, 7, 0, 399 & 255, 399 >> 8, 19200 & 255, 19200 >> 8, 0, 0, 0x7F });
}

void LightsOff(const LightsBefore& before) {
    Hid head(L"mi_00");
    Report parts;
    if (!before.known || head.h == INVALID_HANDLE_VALUE) return;
    const BYTE* was = before.blink;
    head.Set({ 0x0C, 0, 0, was[3], was[4], was[5], was[6], was[7], was[8], was[9], was[10], was[11], was[12] });
    if (head.Get(0x1D, parts)) head.Set({ 0x1D, 0, 0, (BYTE)(parts[3] & ~4) });
}

void Lights::Run() {
#ifdef STC_NO_HEADSET   // simulated tests must never touch the real headset
    return;
#endif
    while (!quit_) {
        recovery_ = Present(L"VID_2833&PID_1031");
        if (!recovery_) Session();
        { std::lock_guard<std::mutex> l(lock_); ready_ = false; }
        for (int i = 0; i < 20 && !quit_; ++i) Sleep(100);   // no headset, or unplugged: look again
    }
}

bool Lights::Session() {
    if (SteamVrHasIt()) return false;
    OnlyOne only;
    if (!only.mine) return false;
    Hid head(L"mi_00"), radio(L"mi_01");
    if (head.h == INVALID_HANDLE_VALUE || radio.h == INVALID_HANDLE_VALUE) return false;
    Report was, parts, r;
    if (!head.Get(0x0C, was) || !head.Get(0x1D, parts)) return false;
    Model m = HeadsetLights(head);
    if (m.empty() || !RadioCommand(radio, 5, 3, 5) || !radio.Get(0x1B, r)) return false;
    unsigned char id[5];
    std::memcpy(id, r + 3, 5);
    Give(0, std::move(m));

    // Lights on, blinking their codes: a 399 us flash every 19.2 ms, as Oculus does. The screens stay off.
    struct Restore {
        Hid& h; Report& was; Report& parts;
        ~Restore() {
            h.Set({ 0x0C, 0, 0, was[3], was[4], was[5], was[6], was[7], was[8], was[9], was[10], was[11], was[12] });
            h.Set({ 0x1D, 0, 0, parts[3] });
        }
    } restore{ head, was, parts };
    auto on = [&] {
        return head.Set({ 0x11, 0, 0, 0x0B, 0x10, 0x27 }) &&   // stay awake for 10 s
               head.Set({ 0x1D, 0, 0, (BYTE)(parts[3] | 4) }) &&
               head.Set({ 0x0C, 0, 0, 0, 7, 0, 399 & 255, 399 >> 8, 19200 & 255, 19200 >> 8, 0, 0, 0x7F });
    };
    if (!on()) return false;
    { std::lock_guard<std::mutex> l(lock_); std::memcpy(radio_, id, 5); ready_ = true; }

    std::string text[2];
    std::wstring saved[2];
    int size[2]{}, errors[2]{};
    ULONGLONG awake = GetTickCount64(), ask[2]{};
    while (!quit_) {
        if (GetTickCount64() - awake > 2000) {
            if (SteamVrHasIt()) return true;
            if (!head.Set({ 0x11, 0, 0, 0x0B, 0x10, 0x27 })) return false;
            awake = GetTickCount64();
        }
        bool busy = false;
        for (int t = 0; t < 2; ++t) {   // Touch controllers sleep, so keep asking until they answer
            if ((size[t] && (int)text[t].size() >= size[t]) || GetTickCount64() < ask[t]) continue;
            char part[20];
            if (saved[t].empty()) {
                if (!TouchRead(radio, (BYTE)(2 + t), 0x1BF0, 16, part)) { ask[t] = GetTickCount64() + 1500; continue; }
                saved[t] = SavedPath(part);
                std::ifstream f(saved[t].c_str(), std::ios::binary);
                const std::string old((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                Model tm = TouchLights(old);
                if (tm.size() >= 6) { text[t] = old; size[t] = (int)old.size(); Give(1 + t, std::move(tm)); continue; }
            }
            if (!size[t]) {
                if (TouchRead(radio, (BYTE)(2 + t), 0, 20, part) && part[0] == 1 && part[1] == 0) {
                    size[t] = At<unsigned short>((unsigned char*)part + 2);
                    text[t].assign(part + 4, 16);
                    errors[t] = 0;
                    busy = true;
                } else ask[t] = GetTickCount64() + 1500;
                continue;
            }
            const int have = (int)text[t].size(), want = std::min(20, size[t] - have);
            if (TouchRead(radio, (BYTE)(2 + t), have + 4, want, part)) { text[t].append(part, want); errors[t] = 0; }
            else if (++errors[t] > 20) { size[t] = 0; text[t].clear(); ask[t] = GetTickCount64() + 1500; }
            if (size[t] && (int)text[t].size() >= size[t]) { Model tm = TouchLights(text[t]); 
                if (tm.size() >= 6) {
                    std::ofstream(saved[t].c_str(), std::ios::binary) << text[t];
                    Give(1 + t, std::move(tm));
                }
            }
            busy = true;
        }
        if (!busy) Sleep(50);
    }
    return true;
}
