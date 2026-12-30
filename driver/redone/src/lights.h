// lights.h - talks to the headset over USB: light positions, blink codes, and switching the lights on.
#pragma once
#include "pose.h"
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

struct Light { V3 pos, facing; int code = -1; };   // code: ten on/off steps, -1 = does not blink
using Model = std::vector<Light>;

// Switches the headset's lights on, blinking their codes. For whoever has the headset to themselves (CV1RedoneHeadset).
struct LightsBefore { unsigned char blink[64]{}; bool known = false; };
bool LightsOn(Model& lights, unsigned char radio[5], LightsBefore& before);
void LightsOff(const LightsBefore& before);

class Lights {
public:
    // talk false: leaves the headset alone and only passes on what it is given. Just one may talk to the headset.
    explicit Lights(bool talk = true) { if (talk) thread_ = std::thread(&Lights::Run, this); }
    ~Lights() { quit_ = true; if (thread_.joinable()) thread_.join(); }
    // New models since the last call? 0 headset, 1 left Touch, 2 right Touch
    bool Take(int kind, Model& m) { std::lock_guard<std::mutex> l(lock_); if (!fresh_[kind]) return false; m = model_[kind]; fresh_[kind] = false; return true; }
    bool Radio(unsigned char id[5]) { std::lock_guard<std::mutex> l(lock_); if (!ready_) return false; std::copy(radio_, radio_ + 5, id); return true; }
    bool recovery() const { return recovery_; }   // the headset restarted into its recovery mode
    void Give(int kind, Model m) { std::lock_guard<std::mutex> l(lock_); model_[kind] = std::move(m); fresh_[kind] = true; }
private:
    void Run();
    bool Session();
    std::mutex lock_;
    Model model_[3];
    bool fresh_[3]{}, ready_ = false;
    unsigned char radio_[5]{};
    std::atomic<bool> quit_{ false }, recovery_{ false };
    std::thread thread_;
};
