// imu.h - the motion sensor in the headset: its gyro says how it turns, gravity says which way is up.
// The layout of the reports and the calibration are as Meta's Rift.dll reads them.
#pragma once
#include "vec.h"
#include <algorithm>
#include <cstdint>
#include <cstring>

struct Quat { double w = 1, x = 0, y = 0, z = 0; };
inline Quat operator*(Quat a, Quat b) {
    return { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w };
}
inline V3 Turned(Quat q, V3 v) {
    const V3 u{ q.x, q.y, q.z }, t = Cross(u, v) * 2;
    return v + t * q.w + Cross(u, t);
}
// A turn of |v| radians around v.
inline Quat Around(V3 v) {
    const double a = Len(v), s = a < 1e-9 ? 0.5 : std::sin(a / 2) / a;
    return { std::cos(a / 2), v.x * s, v.y * s, v.z * s };
}
inline Quat Unit(Quat q) {
    const double l = 1 / std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return { q.w * l, q.x * l, q.y * l, q.z * l };
}

// Three numbers of 21 bits each, in 8 bytes.
inline V3 Packed(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = v << 8 | p[i];
    auto one = [&](int shift) { const int n = (int)(v >> shift & 0x1FFFFF); return (double)(n & 0x100000 ? n - 0x200000 : n); };
    return { one(43), one(22), one(1) };
}

// What the factory measured on this very headset: feature report 3, 69 bytes.
struct ImuCalibration {
    V3 push_off, turn_off, push[3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }, turn[3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    void Read(const uint8_t* r) {
        push_off = Packed(r + 3) * 1e-4;
        turn_off = Packed(r + 11) * 1e-4;
        for (int i = 0; i < 3; ++i) {
            push[i] = push[i] + Packed(r + 19 + 8 * i) * (1.0 / 0xFFFFF);
            turn[i] = turn[i] + Packed(r + 43 + 8 * i) * (1.0 / 0xFFFFF);
        }
    }
    static V3 Apply(const V3 m[3], V3 v) { return { Dot(m[0], v), Dot(m[1], v), Dot(m[2], v) }; }
};

// Follows how the headset is turned. x is right, y up, z back.
class Turning {
public:
    ImuCalibration factory;
    bool hand = false;     // held in a hand that swings, see Swing
    Quat now() const { return q_; }
    V3 speed() const { return speed_; }   // radians a second, as the headset sees it
    V3 drift() const { return drift_; }
    bool ready() const { return seconds_ > 0.5 || (known_ && !hand); }   // a gap does not make a headset forget where it points
    double since() const { return seconds_; }   // how long it has been going on without a gap
    // Something else knows better: the pictures.
    void Be(Quat q, V3 drift) { q_ = q; drift_ = drift; }

