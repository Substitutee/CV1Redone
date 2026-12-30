// sensor_cam.h - live picture from a Rift CV1 sensor through Meta's own driver.
// Everything that talks to the sensor runs on one worker thread, so the interface never waits.
#pragma once
#include <windows.h>
#include "../../driver/redone/src/sensortrackingcheck.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct SensorInfo {
    std::wstring path;   // what Windows opens
    std::string name;    // what the list shows
    std::string serial;  // empty if Windows does not know it
};

// Numbered names with the serial number. Each sensor keeps its number (remembered in sensors.cfg).
std::vector<SensorInfo> DescribeSensors(const std::vector<std::wstring>& paths);

// Works out where the sensors are, with all of them at once. Nobody else may have a sensor open meanwhile.
namespace Recalibration {
void Start();
void Stop(bool wait);   // always with wait before the program ends
RoomState Read();       // cheap
}

class SensorCam {
public:
    static constexpr int kWidth = 1280, kHeight = 960;
    enum class State { Off, Starting, Running, Failed };

    ~SensorCam() { Shutdown(); }
    void Use(const std::wstring& path);   // empty = let go of the sensor and switch its camera off
    void Shutdown();                      // same, and waits until it is done
    State state() const { return state_; }
    std::string error();                  // why it failed; it keeps trying while the sensor is in use
    bool TakeFrame(std::vector<unsigned char>& rgba);   // true if a new picture was swapped in
    void Track(bool on) { track_ = on; }                // recognise the headset and Touch in the picture
    std::vector<StcFound> found();                      // what was recognised in the latest picture
    std::string track_note();                           // why nothing can be recognised, or empty

private:
    void Run();
    void Session(const std::wstring& path);
    bool Wanted(const std::wstring& path);
    std::thread thread_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::wstring wanted_;
    bool quit_ = false, fresh_ = false;
    std::vector<unsigned char> latest_;
    std::string error_, track_note_;
    std::vector<StcFound> found_;
    std::atomic<bool> track_{ false };
    std::atomic<State> state_{ State::Off };
};
