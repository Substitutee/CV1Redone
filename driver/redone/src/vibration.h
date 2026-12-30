// vibration.h - what a Touch is told to vibrate, the way Meta's Rift.dll and SteamVR's own Oculus driver do it: on, at one of
// its two frequencies and a strength, and off again. The newest wish replaces the one before. It stops by itself after 2.5 s,
// also when the headset is unplugged. (Its other way, a ring of strengths, gives a kick on some Touches whatever the strength.)
#pragma once
#include <algorithm>
#include <cmath>

class TouchVibration {
public:
    struct Message { unsigned frequency, strength; };
    void Forget() { *this = {}; }

    // Times are in ms, from any clock that keeps running. Strength 0 to 1; 0 stops it. No duration: as short as possible.
    void Shake(float seconds, float frequency, float strength) {
        if (!(strength > 0) || !std::isfinite(seconds) || !std::isfinite(frequency)) { strength_ = 0; fresh_ = false; return; }
        strength_ = std::min(strength, 1.0f);
        frequency_ = frequency > 0 && frequency < 240 ? 160 : 320;   // what it can do
        lasts_ = std::clamp(seconds * 1000.0, kShortest, 10000.0);
        fresh_ = true;
    }

    // The next message, if one is due.
    bool Next(double now, float volume, Message& out) {
        if (fresh_) { until_ = now + lasts_; fresh_ = false; }   // from here, so a wait for the other hand does not make it shorter
        if (now >= until_) strength_ = 0;
        const unsigned value = (unsigned)std::lround(255 * strength_ * std::clamp(volume, 0.0f, 2.0f)) / 2;   // Meta halves it at 100%, 200% uses the full byte
        const bool same = value == told_.strength && (!value || frequency_ == told_.frequency);
        if (same && !(value && now - sent_ > kAgain)) return false;
        out = told_ = { frequency_, value };
        sent_ = now;
        return true;
    }
    void Lost() { told_.strength = ~0u; }   // that message did not get there

private:
    static constexpr double kShortest = 40, kAgain = 1200;   // ms
    Message told_{ 320, 0 };
    unsigned frequency_ = 320;
    float strength_ = 0;
    double lasts_ = 0, until_ = 0, sent_ = 0;
    bool fresh_ = false;
};
