#include "cv1.h"
#include "steamvr.h"
#include "video.h"
#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <usbiodef.h>
#include <usbioctl.h>
#include "hid.h"
#include "pair.h"
#include "receiver.h"
#include "power.h"
#include "battery.h"
#include "paired.h"
#include "headset.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

const Cv1Error kErrors[] = {
#include "cv1_errors.inc"
};

Cv1Device Make(int kind, const std::string& serial = {}) {
    Cv1Device d{ kind, {} };
    strncpy_s(d.serial, serial.c_str(), _TRUNCATE);
    return d;
}

Cv1Problem Problem(int code, const Cv1Device& device, const std::string& detail = {}, bool serious = true) {
    Cv1Problem p{};
    p.device = device;
    for (const Cv1Error& e : kErrors) if (e.code == code) p.error = e;
    strncpy_s(p.detail, detail.c_str(), _TRUNCATE);
    static const std::map<int, const char*> brief = {
        { -4002, "At USB 2 speed" }, { 4105, "No sensor driver" }, { -4102, "In recovery mode" }, { -6004, "HDMI unplugged" },
        { -4020, "Can't be opened" }, { -4012, "Can't start" }, { -2001, "Sound isn't working" },
        { -4200, "Motion data has gaps" }, { -4201, "Motion data is off" }, { -4202, "Not answering" }, { -4203, "Controller radio is off" },
        { -8011, "Can't be opened" }, { -4029, "Used by another app" }, { -4010, "No picture" }, { -8015, "Stopped answering" },
        { -8013, "Not answering" }, { -8006, "Refused a request" }, { -8602, "Pictures cut off" }, { -8612, "Pictures damaged" },
        { -8603, "Pictures skipped" }, { -8613, "Too few pictures" }, { -8614, "Too many pictures" } };
    if (const auto it = brief.find(code); it != brief.end()) strncpy_s(p.brief, it->second, _TRUNCATE);
    p.serious = serious;
    return p;
}

// ---- Shared by the threads --------------------------------------------------------------------------------

std::mutex g_lock;
std::vector<Cv1Device> g_plugged;                    // headset, sensors and FreeTouch receivers
std::vector<Cv1Problem> g_usb, g_headset;            // found on the USB bus, and by listening to the headset
std::map<std::string, Cv1Problem> g_failed, g_pictures;   // reported about sensors, by serial number
int g_touch[2]{};                                    // CV1_TOUCH_...
TouchBattery g_battery[2];
bool g_low[2]{}, g_nimh = false, g_percent = false;
std::atomic<bool> g_turn_off[2]{};
PairedList g_paired;
std::atomic<bool> g_watch{ false };
std::atomic<ULONGLONG> g_link{ 0 };                   // since when this app has the headset's video link on
std::atomic<bool> g_no_video{ false };
HANDLE g_quit = nullptr;
std::thread g_look, g_listen;

bool Quit(DWORD wait = 0) { return WaitForSingleObject(g_quit, wait) == WAIT_OBJECT_0; }

// ---- What is plugged in -----------------------------------------------------------------------------------

// The FreeTouch serial interface shares its USB IDs with other TinyUSB devices.
constexpr wchar_t kFreeTouchPort[] = L"USB\\VID_CAFE&PID_4001&MI_00\\";
std::vector<std::wstring> UsbParts() {
    const ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    ULONG n = 0;
    if (CM_Get_Device_ID_List_SizeW(&n, L"USB", flags) != CR_SUCCESS || n < 2) return {};
    std::wstring all(n, L'\0');
    if (CM_Get_Device_ID_ListW(L"USB", all.data(), n, flags) != CR_SUCCESS) return {};
    std::vector<std::wstring> list = Split(all);
    list.erase(std::remove_if(list.begin(), list.end(), [](const std::wstring& id) {
        return id.find(L"VID_2833&PID_") == std::wstring::npos && (!kFreeTouchEnabled || id.rfind(kFreeTouchPort, 0) != 0);
    }), list.end());
    return list;
}

// The last part of the name; with '&' in it Windows made it up.
std::string SerialOf(const std::wstring& id) {
    std::string s;
    for (size_t i = id.rfind(L'\\') + 1; i < id.size(); ++i) s += id[i] < 128 ? (char)id[i] : '?';
    return s.find('&') == std::string::npos ? s : std::string();
}

