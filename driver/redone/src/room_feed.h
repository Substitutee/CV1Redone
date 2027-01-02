#pragma once
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

// One pending frame shared inside the SteamVR DLL. The sensor never waits for the viewer.
namespace RoomFeed {
using Calibration = std::array<double, 7>;
struct Picture {
    unsigned char gray[1280 * 960];
    Calibration lens;
    double time;
};
inline std::atomic<bool> streaming{false};
inline std::mutex gate;
inline std::string source;
inline Picture* pending = nullptr;
inline double last = -1;

template<class Lens> inline void Offer(const std::string& serial, const unsigned char* gray, double now, const Lens& lens) {
    if (!streaming.load(std::memory_order_relaxed)) return;
    std::unique_lock<std::mutex> lock(gate, std::try_to_lock);
    if (!lock || !pending || serial != source || now - last < 0.032) return;
    std::memcpy(pending->gray, gray, sizeof(pending->gray));
    pending->lens = { lens.f, lens.cx, lens.cy, lens.k[0], lens.k[1], lens.k[2], lens.k[3] };
    pending->time = last = now;
}
}
