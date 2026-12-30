#include "steamcard.h"
#include <windows.h>
#include <cstring>
#include <vector>

namespace {
constexpr const wchar_t* kMessage = L"CV1RedoneTetherCard";
constexpr INT_PTR kDone = 1, kFailed = 2;

// ---- Inside SteamVR's window ----
struct Object { void** table; };
using MetaOf = void* (*)(Object*);   // the first virtual function of every Qt object
using IndexOf = int (*)(void*, const char*);
using Call = int (*)(Object*, int, int, void**);

struct Range { const BYTE* begin = nullptr; const BYTE* end = nullptr; };
Range Section(const BYTE* exe, const char* name) {
    const auto* head = (const IMAGE_NT_HEADERS*)(exe + ((const IMAGE_DOS_HEADER*)exe)->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(head);
    for (int i = 0; i < head->FileHeader.NumberOfSections; ++i, ++s)
        if (std::strncmp((const char*)s->Name, name, 8) == 0) return { exe + s->VirtualAddress, exe + s->VirtualAddress + s->Misc.VirtualSize };
    return {};
}

// The functions of a class, found by the name the compiler leaves in every program for it.
const void* TableOf(const BYTE* exe, const char* name) {
    const Range data = Section(exe, ".data"), fixed = Section(exe, ".rdata");
    const size_t size = std::strlen(name) + 1;
    const BYTE* type = nullptr;
    for (const BYTE* p = data.begin; p && p + 16 + size <= data.end; p += 8) if (std::memcmp(p + 16, name, size) == 0) { type = p; break; }
    if (!type) return nullptr;
    for (const BYTE* p = fixed.begin; p && p + 24 <= fixed.end; p += 4) {   // what ties the two together
        const DWORD* d = (const DWORD*)p;
        if (d[0] != 1 || d[1] != 0 || d[3] != DWORD(type - exe) || d[5] != DWORD(p - exe)) continue;
        for (const BYTE* q = fixed.begin; q + 16 <= fixed.end; q += 8) if (*(const BYTE* const*)q == p) return q + 8;
    }
    return nullptr;
}

// SteamVR's window keeps one of these, and remembers where.
Object* FindOne(const char* name) {
    const BYTE* exe = (const BYTE*)GetModuleHandleW(nullptr);
    const void* table = TableOf(exe, name);
    const Range data = Section(exe, ".data");
    for (const BYTE* p = data.begin; table && p + 8 <= data.end; p += 8) {
        const ULONG_PTR at = *(const ULONG_PTR*)p;
        const void* first = nullptr;
        if (at < 0x10000 || at % 8 || at >> 47) continue;
        if (ReadProcessMemory(GetCurrentProcess(), (const void*)at, &first, sizeof(first), nullptr) && first == table) return (Object*)at;
    }
    return nullptr;
}

bool CallByName(const char* name) {
    const HMODULE core = GetModuleHandleW(L"Qt5Core.dll");
    if (!core) return false;
    const auto index = (IndexOf)GetProcAddress(core, "?indexOfMethod@QMetaObject@@QEBAHPEBD@Z");
    const auto call = (Call)GetProcAddress(core, "?metacall@QMetaObject@@SAHPEAVQObject@@W4Call@1@HPEAPEAX@Z");
    Object* o = FindOne(".?AVCQVRStatusController@@");
    if (!index || !call || !o) return false;
    const int i = index(((MetaOf)o->table[0])(o), name);
    if (i < 0) return false;
    void* none[] = { nullptr };
    call(o, 0, i, none);
    return true;
}

// Better no card than SteamVR's window going down.
INT_PTR Guarded(const char* name) {
    __try { return CallByName(name) ? kDone : kFailed; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kFailed; }
}

LRESULT CALLBACK Inside(int code, WPARAM w, LPARAM l) {
    static const UINT message = RegisterWindowMessageW(kMessage);
    const CWPSTRUCT* m = (const CWPSTRUCT*)l;
    if (code == HC_ACTION && m->message == message)
        SetPropW(m->hwnd, kMessage, (HANDLE)Guarded(m->wParam ? "SIG_TetherDisconnected()" : "SIG_TetherReconnected()"));
    return CallNextHookEx(nullptr, code, w, l);
}
}  // namespace

// ---- Outside ----
namespace {
// Windows loads this DLL into SteamVR's window from its file. After an update while SteamVR runs, that is another build, where
// Inside() is somewhere else, and SteamVR's window would crash.
bool SameAsFile(HMODULE me) {
    wchar_t path[MAX_PATH * 2]{};
    GetModuleFileNameW(me, path, MAX_PATH * 2);
    const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const BYTE* mine = (const BYTE*)me;
    const IMAGE_NT_HEADERS* a = (const IMAGE_NT_HEADERS*)(mine + ((const IMAGE_DOS_HEADER*)mine)->e_lfanew);
    const DWORD size = a->OptionalHeader.SizeOfHeaders;
    std::vector<BYTE> disk(size);
    DWORD got = 0;
    const bool read = ReadFile(file, disk.data(), size, &got, nullptr) && got == size;
    CloseHandle(file);
    const LONG at = read ? ((const IMAGE_DOS_HEADER*)disk.data())->e_lfanew : -1;
    if (at < 0 || at + sizeof(IMAGE_NT_HEADERS) > size) return false;
    const IMAGE_NT_HEADERS* b = (const IMAGE_NT_HEADERS*)(disk.data() + at);
    return a->Signature == b->Signature && a->FileHeader.TimeDateStamp == b->FileHeader.TimeDateStamp && a->OptionalHeader.SizeOfImage == b->OptionalHeader.SizeOfImage
        && a->OptionalHeader.SizeOfCode == b->OptionalHeader.SizeOfCode && a->OptionalHeader.AddressOfEntryPoint == b->OptionalHeader.AddressOfEntryPoint;
}
}  // namespace

HWND StatusWindow() { return FindWindowW(L"Qt5QWindowIcon", L"SteamVR Status"); }

SteamCard ShowSteamCard(bool on) {
    const HWND window = StatusWindow();
    if (!window) return SteamCard::NoWindow;
    HMODULE me = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&Inside, &me);
    if (!SameAsFile(me)) return SteamCard::Failed;
    RemovePropW(window, kMessage);
    const HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, Inside, me, GetWindowThreadProcessId(window, nullptr));
    if (!hook) return SteamCard::Failed;
    DWORD_PTR result = 0;
    const bool answered = SendMessageTimeoutW(window, RegisterWindowMessageW(kMessage), on, 0, SMTO_ABORTIFHUNG, 2000, &result) != 0;
    UnhookWindowsHookEx(hook);   // Windows takes the DLL out of SteamVR's window again
    const INT_PTR did = (INT_PTR)RemovePropW(window, kMessage);
    return did == kDone ? SteamCard::Done : answered || did ? SteamCard::Failed : SteamCard::NoWindow;   // busy: ask again
}