enum class Ask { Speed, Port };
// Speed: 1 if the device runs at USB 3, 0 at anything slower. Port: 1 if the socket it is in has USB 3, 0 if not.
// -1 if Windows cannot tell.
int OnUsb3(DEVINST dev, Ask what = Ask::Speed) {
    DEVINST hub = 0;
    wchar_t id[MAX_DEVICE_ID_LEN]{}, path[512]{};
    ULONG port = 0, size = sizeof(port);
    GUID guid = GUID_DEVINTERFACE_USB_HUB;
    if (CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_ADDRESS, nullptr, &port, &size, 0) != CR_SUCCESS ||
        CM_Get_Parent(&hub, dev, 0) != CR_SUCCESS || CM_Get_Device_IDW(hub, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS ||
        CM_Get_Device_Interface_ListW(&guid, id, path, 512, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || !*path) return -1;
    Handle h(CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!h.ok()) return -1;
    if (what == Ask::Port) {   // a USB 3 socket is two ports to Windows, each naming the other as its companion
        alignas(USB_PORT_CONNECTOR_PROPERTIES) BYTE room[1024]{};
        auto* p = (USB_PORT_CONNECTOR_PROPERTIES*)room;
        p->ConnectionIndex = port;
        DWORD got = 0;
        if (!DeviceIoControl(h.h, IOCTL_USB_GET_PORT_CONNECTOR_PROPERTIES, room, sizeof(room), room, sizeof(room), &got, nullptr)) return -1;
        return p->CompanionPortNumber ? 1 : 0;
    }
    // The older question without _V2 calls USB 3 devices USB 2.
    USB_NODE_CONNECTION_INFORMATION_EX_V2 info{};
    info.ConnectionIndex = port;
    info.Length = sizeof(info);
    info.SupportedUsbProtocols.Usb300 = 1;
    DWORD got = 0;
    if (!DeviceIoControl(h.h, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2, &info, sizeof(info), &info, sizeof(info), &got, nullptr)) return -1;
    return info.Flags.DeviceIsOperatingAtSuperSpeedOrHigher ? 1 : 0;
}

std::wstring ServiceOf(DEVINST dev) {
    wchar_t s[128]{};
    ULONG size = sizeof(s);
    return CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_SERVICE, nullptr, s, &size, 0) == CR_SUCCESS ? s : L"";
}

