#include "pair.h"
#include "hid.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace {
using Report = BYTE[64];
enum Mode { kNormal = 0, kPairing = 2 };   // 1 is for new firmware, never used here

std::mutex g_lock;       // for g_now
Cv1Pairing g_now{};
std::thread g_thread;
std::atomic<bool> g_busy{ false }, g_stop{ false }, g_closing{ false };

std::wstring g_file;     // how the last pairing went, step by step
void Note(const char* format, ...) {
    FILE* f = nullptr;
    if (g_file.empty() || _wfopen_s(&f, g_file.c_str(), L"a") || !f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list more;
    va_start(more, format);
    vfprintf(f, format, more);
    va_end(more);
    fputc('\n', f);
    fclose(f);
}

void Tell(int state, const char* note = "") {
    std::lock_guard<std::mutex> l(g_lock);
    g_now.state = state;
    strncpy_s(g_now.note, note, _TRUNCATE);
}

int ModeOf(HANDLE head) {
    Report r{ 6 };
    return HidD_GetFeature(head, r, sizeof(r)) ? r[3] : -1;
}

void AskMode(HANDLE head, Mode mode) {
    Report r{ 6, 0, 0, (BYTE)mode };
    HidD_SetFeature(head, r, sizeof(r));   // the headset may restart before it answers
}

// The headset restarts to change its mode, and is gone from Windows for a moment.
bool Switch(Mode mode) {
    ULONGLONG asked = 0;
    for (const ULONGLONG until = GetTickCount64() + 15000; GetTickCount64() < until; Sleep(200)) {
        Handle head(OpenHeadset(L"mi_00", GENERIC_READ | GENERIC_WRITE, 0));
        if (!head.ok()) continue;
        const int now = ModeOf(head.h);
        if (now == mode) return !FindHeadset(L"mi_01").empty();
        if (now < 0 || (asked && GetTickCount64() - asked < 6000)) continue;
        AskMode(head.h, mode);
        asked = GetTickCount64();
        if (g_closing) return true;   // no need to see it through
    }
    return false;
}

// Waits until the headset's radio is done with what it was told. what: how that ended.
bool Free(HANDLE radio, DWORD patience, BYTE& what) {
    const ULONGLONG start = GetTickCount64();
    for (;; Sleep(1)) {
        Report now{ 0x1A };
        if (!HidD_GetFeature(radio, now, sizeof(now))) return false;
        what = now[3];
        if (!(what & 0x80)) return true;
        const ULONGLONG waited = GetTickCount64() - start;
        if (waited > patience || (g_stop && waited > 1000)) return false;
    }
}

// Has the headset do something over its radio, and waits until it has.
bool Command(HANDLE radio, BYTE a, BYTE b, BYTE c, DWORD patience = 1000) {
    BYTE what = 0;
    Report r{ 0x1A, 0, 0, a, b, c };
    return HidD_SetFeature(radio, r, sizeof(r)) && Free(radio, patience, what) && !(what & 0x08);   // 8: no answer
}

// To the Touch that is looking for a headset. It can take its time: Meta waits a minute, before and after.
bool Send(HANDLE radio, BYTE what, const BYTE (&words)[28], DWORD patience = 60000) {
    const ULONGLONG start = GetTickCount64();
    BYTE before = 0;
    Report r{ 0x1B };
    std::memcpy(r + 3, words, sizeof(words));
    const bool ok = Free(radio, patience, before) && HidD_SetFeature(radio, r, sizeof(r)) && Command(radio, 4, what, 5, patience);
    Report now{ 0x1A };
    HidD_GetFeature(radio, now, sizeof(now));
    Note("  message %d %02x: %s after %llu ms (%02x, before %02x)", what, words[0], ok ? "ok" : "FAILED", GetTickCount64() - start, now[3], before);
    return ok;
}

// kind: 2 left, 3 right. address: the Touch's own. network: what the headset says about its radio. 0: its address, 5 bytes;
// 5: how long a round of all controllers takes, in microseconds; 7: differs from headset to headset; 8: an address, 4 bytes.
bool Join(HANDLE radio, BYTE kind, const BYTE* address, const BYTE* network) {
    const WORD turn = kind == 2 ? 1000 : 1250;   // when in a round it may talk
    BYTE who[28]{}, how[28]{ 0x11, network[7], kind }, enough[28]{ 0x21 }, done[28]{};
    std::memcpy(who, address, 4);
    std::memcpy(how + 3, network + 8, 4);
    std::memcpy(how + 7, network, 5);
    std::memcpy(how + 12, &turn, 2);
    std::memcpy(how + 16, network + 5, 2);
    // One that has begun is always ended, or the Touch cannot be reached again. How the ending goes does not matter: the
    // Touch restarts before it.
    for (int go = 0; go < 4 && !g_stop; ++go) {
        const bool begun = Send(radio, 7, who), ok = begun && Send(radio, 9, how) && Send(radio, 9, enough);
        if (begun) Send(radio, 8, done, 5000);
        if (ok) return true;
    }
    return false;
}

// Until one is paired, nobody comes for two minutes, or somebody stops it. Returns what went wrong, or nullptr.
const char* Wait() {
    Handle head(OpenHeadset(L"mi_00", GENERIC_READ | GENERIC_WRITE, 0)), radio(OpenHeadset(L"mi_01", GENERIC_READ | GENERIC_WRITE, 0)),
        ear(OpenHeadset(L"mi_01", GENERIC_READ, FILE_FLAG_OVERLAPPED));
    if (!head.ok() || !radio.ok() || !ear.ok()) return "The headset does not answer";
    Report network{ 0x1B };
    if (!Command(radio.h, 5, 3, 5) || !HidD_GetFeature(radio.h, network, sizeof(network))) return "The headset's radio does not answer";
    const BYTE none[5]{};
    if (!std::memcmp(network + 3, none, 4) || !std::memcmp(network + 11, none, 4) || !(network[8] | network[9])) return "The headset has no radio address";   // never give a Touch an empty one

    Reader air(ear.h);
    if (!air.Ask()) return "The headset's radio does not answer";
    Note("waiting for a controller");
    Tell(CV1_PAIR_WAITING);
    ULONGLONG last = GetTickCount64(), awake = 0;
    int failed = 0;
    while (!g_stop && GetTickCount64() - last < 120000) {
        if (GetTickCount64() - awake > 4000) {
            Report stay{ 0x11, 0, 0, 0x0B, 0x10, 0x27 };
            HidD_SetFeature(head.h, stay, sizeof(stay));
            awake = GetTickCount64();
        }
        if (WaitForSingleObject(air.event.h, 200) != WAIT_OBJECT_0) continue;
        DWORD got = 0;
        if (!air.Take(got)) return "The headset was unplugged";
        Report heard;
        std::memcpy(heard, air.report, sizeof(heard));
        if (!air.Ask()) return "The headset was unplugged";
        // In this mode every report is a Touch that looks for a headset, or empty. As Meta does, nothing but the kind is
        // looked at: what comes before it differs with the Touch's firmware.
        const BYTE kind = heard[9], *address = heard + 10;
        if (got < 30 || (kind != 2 && kind != 3) || !std::memcmp(address, none, 4)) continue;   // 1 is the remote
        Tell(CV1_PAIR_SAVING);
        Note("%s calls: %02x%02x%02x%02x, version %d", kind == 2 ? "left" : "right", address[0], address[1], address[2], address[3], heard[6]);
        const bool ok = Join(radio.h, kind, address, network + 3);
        last = GetTickCount64();
        if (!ok) {   // it asks again by itself
            if (++failed == 2) return "The controller does not answer";
            Tell(CV1_PAIR_WAITING);
            continue;
        }
        { std::lock_guard<std::mutex> l(g_lock); (kind == 2 ? g_now.left : g_now.right) = true; }
        TouchPaired(kind - 2);
        return nullptr;
    }
    return nullptr;
}

void Run() {
    const char* wrong = nullptr;
    if (!g_file.empty()) DeleteFileW(g_file.c_str());
    Note("start");
    {
        std::lock_guard<std::mutex> use(HeadsetUse());
        Handle one(CreateMutexW(nullptr, FALSE, L"Local\\CV1RedoneHeadset"));   // our SteamVR driver keeps this
        const DWORD got = one.ok() ? WaitForSingleObject(one.h, 3000) : WAIT_FAILED;
        if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) wrong = "Close SteamVR first";
        else {
            if (FindHeadset(L"mi_00").empty()) wrong = "Plug in the headset first";
            else {
                wrong = Switch(kPairing) ? Wait() : "The headset did not start pairing";
                Tell(CV1_PAIR_ENDING);
                if (!FindHeadset(L"mi_00").empty() && !Switch(kNormal) && !wrong) wrong = "Unplug the headset and plug it in again";
            }
            ReleaseMutex(one.h);
        }
    }
    Note("end: %s", wrong ? wrong : "ok");
    Tell(wrong ? CV1_PAIR_FAILED : CV1_PAIR_OFF, wrong ? wrong : "");
    g_busy = false;
}

}  // namespace

