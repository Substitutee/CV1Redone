#include "headset.h"
#include "native_bridge.h"
#include "data_path.h"
#include "hid.h"
#include "lights.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace {
constexpr ULONGLONG kScreenStart = 2500; // the video link needs about 1 s; SteamVR fails (422) if it looks before that

std::wstring MyFolder() {
    HMODULE me = nullptr;
    wchar_t path[MAX_PATH * 2]{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&MyFolder, &me);
    GetModuleFileNameW(me, path, MAX_PATH * 2);
    std::wstring s(path);
    return s.substr(0, s.find_last_of(L'\\') + 1);
}
}  // namespace

std::wstring SteamDriverPath() {
    // In the app this is driver/redone/cv1.dll, in SteamVR driver/redone/steamvr/bin/win64/driver_cv1.dll.
    const std::wstring here = MyFolder(), tail = L"bin\\win64\\";
    const bool copy = here.size() > tail.size() && here.compare(here.size() - tail.size(), tail.size(), tail) == 0;
    return copy ? here.substr(0, here.size() - tail.size() - 1) : here + L"steamvr";
}

std::wstring SettingsPath() {
    static const auto path = Cv1Paths::RedoneData(std::filesystem::path(SteamDriverPath()).parent_path()) + L"\\steamvr\\settings.txt";
    return path;
}

std::wstring SensorsPath() { const std::wstring s = SettingsPath(); return s.substr(0, s.find_last_of(L'\\') + 1) + L"sensors.txt"; }

Cv1Settings LoadSettings() {
    Cv1Settings s;
    std::ifstream f(SettingsPath().c_str());
    std::string name;
    float v = 0;
    while (f >> name >> v) {
        if (name == "three_dof") s.three_dof = v != 0;
        if (name == "always_worn") s.always_worn = v != 0;
        if (name == "auto_ipd") s.auto_ipd = v != 0;
        if (name == "battery_percent") s.battery_percent = v != 0;
        if (name == "battery_nimh") s.battery_nimh = v != 0;
        if (name == "vibration") s.vibration = std::clamp(v, 0.0f, kMaxVibration);
        if (name == "ipd") s.ipd = std::clamp(v, kIpdMin, kIpdMax);
    }
    return s;
}

bool SaveSettings(const Cv1Settings& s) {
    const std::wstring path = SettingsPath(), fresh = path + L".new";   // so nobody reads half a file
    {
        std::ofstream f(fresh.c_str());
        f << "three_dof " << (s.three_dof ? 1 : 0) << "\nauto_ipd " << (s.auto_ipd ? 1 : 0) << "\nipd " << s.ipd
          << "\nbattery_percent " << (s.battery_percent ? 1 : 0) << "\nbattery_nimh " << (s.battery_nimh ? 1 : 0)
          << "\nalways_worn " << (s.always_worn ? 1 : 0)
          << "\nvibration " << s.vibration << "\n";
        if (!f.good()) return false;
    }
    for (int i = 0; i < 20; ++i) {   // the driver may be reading it just now
        if (MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        Sleep(5);
    }
    return false;
}

void HeadsetLink::Start() {
    quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // Its being there also tells "Show tracking" to let go of the headset.
    memory_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DriverState), kDriverMemory);
    state_ = memory_ ? (DriverState*)MapViewOfFile(memory_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DriverState)) : nullptr;
    if (state_) state_->version = kDriverVersion;
    thread_ = std::thread(&HeadsetLink::Run, this);
}

void HeadsetLink::Stop() {
    if (!quit_) return;
    SetEvent(quit_);
    thread_.join();
    tracker_.Stop();
    if (state_) { state_->tick = state_->called = 0; UnmapViewOfFile(state_); }
    if (memory_) CloseHandle(memory_);
    CloseHandle(quit_);
    quit_ = memory_ = nullptr;
    state_ = nullptr;
}

void HeadsetLink::Tell() {
    if (!state_) return;
    state_->connected = connected_; state_->worn = worn();
    state_->proximity = proximity_;
    state_->slider = slider_;
    state_->no_picture = no_picture;
    state_->tick = GetTickCount64();
}