// Check the product and port without opening it. Another application can keep using the receiver.
std::string FreeTouchPort(DEVINST dev) {
    DEVINST parent = 0;
    ULONG status = 0, problem = 0;
    if (CM_Get_DevNode_Status(&status, &problem, dev, 0) != CR_SUCCESS || !(status & DN_STARTED) ||
        (status & DN_HAS_PROBLEM) || CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS) return {};
    wchar_t product[128]{};
    DEVPROPTYPE type = 0;
    ULONG size = sizeof(product);
    if (CM_Get_DevNode_PropertyW(parent, &DEVPKEY_Device_BusReportedDeviceDesc, &type, (BYTE*)product, &size, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_STRING || _wcsicmp(product, L"FreeTouch dongle") != 0) return {};
    HKEY key;
    if (CM_Open_DevNode_Key(dev, KEY_QUERY_VALUE, 0, RegDisposition_OpenExisting, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS) return {};
    char port[32]{};
    DWORD bytes = sizeof(port);
    const LSTATUS result = RegGetValueA(key, nullptr, "PortName", RRF_RT_REG_SZ, nullptr, port, &bytes);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS || strncmp(port, "COM", 3) || !port[3] || port[3 + strspn(port + 3, "0123456789")]) return {};
    return port;
}

void LookAtUsb() {
    static std::map<std::wstring, int> fast;   // asked once each time something is plugged in
    std::vector<Cv1Device> plugged;
    std::vector<Cv1Problem> problems;
    std::map<std::wstring, int> seen;
    std::string head;   // the headset's serial number
    const std::vector<std::wstring> parts = UsbParts();
    auto has = [&](const wchar_t* pid) { return std::any_of(parts.begin(), parts.end(), [&](auto& id) { return id.find(pid) != std::wstring::npos; }); };
    for (const std::wstring& id : parts) {
        if (id.rfind(kFreeTouchPort, 0) == 0) {
            DEVINST receiver = 0;
            if (CM_Locate_DevNodeW(&receiver, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
                const std::string port = FreeTouchPort(receiver);
                if (!port.empty()) plugged.push_back(Make(CV1_FREETOUCH, port));
            }
            continue;
        }
        const std::wstring pid = id.substr(id.find(L"PID_") + 4, 4);
        const bool whole = id.find(L"&MI_") == std::wstring::npos;
        const bool sensor = pid == L"0211", headset = pid == L"0031" || pid == L"1031", sound = pid == L"0330";
        if (!sensor && !headset && !sound) continue;
        DEVINST dev = 0;
        if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) continue;

        // A part takes its serial number from the whole device above it.
        std::string serial = SerialOf(id);
        if (!whole) {
            DEVINST up = 0;
            wchar_t name[MAX_DEVICE_ID_LEN]{};
            if (CM_Get_Parent(&up, dev, 0) == CR_SUCCESS && CM_Get_Device_IDW(up, name, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) serial = SerialOf(name);
        }
        const Cv1Device device = Make(sensor ? CV1_SENSOR : CV1_HEADSET, sensor ? serial : std::string());
        if (whole && !sound) plugged.push_back(device);
        if (whole && pid == L"0031") head = serial;

        ULONG status = 0, why = 0;
        const bool broken = CM_Get_DevNode_Status(&status, &why, dev, 0) == CR_SUCCESS && (status & DN_HAS_PROBLEM);
        const bool installing = why == CM_PROB_NOT_CONFIGURED || why == CM_PROB_FAILED_INSTALL;
        if (broken && !(sensor && installing))
            problems.push_back(Problem(sound ? -2001 : sensor ? -4012 : -4020, device, "Windows device error " + std::to_string(why)));
        else if (sensor && !whole && id.find(L"&MI_00") != std::wstring::npos && _wcsicmp(ServiceOf(dev).c_str(), L"OCUSBVID") != 0)
            problems.push_back(Problem(4105, device));

        if (pid == L"1031" && whole) problems.push_back(Problem(-4102, device));
        if (sensor && whole) {
            const auto old = fast.find(id);
            seen[id] = old != fast.end() && old->second >= 0 ? old->second : OnUsb3(dev);
            if (seen[id] == 0) problems.push_back(Problem(-4002, device, {}, false));
        }
    }
    // The headset has two hubs, one for USB 3. Nothing in the headset needs that one, and it can fail to start in a good
    // socket too, so only a socket without USB 3 counts.
    if (has(L"PID_0031") && !has(L"PID_3031"))
        for (const std::wstring& id : parts) if (id.find(L"PID_2031\\") != std::wstring::npos) {
            const auto old = fast.find(id);
            DEVINST dev = 0;
            seen[id] = old != fast.end() && old->second >= 0 ? old->second
                : CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS ? OnUsb3(dev, Ask::Port) : -1;
            if (seen[id] == 0) problems.push_back(Problem(-4002, Make(CV1_HEADSET), {}, false));
        }
    fast = std::move(seen);

    std::lock_guard<std::mutex> l(g_lock);
    g_plugged = std::move(plugged);
    g_paired.Use(head);
    g_usb = std::move(problems);
    // Forget what was reported about sensors that are gone.
    for (auto* reports : { &g_failed, &g_pictures })
        for (auto it = reports->begin(); it != reports->end();) {
            const bool here = std::any_of(g_plugged.begin(), g_plugged.end(), [&](const Cv1Device& d) { return d.kind == CV1_SENSOR && it->first == d.serial; });
            it = here ? std::next(it) : reports->erase(it);
        }
}

// ---- Listening to the headset -----------------------------------------------------------------------------

constexpr double kLow = 0.85, kHigh = 1.15;   // Meta allows 15 % too few or too many
constexpr ULONGLONG kPeriod = 5000;

struct Motion { int samples = 0, lost = 0, radio = 0, refused = 0; };

// What Meta checks each period, in the same order. 0 = all well.
int JudgeMotion(const Motion& m, double seconds, int rate, std::string& detail) {
    if (!m.samples) { detail = "no motion data"; return -4201; }
    if (!m.radio) return -4203;
    if (m.lost > 2) { detail = std::to_string(m.lost) + " samples lost in " + std::to_string((int)(seconds + 0.5)) + " s"; return -4200; }
    const double want = rate * seconds;
    if (m.samples < want * kLow || m.samples > want * kHigh) {
        detail = std::to_string((int)(m.samples / seconds)) + " of " + std::to_string(rate) + " samples a second";
        return -4201;
    }
    return m.refused ? -4202 : 0;
}

// Only one program at a time may talk to the headset (see lights.cpp). If another one does, SteamVR or "Show tracking",
// this is left out; they keep the headset awake themselves.
template <class Do> void AskHeadset(Do ask) {
    Handle lock(CreateMutexW(nullptr, FALSE, L"Local\\CV1RedoneHeadset"));
    const DWORD got = lock.ok() ? WaitForSingleObject(lock.h, 0) : WAIT_FAILED;
    if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) return;
    ask();
    ReleaseMutex(lock.h);
}

// False if the headset refused.
bool KeepAwake(HANDLE head) {
    bool ok = true;
    AskHeadset([&] {
        BYTE stay[64] = { 0x11, 0, 0, 0x0B, 0x10, 0x27 };   // for 10 s
        ok = HidD_SetFeature(head, stay, sizeof(stay)) != 0;
    });
    return ok;
}

// The graphics card only sees the headset while its video link is on. The screens stay black: nothing is sent to them.
void Link(HANDLE head, bool on) {
    AskHeadset([&] {
        BYTE r[64] = { 0x1D };
        if (!HidD_GetFeature(head, r, sizeof(r))) return;
        const bool is = r[3] & 1;
        if (is != on) {
            BYTE w[64] = { 0x1D, 0, 0, (BYTE)(on ? r[3] | 1 : r[3] & ~1) };
            if (!HidD_SetFeature(head, w, sizeof(w))) return;
        }
        if (!on) g_link = 0;
        else if (!is || !g_link) g_link = GetTickCount64();
    });
}

// Is HDMI in? While SteamVR runs our driver hears it from SteamVR; otherwise the graphics card is asked.
void LookAtVideo() {
    static int missing = 0;
    static ULONGLONG steam = 0;
    Cv1Headset h;
    Cv1ReadHeadset(&h);
    const ULONGLONG now = GetTickCount64(), link = g_link;
    if (h.running) { steam = now; missing = 0; g_no_video = h.connected && h.no_picture; return; }
    if (!link || now - link < 3000 || now - steam < 6000) { missing = 0; g_no_video = false; return; }   // it needs a moment to show up
    const int sees = SeesHeadsetScreen();
    missing = sees == 0 ? missing + 1 : 0;
    g_no_video = missing >= 2;
}

// Until the headset is gone or nobody wants to know. False if it could not be opened.
bool Listen() {
    std::lock_guard<std::mutex> use(HeadsetUse());
    Handle head(OpenHeadset(L"mi_00", GENERIC_READ | GENERIC_WRITE, 0));
    Handle motion(OpenHeadset(L"mi_00", GENERIC_READ, FILE_FLAG_OVERLAPPED)), radio(OpenHeadset(L"mi_01", GENERIC_READ, FILE_FLAG_OVERLAPPED));
    Handle talk(OpenHeadset(L"mi_01", GENERIC_READ | GENERIC_WRITE, 0));
    if (!head.ok() || !motion.ok() || !radio.ok() || !talk.ok()) return false;
    bool restarts = false;
    AskHeadset([&] { restarts = LeavePairingMode(head.h); });   // the app was closed in the middle of it
    if (restarts) return true;
    HidD_SetNumInputBuffers(motion.h, 512);
    HidD_SetNumInputBuffers(radio.h, 512);
    int rate = 1000;
    AskHeadset([&] {
        BYTE config[64] = { 2 };
        if (HidD_GetFeature(head.h, config, sizeof(config)) && (config[5] | config[6] << 8)) rate = config[5] | config[6] << 8;
    });

    Reader move(motion.h), air(radio.h);
    if (!move.Ask() || !air.Ask()) return true;
    const bool video = SeesHeadsetScreen() >= 0;
    struct Off { HANDLE head; bool on; ~Off() { if (on) Link(head, false); g_link = 0; } } off{ head.h, video };
    const ULONGLONG start = GetTickCount64();
    ULONGLONG awake = 0, from = start + 1000, heard[2]{};   // it takes a moment to wake up
    TouchPower power[2];
    TouchBattery battery[2];
    g_turn_off[0] = g_turn_off[1] = false;                  // not one from before
    ULONGLONG asked[2]{};                                   // for its serial number
    bool named[2]{};
    Motion m;
    int next = -1, bad = 0;
    using Message = std::array<BYTE, 28>;
    std::deque<Message> before[2][2];   // [place in the report][touch]
    while (g_watch && !PairingBusy() && !Quit()) {
        ULONGLONG now = GetTickCount64();
        if (!awake || now - awake > 4000) { if (!KeepAwake(head.h)) ++m.refused; if (video) Link(head.h, true); awake = now; }
        const HANDLE events[] = { move.event.h, air.event.h };
        const DWORD which = WaitForMultipleObjects(2, events, FALSE, 200);
        DWORD got = 0;
        now = GetTickCount64();
        if (which == WAIT_OBJECT_0) {
            if (!move.Take(got)) return true;   // unplugged
            const BYTE* r = move.report;
            if (r[0] == 0x0B && now >= from) {
                const int count = r[4] | r[5] << 8, more = (next < 0 ? 0 : (count - next) & 0xFFFF);
                m.samples += r[3];
                if (more < 0x8000) m.lost += more;
                next = (count + r[3]) & 0xFFFF;
            }
            if (!move.Ask()) return true;
        } else if (which == WAIT_OBJECT_0 + 1) {
            if (!air.Take(got)) return true;
            if (now >= from) ++m.radio;
            if (got >= 61 && air.report[0] == 0x0C)
                for (int place = 0; place < 2; ++place) {
                    Message msg;
                    std::memcpy(msg.data(), air.report + 5 + 28 * place, msg.size());
                    if (msg[0] != 2 && msg[0] != 3) continue;   // 1 is the remote
                    // The headset repeats a controller's last words after it went away, so only new ones count.
                    std::deque<Message>& old = before[place][msg[0] - 2];
                    if (std::find(old.begin(), old.end(), msg) != old.end()) continue;
                    old.push_back(msg);
                    if (old.size() > 4) old.pop_front();
                    if (old.size() > 2) { heard[msg[0] - 2] = now; power[msg[0] - 2].Heard(now); }
                }
            if (!air.Ask()) return true;
        }
        if (now >= from + kPeriod) {
            std::string detail;
            const int code = JudgeMotion(m, (now - from) / 1000.0, rate, detail);
            bad = code ? bad + 1 : 0;
            if (bad != 1) {   // one bad period may just be a busy PC
                std::lock_guard<std::mutex> l(g_lock);
                g_headset.clear();
                if (code) g_headset.push_back(Problem(code, Make(CV1_HEADSET), detail, code != -4200));
            }
            m = {};
            next = -1;
            from = now;
        }
        for (int t = 0; t < 2; ++t) {
            if (g_turn_off[t].exchange(false)) power[t].TurnOff(now);
            power[t].Step(now, [&](BYTE what, DWORD value, bool patient) {
                bool ok = false;
                AskHeadset([&] { ok = TouchTell(talk.h, t, what, value, patient); });
                return ok;
            });
        }
        for (int t = 0; t < 2; ++t) {
            const bool up = power[t].State() == CV1_TOUCH_AWAKE;
            if (!heard[t] || !battery[t].Due(now, up, power[t].State() == CV1_TOUCH_ASLEEP, heard[t])) continue;
            int mv = 0;
            AskHeadset([&] { mv = TouchVoltage(talk.h, t, !up); });
            battery[t].Said(now, mv, up);
        }
        // Whenever one shows up: it may be another one than last time.
        for (int t = 0; t < 2; ++t) {
            const bool here = heard[t] && now - heard[t] < 4000;
            if (!here || power[t].State() == CV1_TOUCH_OFF) { named[t] = false; battery[t] = {}; }   // it may come back with a new one
            if (!here || named[t] || power[t].State() != CV1_TOUCH_AWAKE || now - asked[t] < 2000) continue;
            asked[t] = now;
            std::string serial;
            AskHeadset([&] { serial = TouchSerial(talk.h, t); });
            named[t] = !serial.empty();
            std::lock_guard<std::mutex> l(g_lock);
            if (named[t]) g_paired.Add(t, serial);
        }
        std::lock_guard<std::mutex> l(g_lock);
        for (int t = 0; t < 2; ++t) {
            if (heard[t] && now - heard[t] < 4000) { g_touch[t] = power[t].State(); g_battery[t] = battery[t]; g_paired.Add(t); }
            else if (now - start > 5000) g_touch[t] = CV1_TOUCH_OFF;
        }
    }
    return true;
}

void RunListen() {
    int refused = 0;
    while (!Quit(refused ? 1000 : 300)) {
        bool here = false;
        {
            std::lock_guard<std::mutex> l(g_lock);
            here = std::any_of(g_plugged.begin(), g_plugged.end(), [](const Cv1Device& d) { return d.kind == CV1_HEADSET; });
            if (!here) { g_touch[0] = g_touch[1] = CV1_TOUCH_OFF; g_headset.clear(); refused = 0; }
        }
        if (!here || !g_watch || PairingBusy()) continue;
        refused = Listen() ? 0 : refused + 1;
        if (refused == 3) {   // not just being plugged in
            std::lock_guard<std::mutex> l(g_lock);
            if (g_usb.empty()) g_headset.assign(1, Problem(-4020, Make(CV1_HEADSET)));
        }
    }
}

}  // namespace