bool TouchTell(HANDLE radio, int touch, BYTE what, DWORD value, bool patient) {
    auto say = [&](BYTE a, BYTE b, BYTE c, DWORD v) {
        Report r{ 0x1B };
        std::memcpy(r + 3, &v, 4);
        return HidD_SetFeature(radio, r, sizeof(r)) && Command(radio, a, b, c);
    };
    if (patient) say(4, 0x12, 5, 200);   // how often the headset tries
    const bool ok = say(2, what, (BYTE)(2 + touch), value);
    if (patient) say(4, 0x12, 5, 8);     // what Meta has it at
    return ok;
}

int TouchVoltage(HANDLE radio, int touch, bool patient) {
    auto tries = [&](DWORD n) {
        Report r{ 0x1B };
        std::memcpy(r + 3, &n, 4);
        if (HidD_SetFeature(radio, r, sizeof(r))) Command(radio, 4, 0x12, 5);
    };
    if (patient) tries(200);
    Report r{ 0x1B };
    const bool ok = Command(radio, 3, 0x0E, (BYTE)(2 + touch)) && HidD_GetFeature(radio, r, sizeof(r)) && !r[5] && !r[6];
    if (patient) tries(8);
    return ok ? r[3] | r[4] << 8 : 0;
}

std::string TouchSerial(HANDLE radio, int touch) {
    Report r{ 0x1B };
    if (!Command(radio, 3, 0x88, (BYTE)(2 + touch)) || !HidD_GetFeature(radio, r, sizeof(r)) || r[7] != 2 + touch) return {};
    std::string serial((const char*)r + 12, 14);
    for (const char c : serial) if (!(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z')) return {};
    return serial;
}

bool TouchVibrate(HANDLE radio, int touch, DWORD frequency, DWORD strength) {
    Report r{ 0x1B };
    std::memcpy(r + 3, &frequency, 4);
    std::memcpy(r + 7, &strength, 4);
    return HidD_SetFeature(radio, r, sizeof(r)) && Command(radio, 2, 0x03, (BYTE)(2 + touch));
}

bool TouchMemory(HANDLE radio, int touch, int at, int count, char* out) {
    Report r{ 0x1B, 0, 0, (BYTE)at, (BYTE)(at >> 8), (BYTE)count, 0 };
    if (!HidD_SetFeature(radio, r, sizeof(r)) || !Command(radio, 3, 0x0A, (BYTE)(2 + touch))) return false;
    Report got{ 0x1B };
    if (!HidD_GetFeature(radio, got, sizeof(got)) || (got[3] | got[4] << 8) != at) return false;
    std::memcpy(out, got + 7, count);
    return true;
}

void PairingLog(const std::wstring& file) { g_file = file; }
std::mutex& HeadsetUse() { static std::mutex m; return m; }
bool PairingBusy() { return g_busy; }

bool LeavePairingMode(HANDLE head) {
    if (ModeOf(head) != kPairing) return false;
    AskMode(head, kNormal);
    return true;
}

void StopPairing() {
    g_closing = g_stop = true;
    if (g_thread.joinable()) g_thread.join();
}

void Cv1Pair(bool on) {
    if (!on) { g_stop = true; return; }
    if (g_busy || g_closing) return;
    if (g_thread.joinable()) g_thread.join();   // the last one, which has ended
    { std::lock_guard<std::mutex> l(g_lock); g_now = {}; g_now.state = CV1_PAIR_STARTING; }
    g_stop = false;
    g_busy = true;
    g_thread = std::thread(Run);
}

void Cv1ReadPairing(Cv1Pairing* pairing) { std::lock_guard<std::mutex> l(g_lock); *pairing = g_now; }
