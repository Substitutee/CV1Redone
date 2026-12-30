// touch_body.h - what the factory measured on a Touch: where its lights are, where its motion sensor is, and how that one is off.
// All of it is written down in the same way: x right, y up along the ring's axis, z back.
#pragma once
#include "lights.h"
#include <cstdlib>
#include <cstring>
#include <string>

struct TouchBody {
    Model lights;
    V3 imu, push[3], push_off, turn[3], turn_off;

    bool Read(const std::string& text) {
        TouchBody b;
        double v[12];
        for (int i = 0; i < 64 && Get(text, "Point" + std::to_string(i), v, 6); ++i) b.lights.push_back({ { v[0], v[1], v[2] }, Unit(V3{ v[3], v[4], v[5] }), -1 });
        if (b.lights.size() < 6 || !Get(text, "ImuPosition", v, 3)) return false;
        b.imu = { v[0], v[1], v[2] };
        if (!Get(text, "AccCalibration", v, 12)) return false;
        Matrix(v, b.push, b.push_off);
        if (!Get(text, "GyroCalibration", v, 12)) return false;
        Matrix(v, b.turn, b.turn_off);
        *this = b;
        return true;
    }
private:
    static void Matrix(const double* v, V3 m[3], V3& off) {
        for (int i = 0; i < 3; ++i) m[i] = { v[3 * i], v[3 * i + 1], v[3 * i + 2] };
        off = { v[9], v[10], v[11] };
    }
    static bool Get(const std::string& text, const std::string& name, double* out, int n) {
        size_t p = text.find("\"" + name + "\"");
        if (p == std::string::npos || (p = text.find('[', p)) == std::string::npos) return false;
        const char* c = text.c_str() + p + 1;
        for (int i = 0; i < n; ++i) {
            c += std::strspn(c, " \t\r\n,");
            char* end = nullptr;
            out[i] = std::strtod(c, &end);
            if (end == c) return false;
            c = end;
        }
        return true;
    }
};
