// lens.h - the CV1's screens and lenses. The numbers and the formula are Meta's.
#pragma once
#include <algorithm>

namespace Lens {
constexpr int kWidth = 2160, kHeight = 1200;                  // both eyes together
constexpr float kEyeWidth = 0.05967f, kEyeHeight = 0.0663f;   // m, one eye's half
constexpr float kInner = 0.0270f, kUpper = 0.03115f;          // m, from the lens centre to the nose side and to the top
constexpr float kPerTan = 0.0438f;                            // m on the screen for a tangent of 1 at the centre
// Tangents of the angles at the edges of what each eye sees.
constexpr float kOutTan = 0.964926f, kInTan = 0.715264f, kUpTan = 0.889498f, kDownTan = 1.110925f;

// How much the lens spreads the picture at a distance from its centre (squared, in tangents before the lens).
inline float Spread(float rsq) {
    static const float k[11] = { 1.0f, 1.0313f, 1.0698f, 1.1155f, 1.173f, 1.246f, 1.336f, 1.457f, 1.63f, 1.9f, 2.36f };
    const float s = std::min(10.0f * rsq, 10.0f);
    const int i = (int)s;
    float p0, p1, m0, m1;   // smooth curve through the points
    if (i == 0)       { p0 = k[0];  p1 = k[1];         m0 = k[1] - k[0];           m1 = 0.5f * (k[2] - k[0]); }
    else if (i == 9)  { p0 = k[9];  p1 = k[10];        m0 = 0.5f * (k[10] - k[8]); m1 = k[10] - k[9]; }
    else if (i == 10) { p0 = k[10]; m0 = k[10] - k[9]; p1 = p0 + m0;               m1 = m0; }
    else              { p0 = k[i];  p1 = k[i + 1];     m0 = 0.5f * (k[i + 1] - k[i - 1]); m1 = 0.5f * (k[i + 2] - k[i]); }
    const float t = s - i, o = 1.0f - t;
    return (p0 * (1.0f + 2.0f * t) + m0 * t) * o * o + (p1 * (1.0f + 2.0f * o) - m1 * o) * t * t;
}

// Where in the drawn picture each colour of a screen point comes from. All 0 to 1, from the top left.
struct Colors { float red[2], green[2], blue[2]; };
inline Colors Look(bool right, float u, float v) {
    const float inner = kInner / kEyeWidth, cx = right ? inner : 1.0f - inner;
    const float left = right ? kInTan : kOutTan;
    const float x = (u - cx) * kEyeWidth / kPerTan, y = (v - kUpper / kEyeHeight) * kEyeHeight / kPerTan;
    const float rsq = x * x + y * y, s = Spread(rsq);
    // The lens bends colours differently.
    const float r = s * (1.0f - 0.0075f - 0.005f * rsq), b = s * (1.0f + 0.015f + 0.005f * rsq);
    const float w = 1.0f / (kOutTan + kInTan), h = 1.0f / (kUpTan + kDownTan);
    auto put = [&](float* to, float k) { to[0] = (x * k + left) * w; to[1] = (y * k + kUpTan) * h; };
    Colors c;
    put(c.red, r); put(c.green, s); put(c.blue, b);
    return c;
}
}  // namespace Lens
