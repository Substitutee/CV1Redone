// touch_input.h - what is pressed on a Touch, from the messages it sends. The layout is the one Meta's Rift.dll reads.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

struct TouchInput {
    bool a = false, b = false, menu = false, stick = false;   // pressed. On the left one a is X and b is Y
    bool on_a = false, on_b = false, on_stick = false, on_trigger = false, on_rest = false;   // a finger is on it
    float trigger = 0, grip = 0;   // 0 to 1
    float x = 0, y = 0;            // -1 to 1, right and up
    bool operator==(const TouchInput& o) const {
        return a == o.a && b == o.b && menu == o.menu && stick == o.stick && on_a == o.on_a && on_b == o.on_b && on_stick == o.on_stick &&
               on_trigger == o.on_trigger && on_rest == o.on_rest && trigger == o.trigger && grip == o.grip && x == o.x && y == o.y;
    }
};

// Every Touch was measured in the factory and carries the result as a text. Until that is read, these are about right.
struct TouchScale {
    int trigger[3] = { 593, 759, 815 }, grip[3] = { 622, 727, 779 };   // pulled, half, let go
    int x[4] = { 227, 515, 539, 794 }, y[4] = { 253, 524, 544, 798 };  // one end, both sides of the middle, other end
    int idle[8]{}, on[8]{};   // what the touch sensors say without and with a finger
    int margin = 10;          // the ends and the middle are never quite where they were measured; Meta takes 10 unless the text says otherwise
    bool known = false;
    std::wstring ends;        // the file with how far this one's stick really gets, see StickEnds

    bool Read(const std::string& text) {
        TouchScale s;
        const bool all = Get(text, "TriggerMinRange", &s.trigger[0]) && Get(text, "TriggerMidRange", &s.trigger[1]) && Get(text, "TriggerMaxRange", &s.trigger[2]) &&
            Get(text, "MiddleMinRange", &s.grip[0]) && Get(text, "MiddleMidRange", &s.grip[1]) && Get(text, "MiddleMaxRange", &s.grip[2]) &&
            Get(text, "JoyXRangeMin", &s.x[0]) && Get(text, "JoyXDeadMin", &s.x[1]) && Get(text, "JoyXDeadMax", &s.x[2]) && Get(text, "JoyXRangeMax", &s.x[3]) &&
            Get(text, "JoyYRangeMin", &s.y[0]) && Get(text, "JoyYDeadMin", &s.y[1]) && Get(text, "JoyYDeadMax", &s.y[2]) && Get(text, "JoyYRangeMax", &s.y[3]) &&
            Get(text, "CapSenseMin", s.idle, 8) && Get(text, "CapSenseTouch", s.on, 8);
        if (int m = 0; Get(text, "DeadzoneMargin", &m) && m >= 0 && m < 50) s.margin = m;
        if (!all || !Rising(s.trigger, 3) || !Rising(s.grip, 3) || !Stick(s.x) || !Stick(s.y)) return false;
        s.known = true;
        *this = s;
        return true;
    }

private:
    static bool Rising(const int* v, int n) { for (int i = 1; i < n; ++i) if (v[i] <= v[i - 1]) return false; return true; }
    static bool Stick(const int* v) { return Rising(v, 4) && v[1] - v[0] > 50 && v[3] - v[2] > 50; }
    static bool Get(const std::string& text, const char* name, int* out, int n = 1) {
        size_t p = text.find("\"" + std::string(name) + "\"");
        if (p == std::string::npos || (p = text.find(':', p)) == std::string::npos) return false;
        const char* c = text.c_str() + p + 1;
        for (int i = 0; i < n; ++i) {
            c += std::strspn(c, " \t\r\n,[");
            char* end = nullptr;
            out[i] = (int)std::strtod(c, &end);
            if (end == c) return false;
            c = end;
        }
        return true;
    }
};

// How far a stick really gets, learned from its full pushes: a used one no longer reaches the ends it had when new. Until it
// was pushed about as far as ever a few times, the factory's end counts. In parts of the way there.
struct StickEnds {
    static constexpr int kEnough = 3;
    static constexpr float kSame = 0.03f;
    float end[4] = { 1, 1, 1, 1 };   // left, right, down, up
    int times[4]{};
    bool fresh = false;              // not saved yet

