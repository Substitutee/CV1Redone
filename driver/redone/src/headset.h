// headset.h - keeps the headset, its screens and its sound on for SteamVR, and reads its sensors.
#pragma once
#include "cv1.h"
#include "imu.h"
#include "sound.h"
#include "tracker.h"
#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

// What the running driver tells the app, in shared memory.
constexpr const wchar_t* kDriverMemory = L"Local\\CV1RedoneDriver";
constexpr unsigned kDriverVersion = 8;
struct DriverState {
    unsigned version;
    unsigned long long tick;   // GetTickCount64 of the last sign of life
    int connected, worn, proximity, no_picture;
    float slider;
    struct { int state, mv; char serial[32]; } touch[2];   // CV1_TOUCH_..., battery
    volatile long turn_off[2];   // set by the app
    unsigned long long called;   // GetTickCount64 of when SteamVR last called the driver
};

// Keep the installed driver location independent of writable per-user settings.
std::wstring SteamDriverPath(); // without a trailing slash
std::wstring SettingsPath();
std::wstring SensorsPath();   // where the sensors are, next to it
Cv1Settings LoadSettings();
bool SaveSettings(const Cv1Settings& s);
void UseSettings(const Cv1Settings& s);   // what Cv1Read says about batteries follows them (cv1.cpp)

// The wear sensor is on or off; what covers it does not matter. The headset only sends a number: 3 to 20 with nothing
// there, 110 and up when covered. The gap between the two limits keeps it from flickering.
inline bool Covered(bool was, int reading) { return was ? reading > 50 : reading >= 100; }

// Some games wait until SteamVR says that somebody wears the headset, and never start if the wear sensor is broken and always
// says no. So until that sensor was seen to work, a headset that moves is worn: on a head it never lies quite still.
class Wearing {
public:
    // turning: radians a second, dt: seconds since the last one.
    bool Take(int reading, V3 turning, double dt) {
        covered_ = Covered(covered_, reading);
        works_ = works_ || covered_;
        now_ = now_ + (turning - now_) * std::min(1.0, dt / 0.1);
        usual_ = usual_ + (turning - usual_) * std::min(1.0, dt / 5);   // what a gyro says though it lies still
        still_ = Len(now_ - usual_) > kMoves ? 0 : still_ + dt;
        return works_ ? covered_ : still_ < kStill;
    }
private:
    static constexpr double kMoves = 0.03, kStill = 15;   // lying still stays under 0.01
    V3 now_, usual_;
    double still_ = kStill;
    bool covered_ = false, works_ = false;
};

// Why there is no connection.
enum class Trouble { None, NotPlugged, InUse, Usb, Recovery };

// How the headset is turned.
struct Facing { Quat q; V3 speed; bool known = false; };

class HeadsetLink {
public:
    std::function<void()> on_turn;   // called a few hundred times a second, from the link's own thread; set it before Start
    void Start();
    void Stop();
    bool ready() const { return ready_; }   // connected, and its screens had time to come up
    bool connected() const { return connected_; }
    Trouble trouble() const { return trouble_; }
    const std::atomic<unsigned long long>& lost() const { return lost_; }   // GetTickCount64 of when it last went
    // Keep the real detector running so disabling the override takes effect immediately.
    void AlwaysWorn(bool on) { always_worn_ = on; }
    bool worn() const { return connected_ && (always_worn_ || worn_); }
    Facing facing() const { const std::lock_guard<std::mutex> lock(facing_lock_); return facing_; }
    // Where it is in the room, if the sensors are used and have seen it.
    Tracker::Where where() const { return tracker_.now(); }
    std::vector<Tracker::Eye> sensors() const { return tracker_.sensors(); }
    Tracker& tracker() { return tracker_; }   // for the controllers
    void UseSensors(bool on) { use_sensors_ = on; }   // before Start, or any time later
    std::function<void(const char*)>& log() { return tracker_.log; }   // set it before Start
    std::atomic<bool> no_picture{ false };   // told by SteamVR: HDMI is out
    float slider() const { return slider_; }   // eye distance in mm, 0 if the headset has not said
    SoundIds sound() const { const std::lock_guard<std::mutex> lock(sound_lock_); return sound_; }   // found within a few seconds
    std::string serial() const { return serial_; }   // once connected
    // Hold this while sending the headset anything: several at once can crash it.
    std::mutex& sending() { return sending_; }
    // For the app. AskedOff: it wants this Touch turned off.
    void TellTouch(int touch, int state, int mv, const std::string& serial);
    bool AskedOff(int touch) { return state_ && InterlockedExchange(&state_->turn_off[touch], 0); }
private:
    void Run();
    void Session();
    void Tell();
public:
    void Called() { if (state_) state_->called = GetTickCount64(); }   // SteamVR has it loaded and uses it
private:
    std::thread thread_;
    std::atomic<bool> always_worn_{ false };
    std::atomic<bool> connected_{ false }, worn_{ false }, ready_{ false };
    std::atomic<Trouble> trouble_{ Trouble::None };
    std::atomic<unsigned long long> lost_{ 0 };
    std::string serial_;
    std::mutex sending_;
    SoundIds sound_;
    mutable std::mutex sound_lock_;
    Facing facing_;
    mutable std::mutex facing_lock_;
    std::atomic<float> slider_{ 0 };
    Tracker tracker_;
    std::atomic<bool> use_sensors_{ false };
    int proximity_ = 0;
    void *quit_ = nullptr, *memory_ = nullptr;
    DriverState* state_ = nullptr;
};