void TouchPaired(int touch) { std::lock_guard<std::mutex> l(g_lock); g_paired.Add(touch); }

void UseSettings(const Cv1Settings& s) {
    std::lock_guard<std::mutex> l(g_lock);
    g_nimh = s.battery_nimh;
    g_percent = s.battery_percent;
}

std::string ReceiverPort() {
    std::string port;
    for (const auto& id : UsbParts()) if (id.rfind(kFreeTouchPort, 0) == 0) {
        DEVINST dev;
        if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) continue;
        const std::string found = FreeTouchPort(dev);
        if (found.empty()) continue;
        if (!port.empty()) return {}; // never guess between two receivers
        port = found;
    }
    return port;
}

void Cv1Start() {
    if (g_quit) return;
    UseSettings(LoadSettings());
    const std::wstring settings = SettingsPath();
    g_paired.Load(settings.substr(0, settings.find_last_of(L'\\') + 1) + L"controllers.txt");
    PairingLog(settings.substr(0, settings.find_last_of(L'\\') + 1) + L"pairing.txt");
    g_quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LookAtUsb();   // so the first Cv1Read already knows
    LookAtSteamVr();
    LookAtUsbDriver();
    g_look = std::thread([] { while (!Quit(1000)) { LookAtUsb(); LookAtSteamVr(); LookAtUsbDriver(); LookAtVideo(); } });
    g_listen = std::thread(RunListen);
    StartReceiver(nullptr);
}

