#include <initguid.h>
#include "sensor_cam.h"
#include "../../driver/redone/src/data_path.h"
#include "driver.h"
#include "../../driver/redone/src/sensor.h"
#include "../../driver/redone/src/tracker.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {

std::wstring InMyFolder(const wchar_t* name) {
    wchar_t path[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring s = path;
    return s.substr(0, s.find_last_of(L'\\') + 1) + name;
}

std::wstring DataFile(const wchar_t* name) {
    static const auto data = Cv1Paths::DataRoot(std::filesystem::path(InMyFolder(L"")).parent_path().wstring());
    return data + L"\\" + name;
}
// Serial numbers in the order the sensors were first seen, so "Sensor 1" stays the same one.
std::wstring NumbersPath() { return DataFile(L"sensors.cfg"); }

ULONGLONG PluggedInAt(const std::wstring& path) {
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    ULONG size = sizeof(id);
    DEVPROPTYPE type = 0;
    DEVINST dev = 0;
    FILETIME t{};
    if (CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId, &type, (PBYTE)id, &size, 0) != CR_SUCCESS ||
        CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return 0;
    size = sizeof(t);
    if (CM_Get_DevNode_PropertyW(dev, &DEVPKEY_Device_LastArrivalDate, &type, (PBYTE)&t, &size, 0) != CR_SUCCESS) return 0;
    return (ULONGLONG)t.dwHighDateTime << 32 | t.dwLowDateTime;
}

// Only the normal preview gets extra light. Meter small patches to ignore grain and isolated lights.
struct Preview {
    int level = 0, wait = 4;
    double gain = 1, black = 0;
    std::vector<WORD> history;

    void Meter(Device& dev, const BYTE* gray) {
        std::vector<unsigned> patches;
        patches.reserve(kPixels / 256);
        for (int y = 0; y < kSensorHeight; y += 16) for (int x = 0; x < kSensorWidth; x += 16) {
            unsigned sum = 0;
            for (int row = y; row < y + 16; row += 2)
                for (int col = x; col < x + 16; col += 2) sum += gray[row * kSensorWidth + col];
            patches.push_back(sum);
        }
        std::sort(patches.begin(), patches.end());
        const double middle = patches[patches.size() / 2] / 64.0;
        const double exposureTarget = dev.Compressed() ? 30.0 : 7.5;   // preserve camera exposure and gain
        const int before = level;
        if (middle < exposureTarget * (level ? 0.65 : 0.4) && level < 3) ++level;
        else if (middle > exposureTarget * 1.9 && level > 0) --level;
        if (level != before) {
            dev.PreviewLight(level);
            gain = 1;
            black = 0;
            history.clear();
            return;
        }
        // If the camera is still dark, stretch the shadows without turning the noise floor gray.
        constexpr double target = 30.0;   // same displayed midtones on USB 2 and USB 3
        const double dark = patches[patches.size() / 10] / 64.0;
        const double floor = level ? std::min(dark * 0.8, std::max(0.0, (target - middle) * 0.3)) : 0;
        const double wanted = (level || !dev.Compressed()) ? std::clamp(target / std::max(middle - floor, 0.25), 1.0, 12.0) : 1;
        black += (floor - black) * 0.5;
        gain += (wanted - gain) * 0.5;
    }

    bool Draw(Device& dev, const BYTE* gray, unsigned* out) {
        if (--wait == 0) { Meter(dev, gray); wait = 8; }   // allow for queued frames
        if (gain < 1.05) { history.clear(); return false; }
        // Smooth grain before brightening. Roll off highlights so lamps retain detail.
        unsigned shades[256 * 8];
        for (int i = 0; i < 256 * 8; ++i) {
            const double v = std::max(0.0, i / 8.0 - black);
            const unsigned shown = (unsigned)(255 * v * gain / (255 + v * (gain - 1)) + 0.5);
            shades[i] = 0xFF000000u | shown * 0x010101u;
        }
        const bool first = history.empty();
        history.resize(kPixels);
        for (int y = 0; y < kSensorHeight; ++y) {
            const BYTE* row = gray + y * kSensorWidth;
            const BYTE* above = y ? row - kSensorWidth : row;
            const BYTE* below = y + 1 < kSensorHeight ? row + kSensorWidth : row;
            auto column = [&](int x) { return above[x] + row[x] + below[x]; };
            int left = column(0), center = left;
            for (int x = 0; x < kSensorWidth; ++x) {
                const int right = column(std::min(x + 1, kSensorWidth - 1));
                const int v = (left + center + right) * 16;
                left = center; center = right;
                WORD& prev = history[y * kSensorWidth + x];
                prev = (WORD)(first || std::abs(v - prev) > 24 * 9 * 16 ? v : (5 * prev + v + 3) / 6);
                *out++ = shades[(prev + 9) / 18];
            }
        }
        return true;
    }
};

// driver/redone/sensortrackingcheck.dll, loaded only while "Show tracking" is on. Without the file the rest still works.
class Checker {
public:
    Checker() {
        dll_ = LoadLibraryW(InMyFolder(L"driver\\redone\\sensortrackingcheck.dll").c_str());
        if (!dll_) return;
        Get(open_, "StcOpen"); Get(close_, "StcClose"); Get(radio, "StcRadio"); Get(lens, "StcLens"); Get(look, "StcLook"); Get(recovery, "StcRecovery");
        if (open_ && close_ && radio && lens && look && recovery) t = open_();
    }
    ~Checker() {
        if (t) close_(t);
        if (dll_) FreeLibrary(dll_);
    }
    Checker(const Checker&) = delete;
    Checker& operator=(const Checker&) = delete;
    Stc* t = nullptr;
    decltype(&StcRadio) radio = nullptr;
    decltype(&StcLens) lens = nullptr;
    decltype(&StcLook) look = nullptr;
    decltype(&StcRecovery) recovery = nullptr;
private:
    template <class F> void Get(F& f, const char* name) { f = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(dll_, name))); }
    HMODULE dll_ = nullptr;
    decltype(&StcOpen) open_ = nullptr;
    decltype(&StcClose) close_ = nullptr;
};

}  // namespace