void HeadsetLink::TellTouch(int touch, int state, int mv, const std::string& serial) {
    if (!state_) return;
    state_->touch[touch].state = state;
    state_->touch[touch].mv = mv;
    strncpy_s(state_->touch[touch].serial, serial.c_str(), _TRUNCATE);
}

void HeadsetLink::Run() {
    do {
        Session();
        tracker_.End();
        if (connected_) lost_ = GetTickCount64();
        connected_ = worn_ = ready_ = false;
        { const std::lock_guard<std::mutex> hold(facing_lock_); facing_.known = false; }
        Tell();
    } while (WaitForSingleObject(quit_, 250) != WAIT_OBJECT_0);
}

// Until the headset is gone or the driver stops.
void HeadsetLink::Session() {
    // Only one program at a time may send to the headset; several at once can crash it.
    Handle lock(CreateMutexW(nullptr, FALSE, L"Local\\CV1RedoneHeadset"));
    const DWORD mine = lock.ok() ? WaitForSingleObject(lock.h, 0) : WAIT_FAILED;
    if (mine != WAIT_OBJECT_0 && mine != WAIT_ABANDONED) { trouble_ = Trouble::InUse; return; }
    struct Free { HANDLE h; ~Free() { ReleaseMutex(h); } } release{ lock.h };

    if (FindHeadset(L"mi_00").empty()) {
        trouble_ = FindHeadset(L"", L"vid_2833&pid_1031").empty() ? Trouble::NotPlugged : Trouble::Recovery;
        return;
    }
    trouble_ = Trouble::Usb;   // until it answers
    Handle head(OpenHeadset(L"mi_00", GENERIC_READ | GENERIC_WRITE, 0)), reports(OpenHeadset(L"mi_00", GENERIC_READ, FILE_FLAG_OVERLAPPED));
    if (!head.ok() || !reports.ok()) return;
    auto get = [&](BYTE id, BYTE (&r)[64]) { std::memset(r, 0, sizeof(r)); r[0] = id; return HidD_GetFeature(head.h, r, sizeof(r)) != 0; };
    auto awake = [&] { BYTE r[64] = { 0x11, 0, 0, 0x0B, 0x10, 0x27 }; return HidD_SetFeature(head.h, r, sizeof(r)) != 0; };   // for 10 s
    // What is switched on: bit 1 the screens, bit 2 the sound; the lights stay as they are. Switching the screens off also cuts
    // the video link, which SteamVR takes for a pulled cable, so all stays on until SteamVR closes.
    constexpr BYTE kScreens = 1, kSound = 2;
    auto power = [&](BYTE on, BYTE off) {
        BYTE r[64];
        if (!get(0x1D, r)) return false;
        const BYTE want = (BYTE)((r[3] & ~off) | on);
        if (want == r[3]) return true;
        BYTE w[64] = { 0x1D, 0, 0, want };
        return HidD_SetFeature(head.h, w, sizeof(w)) != 0;
    };

    std::unique_lock<std::mutex> alone(sending_);
    BYTE r[64];
    if (!awake() || !get(0x1E, r)) return;
    r[24] = 0;
    if (!connected_) serial_ = (const char*)r + 3;
    if (!power(kScreens | kSound, 0)) return;
    auto quick = [&] {   // while sending
        int was = 0;
        const bool good = FullRate(head.h, &was);
        if ((!good || was != 2) && tracker_.log) {
            char text[120];
            snprintf(text, sizeof(text), good ? "cv1: the headset only told how it moves every %d ms, now every 2\n" : "cv1: could not have the headset tell how it moves every 2 ms (%d)\n", was);
            tracker_.log(text);
        }
    };
    quick();

    // The lights the sensors see it by, only while they are used.
    LightsBefore lights_before;
    bool lit = false;
    Turning turning;
    auto follow = [&](bool on) {   // while sending
        Model lights;
        BYTE id[5];
        if (on && !lit) {
            tracker_.Start(SensorsPath());
            if (!tracker_.on() || !LightsOn(lights, id, lights_before)) return;
            tracker_.Begin(lights, id, turning.factory);
            lit = true;
        } else if (!on && lit) {
            tracker_.End();
            LightsOff(lights_before);
            lit = false;
        }
    };
    LensSlider slider;
    Wearing wearing;
    BYTE big[69] = { 3 };
    if (HidD_GetFeature(head.h, big, sizeof(big))) turning.factory.Read(big);
    // The lens slider's scale is block 4 of the headset's memory. 0x80 asks to READ it; without that the same report would
    // write to the memory, so nothing else is ever sent here.
    BYTE ask[69] = { 0x21, 0, 0, 4, 0x80 };
    bool scale = false;
    if (HidD_SetFeature(head.h, ask, sizeof(ask))) for (int i = 0; i < 10 && !scale; ++i) {
        Sleep(10);
        std::memset(big, 0, sizeof(big));
        big[0] = 0x21;
        scale = HidD_GetFeature(head.h, big, sizeof(big)) && big[3] == 4 && !(big[4] & 1) && big[5];
    }
    if (scale) slider.Read(big + 5);
    NativeCV1::Bridge native;
    const std::wstring preference = (std::filesystem::path(SettingsPath()).parent_path()/L"controller-tracking.txt").wstring();
    // Meta's tracking runs in the app's own exe; its Rift.dll is the user's copy (frontend/src/meta_file.h).
    const auto helper = (std::filesystem::path(SteamDriverPath()).parent_path().parent_path().parent_path()/L"CV1 Redone.exe").wstring();
    const auto rift = (std::filesystem::path(SettingsPath()).parent_path().parent_path()/L"meta-test"/L"Rift.dll").wstring();
    bool wanted=false, failed=false, stopping=false, reported=false;
    ULONGLONG poll=0,stopAt=0;
    auto note=[&](const char* text){if(tracker_.log)tracker_.log(text);};
    follow(use_sensors_);

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   // a late turn is a view that lags
    HidD_SetNumInputBuffers(reports.h, 256);   // a thousand come in every second
    Reader in(reports.h);
    if (!in.Ask()) return;
    const ULONGLONG start = GetTickCount64();
    ULONGLONG woke = start, told = 0, heard = start, searched = start, switched = start;
    int since = 0, slow = 0;
    ULONGLONG hurried = start;
    alone.unlock();
    connected_ = true;
    trouble_ = Trouble::None;
    const HANDLE events[] = { quit_, in.event.h };
    for (;;) {
        const DWORD which = WaitForMultipleObjects(in.pending ? 2 : 1, events, FALSE, 100);
        // Rift can reset USB on startup. Preserve the helper and its room anchor
        // while Windows re-enumerates the same headset, without writing to it.
        if (!in.pending && which == WAIT_TIMEOUT && native.running()) {
            Handle next(OpenHeadset(L"mi_00", GENERIC_READ | GENERIC_WRITE, 0));
            if (next.ok()) {
                BYTE info[64] = {0x1E};
                if (HidD_GetFeature(next.h,info,sizeof(info)) &&
                    serial_ == std::string((char*)info+3,strnlen((char*)info+3,21))) {
                    Handle stream(OpenHeadset(L"mi_00", GENERIC_READ, FILE_FLAG_OVERLAPPED));
                    if (stream.ok()) {
                        std::swap(head.h,next.h);
                        std::swap(reports.h,stream.h);
                        in.h=reports.h;
                        HidD_SetNumInputBuffers(in.h,256);
                        if (in.Ask()) note("cv1: Meta USB reset complete\n");
                    }
                }
            }
        }
        if (which == WAIT_OBJECT_0) { native.close(); alone.lock(); follow(false); power(0, kScreens | kSound); return; }
        const ULONGLONG now = GetTickCount64();
        if (which == WAIT_OBJECT_0 + 1) {
            DWORD got = 0;
            if (!in.Take(got)) { if(native.running()) continue; return; }
            if (got >= 48 && in.report[0] == 0x0B) {
                heard = now;
                slow = in.report[3] > 4 ? slow + 1 : 0;   // samples since the last report: another program turned it down
                proximity_ = in.report[44] | in.report[45] << 8;
                const float mm = (float)slider.Take(in.report[46] | in.report[47] << 8);
                if (mm == 0 || slider_ == 0 || std::fabs(mm - slider_) > 0.35f) slider_ = mm;   // steps as Meta has them
                turning.Take(in.report);
                worn_ = wearing.Take(proximity_, turning.speed(), 0.001 * in.report[3]);
                if (lit) tracker_.Report(in.report, turning);
                if (++since >= 3) {
                    since = 0;
                    { const std::lock_guard<std::mutex> hold(facing_lock_); facing_ = { turning.now(), turning.speed(), turning.ready() }; }
                    if (on_turn) on_turn();
                }
            }
            if (!in.Ask() && !native.running()) return;
        }
        if(now>=poll){
            poll=now+250;
            wanted=use_sensors_ && NativeCV1::selected(preference);
            if(!wanted)failed=false;
        }
        if(native.running()){
            if(!stopping && (!wanted || !native.update())){
                failed=wanted;stopping=true;stopAt=now;
                native.requestStop();
                note("cv1: releasing Meta sensors\n");
            }
            if(native.ready() && !reported){reported=true;note("cv1: Meta headset aligned\n");}
            if(stopping && (native.exited() || now-stopAt>8000)){
                native.close();
                if(!in.pending)return;
                stopping=reported=false;
                alone.lock();awake();quick();power(kScreens|kSound,0);
                follow(use_sensors_);alone.unlock();
                woke=heard=switched=GetTickCount64();
                note(failed?"cv1: Meta unavailable, restored Redone\n":"cv1: returned sensors to Redone\n");
            }
            continue;
        }
        // A controller that is on but never told its name would stay unknown while Meta has the radio, so it gets a moment for it.
        const auto unnamed=[&]{ if(state_)for(const auto& t:state_->touch)if(t.state==CV1_TOUCH_AWAKE && !t.serial[0])return true; return false; };
        if(wanted && !failed && lit && now-start>3500 && (now-start>12000 || !unnamed()) && alone.try_lock()){
            const auto anchor=tracker_.now();
            if(anchor.known && anchor.unseen<.1){
                NativeCV1::owns=true;
                follow(false);
                tracker_.Stop();
                tracker_.InvalidateTouchPoses();
                note("cv1: cameras released for Meta\n");
                if(!native.start(helper,rift,anchor)){
                    NativeCV1::owns=false;failed=true;
                    follow(true);
                    note("cv1: could not start Meta helper\n");
                }
                switched=heard=GetTickCount64();
            }
            alone.unlock();
            if(!lit)continue;
        }
        // Waiting while a controller is being told something would make the view lag, so it is tried again instead.
        if (now - woke > 2000 && (alone.try_lock() || (now - woke > 7000 && (alone.lock(), true)))) {
            const bool ok = awake();
            alone.unlock();
            if (!ok) return;
            woke = now;
        }
        if (slow >= 5 && now - hurried > 1000 && alone.try_lock()) {
            hurried = now; slow = 0;
            quick();
            alone.unlock();
        }
        if (use_sensors_ != lit && now - switched > 3000 && alone.try_lock()) {
            switched = now;
            follow(use_sensors_);
            alone.unlock();
            if (!lit) tracker_.Stop();
            heard = GetTickCount64();
            continue;   // that took a moment, so "now" is over
        }
        if (now - heard > 3000) return;   // went quiet: start over
        if (now - start > kScreenStart) ready_ = true;
        if (now - searched > 500 && !sound_.both()) {   // Windows needs about 2 s for it, more the first time
            searched = now;
            const SoundIds found = FindSound();
            const std::lock_guard<std::mutex> hold(sound_lock_);
            sound_ = found;
        }
        if (now - told > 50) { Tell(); told = now; }
    }
}