void Cv1Stop() {
    if (!g_quit) return;
    SetEvent(g_quit);
    StopReceiver();
    StopPairing();
    g_look.join();
    g_listen.join();
    CloseHandle(g_quit);
    g_quit = nullptr;
}

void Cv1Watch(bool on) { g_watch = on; }
void Cv1TurnOff(int touch) { if ((touch == 0 || touch == 1) && !DriverTurnOff(touch)) g_turn_off[touch] = true; }

void Cv1Read(Cv1Status* status) {
    *status = {};
    Cv1Headset headset;
    Cv1ReadHeadset(&headset);
    DriverTouch driver[2];
    const bool told = DriverTouches(driver);
    std::lock_guard<std::mutex> l(g_lock);
    int state[2] = { g_touch[0], g_touch[1] }, mv[2] = { g_battery[0].mv, g_battery[1].mv };
    for (int t = 0; told && t < 2; ++t) {
        state[t] = driver[t].state;
        mv[t] = driver[t].mv;
        if (driver[t].serial[0]) g_paired.Add(t, driver[t].serial);
    }
    auto device = [&](const Cv1Device& d) { if (status->devices < kCv1Most) status->device[status->devices++] = d; };
    auto problem = [&](const Cv1Problem& p) { if (status->problems < kCv1Most) status->problem[status->problems++] = p; };
    for (const Cv1Device& d : g_plugged) if (d.kind == CV1_HEADSET) device(d);
    if (headset.loose && !status->devices) {   // the cable is in the PC, but nothing is on its other end
        Cv1Problem p = Problem(0, Make(CV1_HEADSET), "push it in firmly behind the face foam");
        p.error = { 0, "", "The cable is unplugged at the headset" };
        strncpy_s(p.brief, "Cable unplugged at headset", _TRUNCATE);
        device(p.device);
        problem(p);
    }
    for (int t = 0; t < 2; ++t) {
        status->touch_state[t] = state[t];
        status->battery[t] = state[t] ? mv[t] : 0;
        status->battery_level[t] = TouchBattery::Level(status->battery[t], g_nimh);
        status->battery_low[t] = g_low[t] = status->battery[t] && TouchBattery::Low(status->battery_level[t], g_low[t]);
    }
    for (int t = 0; t < 2; ++t) {
        std::vector<std::string> all = g_paired.Get(t);
        const std::string current = all.empty() ? std::string() : all[0];
        std::sort(all.begin(), all.end());   // so they keep their places
        for (const std::string& serial : all) {
            if (status->touches == kCv1MostTouches) break;
            Cv1Touch& touch = status->touch[status->touches++];
            touch = { t, {}, serial == current };
            strncpy_s(touch.serial, serial.c_str(), _TRUNCATE);
        }
    }
    status->radio_off = std::any_of(g_headset.begin(), g_headset.end(), [](const Cv1Problem& p) { return p.error.code == -4203; });
    for (int t = 0; t < 2; ++t) if (state[t]) device(Make(CV1_TOUCH_LEFT + t));
    for (const Cv1Device& d : g_plugged) if (d.kind == CV1_SENSOR || d.kind == CV1_FREETOUCH) device(d);
    if (g_no_video && std::any_of(g_plugged.begin(), g_plugged.end(), [](const Cv1Device& d) { return d.kind == CV1_HEADSET; })) {
        Cv1Problem p = Problem(-6004, Make(CV1_HEADSET), "or not in the graphics card's port");
        p.error.text = "HDMI is unplugged";
        problem(p);
    }
    for (const Cv1Problem& p : g_usb) problem(p);
    for (const Cv1Problem& p : g_headset) problem(p);
    for (int t = 0; t < 2; ++t) if (status->battery_low[t]) {
        char left[32];
        if (g_percent) std::snprintf(left, sizeof(left), "%d%% left", status->battery_level[t]);
        else std::snprintf(left, sizeof(left), "%.2f V left", status->battery[t] / 1000.0);
        Cv1Problem p = Problem(0, Make(CV1_TOUCH_LEFT + t), left, false);
        p.error = { 0, "", "The battery is nearly empty" };
        strncpy_s(p.brief, "Battery low", _TRUNCATE);
        problem(p);
    }
    for (const auto& [serial, p] : g_failed) problem(p);
    for (const auto& [serial, p] : g_pictures) if (!g_failed.count(serial)) problem(p);
}