namespace Recalibration {
struct Calls {
    HMODULE dll = LoadLibraryW(InMyFolder(L"driver\\redone\\sensortrackingcheck.dll").c_str());
    decltype(&StcRoomStart) start = Get<decltype(&StcRoomStart)>("StcRoomStart");
    decltype(&StcRoomStop) stop = Get<decltype(&StcRoomStop)>("StcRoomStop");
    decltype(&StcRoomRead) read = Get<decltype(&StcRoomRead)>("StcRoomRead");
    template <class F> F Get(const char* name) { return dll ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(dll, name))) : nullptr; }
    bool all() const { return start && stop && read; }
};
bool g_used = false;   // the DLL is loaded only once it is needed
Calls& Dll() { static Calls calls; return calls; }

// Next to the driver's other settings, so that SteamVR finds it too.
void Start() { g_used = true; if (Dll().all()) Dll().start(DataFile(L"driver\\redone\\steamvr\\sensors.txt").c_str()); }
void Stop(bool wait) { if (g_used && Dll().all()) Dll().stop(wait); }
RoomState Read() {
    RoomState s{};
    if (!g_used) return s;
    if (Dll().all()) Dll().read(&s);
    else { s.state = ROOM_FAILED; strcpy_s(s.note, "sensortrackingcheck.dll is missing or old"); }
    return s;
}
}  // namespace Recalibration

