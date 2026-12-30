// sound.h - finds the headset's headphones and microphone among Windows' sound devices.
#pragma once
#include <string>

struct SoundIds {
    std::string headphones, mic;   // Windows' names for them; empty if not there (yet)
    bool both() const { return !headphones.empty() && !mic.empty(); }
};
SoundIds FindSound();