void Cv1Failed(const char* serial, int where, unsigned long error) {
    std::lock_guard<std::mutex> l(g_lock);
    g_pictures.erase(serial);
    if (where == CV1_FINE) { g_failed.erase(serial); return; }
    // As in Meta's CallDriver: 0xE0000001 is how the sensor driver says somebody else has the camera.
    int code = where == CV1_OPEN ? -8011 : where == CV1_NO_PICTURE ? -4010 : -8006;
    if (error == 0xE0000001 || error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_BUSY) code = -4029;
    else if (error == ERROR_DEVICE_NOT_CONNECTED || error == ERROR_GEN_FAILURE || error == ERROR_BAD_COMMAND) code = -8015;
    else if (where == CV1_ANSWER && (error == ERROR_OPERATION_ABORTED || error == ERROR_SEM_TIMEOUT)) code = -8013;
    g_failed[serial] = Problem(code, Make(CV1_SENSOR, serial), error ? "Windows error " + std::to_string(error) : "");
}

void Cv1Pictures(const char* serial, int expected, int complete, int skipped, int cut_off, int damaged) {
    // The same limits as Meta's, in the same order.
    int code = 0;
    std::string detail;
    if (cut_off > 1)      { code = -8602; detail = std::to_string(cut_off) + " cut off"; }
    else if (damaged > 5) { code = -8612; detail = std::to_string(damaged) + " damaged"; }
    else if (skipped > 1) { code = -8603; detail = std::to_string(skipped) + " skipped"; }
    else if (expected && (complete < (int)(expected * kLow) || complete > (int)(expected * kHigh))) {
        code = complete < expected ? -8613 : -8614;
        detail = std::to_string(complete) + " instead of " + std::to_string(expected);
    }
    std::lock_guard<std::mutex> l(g_lock);
    g_failed.erase(serial);
    g_pictures.erase(serial);
    if (code) g_pictures[serial] = Problem(code, Make(CV1_SENSOR, serial), detail + " in 5 s", false);
}

int Cv1Errors(const Cv1Error** list) {
    *list = kErrors;
    return (int)(sizeof(kErrors) / sizeof(kErrors[0]));
}