std::vector<SensorInfo> DescribeSensors(const std::vector<std::wstring>& paths) {
    std::vector<std::string> order;
    {
        std::ifstream file(NumbersPath());
        for (std::string line; std::getline(file, line);) if (!line.empty()) order.push_back(line);
    }
    std::vector<std::wstring> sorted = paths;   // new ones get their number in the order they were plugged in
    std::sort(sorted.begin(), sorted.end(), [](const std::wstring& a, const std::wstring& b) {
        const ULONGLONG x = PluggedInAt(a), y = PluggedInAt(b);
        return x != y ? x < y : a < b; });
    const size_t before = order.size();
    std::vector<std::pair<size_t, SensorInfo>> list;
    for (const std::wstring& p : sorted) {
        const std::string serial = Serial(p);
        size_t at = 0;
        if (serial.empty()) at = 1000 + list.size();   // cannot be told apart from others, so not remembered
        else {
            at = std::find(order.begin(), order.end(), serial) - order.begin();
            if (at == order.size()) order.push_back(serial);
        }
        list.push_back({ at, { p, serial } });
    }
    if (order.size() != before) {
        std::ofstream file(NumbersPath(), std::ios::trunc);
        for (const std::string& serial : order) file << serial << '\n';
    }
    std::sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.first < b.first; });
    std::vector<SensorInfo> out;
    size_t next = order.size();
    for (auto& [at, info] : list) {
        const size_t number = (at < order.size() ? at : next++) + 1;
        info.serial = info.name;
        info.name = "Sensor " + std::to_string(number) + (info.name.empty() ? "" : "  (" + info.name + ")");
        out.push_back(info);
    }
    return out;
}

void SensorCam::Use(const std::wstring& path) {
    {
        std::lock_guard<std::mutex> l(lock_);
        if (path == wanted_) return;
        wanted_ = path;
        fresh_ = false;
        error_.clear();
        if (!path.empty()) state_ = State::Starting;
    }
    if (!thread_.joinable() && !path.empty()) thread_ = std::thread(&SensorCam::Run, this);
    wake_.notify_one();
}

void SensorCam::Shutdown() {
    if (!thread_.joinable()) return;
    { std::lock_guard<std::mutex> l(lock_); quit_ = true; wanted_.clear(); }
    wake_.notify_one();
    thread_.join();
    quit_ = false;
}

std::string SensorCam::error() {
    std::lock_guard<std::mutex> l(lock_);
    return error_;
}

std::vector<StcFound> SensorCam::found() {
    std::lock_guard<std::mutex> l(lock_);
    return found_;
}

std::string SensorCam::track_note() {
    std::lock_guard<std::mutex> l(lock_);
    return track_note_;
}

bool SensorCam::TakeFrame(std::vector<unsigned char>& rgba) {
    std::lock_guard<std::mutex> l(lock_);
    if (!fresh_) return false;
    rgba.swap(latest_);
    fresh_ = false;
    return true;
}

bool SensorCam::Wanted(const std::wstring& path) {
    std::lock_guard<std::mutex> l(lock_);
    return !quit_ && wanted_ == path;
}

void SensorCam::Run() {
    for (;;) {
        std::wstring path;
        {
            std::unique_lock<std::mutex> l(lock_);
            if (wanted_.empty()) state_ = State::Off;
            wake_.wait(l, [&] { return quit_ || !wanted_.empty(); });
            if (quit_) return;
            path = wanted_;
        }
        try {
            Session(path);
        } catch (const SensorError& e) {
            Driver::Failed(Serial(path), e.where, e.code);
            std::unique_lock<std::mutex> l(lock_);
            if (wanted_ == path) {
                error_ = e.what();
                fresh_ = false;
                state_ = State::Failed;
            }
            // Try again by itself: the program that was using the sensor may have closed.
            wake_.wait_for(l, std::chrono::seconds(2), [&] { return quit_ || wanted_ != path; });
            if (wanted_ != path) Driver::Failed(Serial(path), CV1_FINE, 0);
        }
    }
}