    float End(int side) const { return times[side] >= kEnough ? end[side] : 1.0f; }
    // t: how far along one axis, -1 to 1; across: along the other. Every message.
    void See(int axis, float t, float across) {
        Push& p = push_[axis];
        const float far_ = std::fabs(t);
        if (far_ < 0.5f) {
            if (p.most > 0) Learn(axis * 2 + (p.up ? 1 : 0), p.most);
            p = {};
            return;
        }
        p.up = t > 0;
        if (std::fabs(across) < 0.25f) p.most = std::max(p.most, std::min(far_, 1.0f));
    }
    bool Load(const std::wstring& file) {
        *this = {};
        std::ifstream f(file.c_str());
        StickEnds s;
        for (int i = 0; i < 4; ++i) if (!(f >> s.end[i] >> s.times[i]) || !(s.end[i] >= 0.75f && s.end[i] <= 1) || s.times[i] < 0) return false;
        *this = s;
        return true;
    }
    void Save(const std::wstring& file) {
        fresh = false;
        std::ofstream f(file.c_str());
        for (int i = 0; i < 4; ++i) f << end[i] << ' ' << std::min(times[i], 1000) << '\n';
    }

private:
    struct Push { float most = 0; bool up = false; } push_[2];
    void Learn(int side, float far_) {
        if (far_ < 0.75f) return;   // no full push
        const int before = times[side];
        const float was = end[side];
        if (!before || far_ > end[side] + kSame) { end[side] = far_; times[side] = before >= kEnough ? before : 1; }
        else if (far_ >= end[side] - kSame) { end[side] = std::max(end[side], far_); ++times[side]; }
        fresh |= times[side] >= kEnough && (before < kEnough || end[side] != was);
    }
};

struct TouchReader {
    TouchScale scale;
    StickEnds ends;
    TouchInput now;
    bool moving = false;      // somebody has it in the hand

    void Use(const TouchScale& s) {
        if (s.known == scale.known && s.ends == scale.ends) return;
        scale = s;
        ends = {};
        if (!scale.ends.empty()) ends.Load(scale.ends);
    }
    // One message: 28 bytes, beginning with which controller it is.
    void Take(const BYTE* m) {
        const BYTE* const p = m + 18;
        static const BYTE none[16]{};
        if (!std::memcmp(m + 1, none, 10)) { Release(); return; }   // asleep. All of it is 0, which would be triggers pulled
        const int turn[3] = { Short(m + 11), Short(m + 13), Short(m + 15) };
        moving = std::abs(turn[0]) + std::abs(turn[1]) + std::abs(turn[2]) > 200;   // 0.2 radians a second; about 35 lying still
        now.a = m[17] & 1; now.b = m[17] & 2; now.menu = m[17] & 4; now.stick = m[17] & 8;
        now.trigger = Pull(p[0] | (p[1] & 3) << 8, scale.trigger);
        now.grip = Pull(p[1] >> 2 | (p[2] & 15) << 6, scale.grip);
        Stick(p[2] >> 4 | (p[3] & 63) << 4, p[3] >> 6 | p[4] << 2);
        // One touch sensor per message, in turn.
        const int value = m[24] | m[25] << 8;
        switch (m[23]) {
        case 1: Finger(now.on_stick, value, 0); break;
        case 2: Finger(now.on_b, value, 1); break;
        case 3: Finger(now.on_trigger, value, 2); break;
        case 4: Finger(now.on_a, value, 3); break;
        case 8: Finger(now.on_rest, value, 7); break;
        }
    }
    void Release() { now = {}; moving = false; }

private:
    static int Short(const BYTE* p) { return (short)(p[0] | p[1] << 8); }
    static float Pull(int v, const int* s) {
        const float t = v < s[1] ? 1.0f - 0.5f * (v - s[0]) / (s[1] - s[0]) : 0.5f - 0.5f * (v - s[1]) / (s[2] - s[1]);
        return t < 0.02f ? 0.0f : std::min(t, 1.0f);   // let go, it rests a hair from its end
    }
    // Where on the way from the middle to an end, -1 to 1. off: how far from the middle still counts as let go, as a part of that.
    static float Along(int v, const int* s, int margin, float& off) {
        const float low = (float)(s[0] + margin), high = (float)(s[3] - margin), middle = (s[1] + s[2]) * 0.5f, loose = (s[2] - s[1]) * 0.5f + margin;
        off = std::max({ off, loose / (middle - low), loose / (high - middle) });
        return v < middle ? std::max(-1.0f, (v - middle) / (middle - low)) : std::min(1.0f, (v - middle) / (high - middle));
    }
    // As Meta does it: a round middle that counts as let go, and full a little before the edge. The ends are this stick's own.
    void Stick(int right, int up) {
        constexpr float kFull = 0.975f;
        float off = 0.05f;
        float x = Along(right, scale.x, scale.margin, off), y = Along(up, scale.y, scale.margin, off);
        if (scale.known) { ends.See(0, x, y); ends.See(1, y, x); }
        x /= ends.End(x > 0 ? 1 : 0);
        y /= ends.End(y > 0 ? 3 : 2);
        const float far_ = std::sqrt(x * x + y * y);
        const float part = far_ <= off ? 0.0f : (std::min(far_ / kFull, 1.0f) - off) / (1 - off) / far_;
        now.x = std::clamp(x * part, -1.0f, 1.0f);
        now.y = std::clamp(y * part, -1.0f, 1.0f);
    }
    void Finger(bool& on, int value, int which) const {
        const int far_ = scale.on[which] - scale.idle[which];
        if (!scale.known || far_ <= 0) return;
        const float t = (float)(value - scale.idle[which]) / far_;
        on = t > (on ? 0.4f : 0.6f);
    }
};
