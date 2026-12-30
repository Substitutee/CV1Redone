#include "tether.h"
#include "steamcard.h"
#include "headset.h"
#include <windows.h>
#include <initguid.h>
#include <usbiodef.h>
#include <winioctl.h>
#include <usbioctl.h>
#include <windowsx.h>
#include <cfgmgr32.h>
#include <shellapi.h>
#include <algorithm>
#include <fstream>
#include <mutex>
#include <string>

namespace {
// Pulled at the PC, the cable's part still lingers for 2.5 s, and longer if it did not start up. In ms, since the headset went.
constexpr ULONGLONG kSure = 3200, kSureStuck = 4700;

// A USB port: the hub it is on and its number there.
struct Port { std::wstring hub; ULONG number = 0; };

struct Hub {
    HANDLE h;
    explicit Hub(const std::wstring& path) : h(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~Hub() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool Ask(DWORD what, void* data, DWORD size) const { DWORD got = 0; return DeviceIoControl(h, what, data, size, data, size, &got, nullptr) != 0; }
};

// The USB 3 side of the port a device is plugged into. The number is 0 if it has none.
Port FastSide(const std::wstring& id) {
    DEVINST dev = 0, parent = 0;
    wchar_t name[MAX_DEVICE_ID_LEN]{};
    ULONG number = 0, size = sizeof(number), n = 0;
    if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS || CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS
        || CM_Get_Device_IDW(parent, name, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS || CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_ADDRESS, nullptr, &number, &size, 0) != CR_SUCCESS) return {};
    GUID kind = GUID_DEVINTERFACE_USB_HUB;
    if (CM_Get_Device_Interface_List_SizeW(&n, &kind, name, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || n < 2) return {};
    std::wstring path(n, L'\0');
    if (CM_Get_Device_Interface_ListW(&kind, name, path.data(), n, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return {};
    path.resize(wcslen(path.c_str()));
    alignas(8) BYTE space[1024]{};
    auto& about = *(USB_PORT_CONNECTOR_PROPERTIES*)space;
    about.ConnectionIndex = number;
    if (!Hub(path).Ask(IOCTL_USB_GET_PORT_CONNECTOR_PROPERTIES, space, sizeof(space) - 2) || !about.CompanionPortNumber) return {};
    if (about.CompanionHubSymbolicLinkName[0]) path = std::wstring(L"\\\\?\\") + about.CompanionHubSymbolicLinkName;
    return { path, about.CompanionPortNumber };
}

// Kept in a file next to the settings, so it is also known when SteamVR starts with the cable already out.
std::wstring PortPath() { const std::wstring s = SettingsPath(); return s.substr(0, s.find_last_of(L'\\') + 1) + L"port.txt"; }
Port LoadPort() {
    Port p;
    std::wifstream f(PortPath().c_str());
    if (!(f >> p.number >> p.hub)) return {};
    return p;
}
void SavePort(const Port& p) { std::wofstream(PortPath().c_str()) << p.number << L' ' << p.hub << L'\n'; }

// Something is on the port, but it did not start up.
bool Stuck(const Port& port) {
    alignas(8) BYTE space[1024]{};
    auto& about = *(USB_NODE_CONNECTION_INFORMATION_EX*)space;
    about.ConnectionIndex = port.number;
    return port.number && Hub(port.hub).Ask(IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, space, sizeof(space))
        && about.ConnectionStatus != NoDeviceConnected && about.ConnectionStatus != DeviceConnected;
}

// The USB 3 part inside the cable stays when the headset end comes out. It does not always start up, though. Then the port
// the headset was on still tells that something is there.
enum class Cable { None, Lingers, Stuck };
Cable OnlyCable() {
    static Port port = LoadPort();
    static bool here = false;
    ULONG n = 0;
    constexpr ULONG kWhich = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    if (CM_Get_Device_ID_List_SizeW(&n, L"USB", kWhich) != CR_SUCCESS || n < 2) return Cable::None;
    std::wstring all(n, L'\0');
    if (CM_Get_Device_ID_ListW(L"USB", all.data(), n, kWhich) != CR_SUCCESS) return Cable::None;
    auto has = [&](const wchar_t* id) { return all.find(id) != std::wstring::npos; };
    if (has(L"VID_2833&PID_0031") || has(L"VID_2833&PID_1031")) {
        if (!here || !port.number) if (const size_t at = all.find(L"USB\\VID_2833&PID_2031\\"); at != std::wstring::npos) {
            const Port now = FastSide(all.c_str() + at);
            if (now.number != port.number || now.hub != port.hub) { port = now; SavePort(port); }
        }
        here = true;
        return Cable::None;
    }
    here = false;
    return has(L"VID_2833&PID_3031") ? Cable::Lingers : Stuck(port) ? Cable::Stuck : Cable::None;
}
}  // namespace

bool CableLoose(unsigned long long lost) {
    static std::mutex one;
    static ULONGLONG since = 0;
    const std::lock_guard<std::mutex> lock(one);
    const ULONGLONG now = GetTickCount64();
    const Cable cable = OnlyCable();
    if (cable == Cable::None) since = 0;
    else if (!since) since = lost && now - lost < 3000 ? lost : now;   // Windows takes up to 2.5 s to see that the headset is gone
    return since && now - since >= (cable == Cable::Lingers ? kSure : kSureStuck);
}

namespace {
constexpr int kWide = 264, kHigh = 131, kGap = 7;
constexpr int kTries = 10, kPatience = 3;   // SteamVR's window takes a moment to start
const wchar_t* kLabels[] = { L"Dismiss", L"More info" };
const wchar_t* kHelp = L"https://help.steampowered.com/en/wizard/HelpWithGame/?appid=250820";   // where SteamVR's own goes

struct Card {
    HWND window = nullptr;
    int dpi = 96, hover = -1, wide = kWide;   // wide: as wide as SteamVR's window, which is not always the same
    POINT off{};                              // from the corner of SteamVR's window
    bool dismissed = false;
    int Px(int v) const { return MulDiv(v, dpi, 96); }
    RECT Px(const RECT& r) const { return { Px(r.left), Px(r.top), Px(r.right), Px(r.bottom) }; }
    int High() const { return wide < 283 ? kHigh + 15 : kHigh; }   // the text takes a line more
    RECT Button(int i) const {
        const int edge = wide < 283 ? 11 : 14;
        const int top = High() - 40;
        return i ? RECT{ edge + 101, top, wide - edge, top + 29 } : RECT{ edge, top, edge + 95, top + 29 };
    }
    int At(LPARAM l) const {
        const POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        for (int i = 0; i < 2; ++i) { const RECT r = Px(Button(i)); if (PtInRect(&r, p)) return i; }
        return -1;
    }
};

void Paint(const Card& card, HDC to) {
    RECT all;
    GetClientRect(card.window, &all);
    const HDC dc = CreateCompatibleDC(to);
    const HBITMAP picture = CreateCompatibleBitmap(to, all.right, all.bottom);
    const HGDIOBJ oldPicture = SelectObject(dc, picture);
    for (int y = 0; y < all.bottom; ++y) {
        const RECT row{ 0, y, all.right, y + 1 };
        auto mix = [&](int a, int b) { return a + (b - a) * y / std::max(1L, all.bottom - 1); };
        SetDCBrushColor(dc, RGB(mix(28, 25), mix(36, 25), mix(41, 27)));
        FillRect(dc, &row, (HBRUSH)GetStockObject(DC_BRUSH));
    }
    auto edge = [&](RECT r, COLORREF c) { SetDCBrushColor(dc, c); FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH)); };
    edge({ 0, 0, 1, all.bottom }, RGB(22, 45, 65));
    edge({ 0, 0, all.right, 1 }, RGB(17, 34, 50));
    edge({ all.right - 1, 0, all.right, all.bottom }, RGB(9, 17, 24));
    edge({ 0, all.bottom - 1, all.right, all.bottom }, RGB(5, 7, 9));
    SetBkMode(dc, TRANSPARENT);
    auto text = [&](const wchar_t* s, RECT r, int size, COLORREF color, UINT how) {
        const HFONT font = CreateFontW(-card.Px(size), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Arial");
        const HGDIOBJ old = SelectObject(dc, font);
        SetTextColor(dc, color);
        r = card.Px(r);
        DrawTextW(dc, s, -1, &r, how | DT_NOPREFIX);
        SelectObject(dc, old);
        DeleteObject(font);
    };
    text(L"Tether Disconnected at Headset", { 11, 10, card.wide - 11, 27 }, 12, RGB(240, 240, 240), DT_SINGLELINE);
    text(L"Your headset's cable has become disconnected at the headset. Please ensure the connection behind the face gasket is firmly seated.",
        { 11, 31, card.wide - 8, card.High() - 44 }, 12, RGB(180, 180, 180), DT_WORDBREAK);
    for (int i = 0; i < 2; ++i) {
        const RECT r = card.Px(card.Button(i));
        SetDCBrushColor(dc, card.hover == i ? RGB(80, 80, 80) : RGB(60, 60, 60));
        FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
        text(kLabels[i], card.Button(i), 13, RGB(210, 210, 210), DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    }
    BitBlt(to, 0, 0, all.right, all.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldPicture);
    DeleteObject(picture);
    DeleteDC(dc);
}

LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM a, LPARAM l) {
    Card* card = (Card*)GetWindowLongPtrW(w, GWLP_USERDATA);
    if (card) switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PAINT: { PAINTSTRUCT p; Paint(*card, BeginPaint(w, &p)); EndPaint(w, &p); return 0; }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, w, 0 };
        TrackMouseEvent(&t);
        if (const int now = card->At(l); now != card->hover) { card->hover = now; InvalidateRect(w, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE: card->hover = -1; InvalidateRect(w, nullptr, FALSE); return 0;
    case WM_LBUTTONUP:
        if (card->At(l) == 0) card->dismissed = true;
        else if (card->At(l) == 1) ShellExecuteW(nullptr, L"open", kHelp, nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
    }
    return DefWindowProcW(w, m, a, l);
}

// SteamVR's status window, and the top of the cards it has stacked on it.
struct Stack { HWND window = nullptr; RECT at{}; LONG top = 0; };
Stack FindStack() {
    Stack s;
    s.window = StatusWindow();
    if (!s.window || !IsWindowVisible(s.window) || IsIconic(s.window) || !GetWindowRect(s.window, &s.at)) return {};
    s.top = s.at.top;
    EnumWindows([](HWND w, LPARAM p) -> BOOL {
        Stack& s = *(Stack*)p;
        DWORD theirs = 0, its = 0;
        RECT r;
        GetWindowThreadProcessId(s.window, &theirs);
        GetWindowThreadProcessId(w, &its);
        if (its == theirs && w != s.window && IsWindowVisible(w) && GetWindowRect(w, &r) && r.left == s.at.left && r.right == s.at.right && r.top < s.top) s.top = r.top;
        return TRUE;
    }, (LPARAM)&s);
    return s;
}

HWND Place(Card& card) {
    const Stack s = FindStack();
    HWND under = HWND_TOP;
    int dpi = GetDpiForSystem();
    if (s.window) { dpi = GetDpiForWindow(s.window); under = GetWindow(s.window, GW_HWNDPREV); }
    const int w = s.window ? s.at.right - s.at.left : MulDiv(kWide, dpi, 96), wide = MulDiv(w, 96, dpi);
    if (dpi != card.dpi || wide != card.wide) { card.dpi = dpi; card.wide = wide; InvalidateRect(card.window, nullptr, FALSE); }
    const int h = card.Px(card.High());
    MONITORINFO screen{ sizeof(screen) };
    GetMonitorInfoW(MonitorFromWindow(s.window, MONITOR_DEFAULTTOPRIMARY), &screen);
    int x = screen.rcWork.right - w - card.Px(kGap), y = screen.rcWork.bottom - h - card.Px(kGap);   // if SteamVR's window is not showing
    if (s.window) { x = s.at.left; y = std::max<int>(screen.rcWork.top, s.top - h - card.Px(kGap)); }
    card.off = { x - s.at.left, y - s.at.top };
    RECT now;
    GetWindowRect(card.window, &now);
    const bool shown = IsWindowVisible(card.window) != 0;
    const bool level = s.window ? under == card.window : shown;   // right on top of SteamVR's window, not of everything
    if (shown && level && now.left == x && now.top == y && now.right == x + w && now.bottom == y + h) return s.window;
    SetWindowPos(card.window, under, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW | (level ? SWP_NOZORDER : 0));
    return s.window;
}

// Windows tells right when SteamVR's window moves, so the card stays with it while it is dragged. SteamVR moves its own cards a
// little later, so where the card belongs in the stack is only worked out again once the window rests.
thread_local Card* t_card = nullptr;
thread_local HWND t_follow = nullptr;
thread_local ULONGLONG t_moved = 0;
void CALLBACK Moved(HWINEVENTHOOK, DWORD, HWND w, LONG object, LONG, DWORD, DWORD) {
    RECT r;
    if (object != OBJID_WINDOW || w != t_follow || !t_card || !t_card->window || IsIconic(w) || !GetWindowRect(w, &r)) return;
    t_moved = GetTickCount64();
    SetWindowPos(t_card->window, nullptr, r.left + t_card->off.x, r.top + t_card->off.y, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
}

void Watch(HANDLE quit, std::atomic<bool>& loose, const std::atomic<unsigned long long>& lost) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HMODULE me = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&Proc, &me);
    WNDCLASSW c{};
    c.lpfnWndProc = Proc;
    c.hInstance = me;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = L"CV1RedoneTether";
    RegisterClassW(&c);
    Card card;
    ULONGLONG looked = 0, asked = 0;
    HWND theirs = nullptr;   // the SteamVR window that shows its own card
    int tries = 0;
    HWINEVENTHOOK hook = nullptr;
    t_card = &card;
    auto follow = [&](HWND w) {
        if (w == t_follow) return;
        if (hook) UnhookWinEvent(hook);
        hook = nullptr;
        t_follow = w;
        DWORD process = 0;
        const DWORD thread = w ? GetWindowThreadProcessId(w, &process) : 0;
        if (thread) hook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, Moved, process, thread, WINEVENT_OUTOFCONTEXT);
    };
    auto close = [&] { follow(nullptr); if (card.window) DestroyWindow(card.window); card.window = nullptr; };
    while (MsgWaitForMultipleObjects(1, &quit, FALSE, 50, QS_ALLINPUT) != WAIT_OBJECT_0) {
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
        const ULONGLONG now = GetTickCount64();
        if (now - looked > 200) {
            looked = now;
            loose = CableLoose(lost);
            if (!loose) card.dismissed = false;
        }
        if (theirs && !IsWindow(theirs)) { theirs = nullptr; tries = 0; }   // SteamVR's window was opened anew
        if (!loose && !theirs) tries = 0;
        if ((loose ? !theirs && tries < kTries : theirs != nullptr) && now - asked > 1000) {
            asked = now;
            ++tries;
            const SteamCard did = ShowSteamCard(loose);
            if (loose && did == SteamCard::Done) theirs = StatusWindow();
            if (!loose && (did != SteamCard::NoWindow || tries > 2 * kTries)) theirs = nullptr;
        }
        if (!loose || card.dismissed || theirs || tries < kPatience) { close(); continue; }   // only if SteamVR's own does not work
        if (!card.window) {
            card.hover = -1;
            card.window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c.lpszClassName, L"Tether Disconnected at Headset", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, me, nullptr);
            if (!card.window) continue;
            SetWindowLongPtrW(card.window, GWLP_USERDATA, (LONG_PTR)&card);
        }
        if (now - t_moved > 150) follow(Place(card));
    }
    close();
    t_card = nullptr;
    UnregisterClassW(c.lpszClassName, me);
}
}  // namespace

void TetherCard::Start(const std::atomic<unsigned long long>& lost) {
    if (thread_.joinable()) return;
    // SteamVR unloads a driver that has no headset, but the card has to stay.
    HMODULE me = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&Proc, &me);
    quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread(Watch, (HANDLE)quit_, std::ref(loose_), std::cref(lost));
}

void TetherCard::Stop() {
    if (!thread_.joinable()) return;
    SetEvent(quit_);
    thread_.join();
    CloseHandle(quit_);
    quit_ = nullptr;
}
