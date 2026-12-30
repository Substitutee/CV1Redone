// tether.h - "Tether Disconnected at Headset" for the CV1: SteamVR's own card, or a drawn one if that does not work.
#pragma once
#include <atomic>
#include <thread>

// The headset is gone, but the USB part inside its cable is still there: the cable came out at the headset.
// If it is pulled at the PC, both are gone. Known after a few seconds; has to be asked at least once a second.
// lost: GetTickCount64 of when the headset stopped answering, if known; Windows itself notices later.
bool CableLoose(unsigned long long lost = 0);

// Watches for that, and shows the card above SteamVR's window for as long as it lasts or until dismissed.
class TetherCard {
public:
    ~TetherCard() { if (thread_.joinable()) thread_.detach(); }   // SteamVR is closing
    void Start(const std::atomic<unsigned long long>& lost);   // see CableLoose
    void Stop();
    bool loose() const { return loose_; }
private:
    std::atomic<bool> loose_{ false };
    std::thread thread_;
    void* quit_ = nullptr;
};