    // One input report 0x0B: one or two samples, a thousandth of a second each, the older one first.
    void Take(const uint8_t* r) {
        uint32_t t;
        std::memcpy(&t, r + 8, 4);
        const int n = r[3] > 1 ? 2 : r[3];
        for (int i = 0; i < n; ++i) {
            const uint8_t* s = r + 12 + 16 * i;
            const V3 push = ImuCalibration::Apply(factory.push, Packed(s) * 1e-4 - factory.push_off);
            const V3 turn = ImuCalibration::Apply(factory.turn, Packed(s + 8) * 1e-4 - factory.turn_off);
            Sample(t - 1000u * (uint32_t)(n - 1 - i), push, turn);
        }
    }
    void Sample(uint32_t micros, V3 push, V3 turn) {
        const double dt = started_ ? (int32_t)(micros - last_) * 1e-6 : 0;
        if (started_ && dt <= 0) return;   // seen already
        last_ = micros;
        const V3 before = speed_;
        speed_ = turn - drift_;
        if (!started_ || dt > 0.5) {   // the first one, or a long gap: take "up" from gravity, keep looking the same way
            started_ = true;
            seconds_ = 0;
            sum_ = {}; count_ = blocks_ = 0;
            Level(push, 1);
            return;
        }
        seconds_ += dt;
        known_ = known_ || seconds_ > 0.5;
        q_ = Unit(q_ * Around((before + speed_) * (dt / 2)));
        // Gravity slowly takes out leaning errors. Moving about disturbs it, so only while the pull is about 1 g.
        const double off = std::fabs(Len(push) - 9.81);
        if (hand) Swing(push, dt);
        else if (off < 0.8) Level(push, std::min(1.0, dt * (seconds_ < 0.5 ? 8.0 : 0.25) * (1 - off / 0.8)));
        LearnDrift(turn);
    }

private:
    bool known_ = false;
    // A hand that swings is hardly ever pulled by gravity alone, so a pull counts for less the further it is from 1 g. At
    // first, when "up" may be all wrong, every pull counts: a hand always comes back, so over a swing or two the rest evens out.
    void Swing(V3 push, double dt) {
        const double far_off = (Len(push) - 9.80665) / 2, rate = std::max(0.5 / (1 + far_off * far_off), 3 / (1 + seconds_) - 0.4);
        V3 v = Turned(q_, push) * (1 / 9.80665);
        if (const double l = Len(v); l > 4) v = v * (4 / l);
        V3 axis = Cross(v, { 0, 1, 0 });
        if (v.y < 0 && Len(axis) < 0.3) axis = axis + V3{ 0.3, 0, 0 };   // upside down
        q_ = Unit(Around(axis * (rate * dt)) * q_);
    }
    void Level(V3 push, double share) {
        const V3 up = Unit(Turned(q_, push)), axis = Cross(up, { 0, 1, 0 });
        const double s = Len(axis), angle = std::atan2(s, up.y);
        if (s > 1e-9) q_ = Unit(Around(axis * (angle * share / s)) * q_);
        else if (up.y < 0) q_ = Unit(Around({ 3.141592653589793 * share, 0, 0 }) * q_);
    }
    // A gyro never says exactly zero, and how far off it is changes as the headset warms up. When the headset
    // lies still, what is left is that error. The rule for "still" is Meta's: averages of 20 samples that hardly
    // differ for 4 seconds; then their mean is the error, over the last 6 seconds at most.
    void LearnDrift(V3 turn) {
        sum_ = sum_ + turn;
        if (++count_ < 20) return;
        const V3 now = sum_ * (1.0 / count_);
        sum_ = {}; count_ = 0;
        quiet_[blocks_++ % kBlocks] = now;
        const int n = std::min(blocks_, kBlocks);
        V3 mean, spread;
        for (int i = 0; i < n; ++i) mean = mean + quiet_[i];
        mean = mean * (1.0 / n);
        for (int i = 0; i < n; ++i) { const V3 d = quiet_[i] - mean; spread = spread + V3{ d.x * d.x, d.y * d.y, d.z * d.z }; }
        const double most = 1.6e-5 * std::max(1, n - 1);
        const V3 d = now - mean;
        if (spread.x > most || spread.y > most || spread.z > most || Dot(d, d) > 48 * 1.6e-5) { blocks_ = 0; return; }
        if (n >= 200 && Len(mean) < 0.03) drift_ = mean;   // more than that is a slow, even turn, not an error
    }
    static constexpr int kBlocks = 300;
    V3 quiet_[kBlocks];
    Quat q_;
    V3 speed_, drift_, sum_;
    double seconds_ = 0;
    int count_ = 0, blocks_ = 0;
    uint32_t last_ = 0;
    bool started_ = false;
};

// The slider that sets the lens distance. Block 4 of the headset's memory says which reading is which distance.
struct LensSlider {
    double low = 0, high = 0, near_mm = 0, far_mm = 0, smooth = -1;
    void Read(const uint8_t* block) {
        uint16_t a, b;
        uint32_t c, d;
        std::memcpy(&a, block + 4, 2); std::memcpy(&b, block + 6, 2); std::memcpy(&c, block + 8, 4); std::memcpy(&d, block + 12, 4);
        if (!block[0] || a == b) return;
        low = a; high = b; near_mm = c * 0.001; far_mm = d * 0.001;
    }
    // In mm; 0 if there is no telling. As Meta does it, any reading counts: a sensor stuck at the end of its range
    // (4095) gives a fixed distance a little past the widest setting.
    double Take(int reading) {
        if (low == high) return 0;
        smooth = smooth < 0 ? reading : smooth + (reading - smooth) * 0.02;
        const double mm = near_mm + (smooth - low) / (high - low) * (far_mm - near_mm);
        return mm > 50 && mm < 80 ? mm : 0;   // Meta's limits
    }
};