void SensorCam::Session(const std::wstring& path) {
    auto taken = [] {
        const HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, kSensorsTaken);
        if (h) CloseHandle(h);
        return h != nullptr;
    };
    if (taken()) throw SensorError("SteamVR is using the sensors", CV1_FINE, 0);
    Device dev(path);
    struct Stopper { Device& d; ~Stopper() { d.Stop(); } } stopper{ dev };
    dev.Start();
    std::vector<unsigned char> rgba;
    ULONGLONG last = GetTickCount64();
    const std::string serial = Serial(path);
    ULONGLONG count_from = last + 1000;   // every 5 s the driver hears how the pictures arrive
    bool counting = false, first = true, was_tracking = false;
    std::unique_ptr<Checker> tracker;
    Preview preview;
    bool synced = false;
    Bytes lensData;   // valid for this open sensor only
    ULONGLONG since = 0, retry = 0;   // when tracking went on, when to try the timed pictures again
    auto note = [&](const char* text) { std::lock_guard<std::mutex> l(lock_); track_note_ = text; };
    struct Clear { SensorCam& c; ~Clear() { std::lock_guard<std::mutex> l(c.lock_); c.found_.clear(); c.track_note_.clear(); } } clear{ *this };
    while (Wanted(path)) {
        if (const ULONGLONG now = GetTickCount64(); now >= count_from) {
            const Device::Tally t = dev.TakeTally();
            const double seconds = 5.0 + (now - count_from) / 1000.0;
            // While tracking, the headset sets the pace, so how many come says nothing about the sensor.
            const int expected = tracker || was_tracking ? 0 : (int)(dev.PicturesPerSecond() * seconds + 0.5);
            if (counting) Driver::Pictures(serial, expected, t.complete, 0, t.cut_off, t.damaged);
            counting = true;
            was_tracking = tracker != nullptr;
            count_from = now + 5000;
        }
        if (taken()) throw SensorError("SteamVR is using the sensors", CV1_FINE, 0);
        if (track_ && !tracker) {
            if (preview.level) dev.PreviewLight(0);
            preview = {};
            // Read the lens before starting the headset radio. USB 2 can briefly
            // reject this control transfer while the camera is streaming.
            for (int attempt = 0; lensData.empty(); ++attempt) {
                try { lensData = dev.LensData(); }
                catch (const SensorError& e) {
                    if (!dev.Compressed() || e.where != CV1_ANSWER || e.code != ERROR_GEN_FAILURE || attempt >= 3) throw;
                    Sleep(50 * (attempt + 1));
                }
            }
            tracker = std::make_unique<Checker>();
            since = GetTickCount64();
            if (tracker->t) tracker->lens(tracker->t, lensData.data());
            else note("sensortrackingcheck.dll is missing");
        } else if (!track_ && tracker) {
            if (synced) { dev.Free(); synced = false; }
            tracker.reset();
            note("");
            std::lock_guard<std::mutex> l(lock_);
            found_.clear();
        }
        if (tracker && tracker->t) {
            BYTE id[5];
            const bool ready = tracker->radio(tracker->t, id);
            const ULONGLONG now = GetTickCount64();
            if (ready && !synced && now >= retry) { dev.Synced(id); synced = true; last = now; note(""); }
            else if (synced && (!ready || now - last > 700)) {   // the headset stopped flashing
                dev.Free(); synced = false; last = now; retry = now + 3000;
            }
            if (!synced && now - since > 2500) note(tracker->recovery(tracker->t) ? "Unplug the headset and plug it back in" : "Plug in the headset to track");
        }
        const BYTE* gray = dev.Next(100);
        if (!gray) {
            if (GetTickCount64() - last > 5000) throw SensorError("The sensor is on but sends no picture", CV1_NO_PICTURE, 0);
            continue;
        }
        last = GetTickCount64();
        if (first) { Driver::Failed(serial, CV1_FINE, 0); first = false; }
        rgba.resize((size_t)kPixels * 4);
        unsigned* out = reinterpret_cast<unsigned*>(rgba.data());
        if (tracker || !preview.Draw(dev, gray, out))
            for (DWORD i = 0; i < kPixels; ++i) out[i] = 0xFF000000u | gray[i] * 0x010101u;
        StcFound seen[STC_KINDS];
        const int count = synced ? tracker->look(tracker->t, gray, seen) : 0;
        dev.Release();
        std::lock_guard<std::mutex> l(lock_);
        if (wanted_ != path) break;
        latest_.swap(rgba);
        found_.assign(seen, seen + count);
        fresh_ = true;
        state_ = State::Running;
    }
    Driver::Failed(serial, CV1_FINE, 0);
}
