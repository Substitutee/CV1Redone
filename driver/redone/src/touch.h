// touch.h - both Touch controllers, for SteamVR: what is pressed on them, where they are, their batteries, vibration,
// and turning them off.
#pragma once
#include "headset.h"
#include "touch_input.h"
#include "vibration.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct TouchNow {
    unsigned receiver = 0;
    bool canPowerOff = false;
    int state = CV1_TOUCH_OFF;      // CV1_TOUCH_...
    int mv = 0;                     // battery, 0: not known
    std::string serial;             // empty: not known yet
    unsigned long long moved = 0;   // GetTickCount64 of when it was last in somebody's hand
};

class TouchLink {
public:
    explicit TouchLink(HeadsetLink& headset) : headset_(headset) {}
    ~TouchLink() { Stop(false); }
    std::function<void(int touch)> on_input;   // something was pressed or let go; from a thread of its own; set it before Start
    std::function<void(int touch)> on_move;    // it has moved, a few hundred times a second; the same thread
    Tracker::Where where(int touch) const { return headset_.tracker().hand(touch); }
    void Start();
    void Stop(bool turn_off);       // turn_off: the controllers too
    TouchNow now(int touch) const { const std::lock_guard<std::mutex> hold(lock_); return now_[touch]; }
    TouchInput input(int touch) const { const std::lock_guard<std::mutex> hold(lock_); return input_[touch]; }
    void TurnOff(int touch);
    void Vibrate(int touch, float seconds, float frequency, float strength);   // see vibration.h
    std::atomic<float> volume{ 1.0f };   // vibration gain, 0 to 2
private:
    friend struct ReceiverSession;
    void Hear();                    // what they send
    void Talk();                    // what they are asked and told, which can take a moment
    bool Listen();
    bool Speak();
    HeadsetLink& headset_;
    std::thread hear_, talk_;
    void *quit_ = nullptr, *deaf_ = nullptr, *shake_ = nullptr;   // talking ends first: turning off needs to hear whether it worked
    std::atomic<bool> turn_off_[2]{}, held_off_[2]{}, all_off_{ false };
    mutable std::mutex lock_;       // for the rest
    TouchNow now_[kTrackedTouches];
    TouchInput input_[kTrackedTouches];
    TouchScale scale_[2];
    TouchVibration vibration_[2];
    struct Word { unsigned long long at; bool restarted; };
    std::vector<Word> words_[2];   // for the other thread
};
