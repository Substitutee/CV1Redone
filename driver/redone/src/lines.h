// lines.h - the new base. Every light that any sensor sees is one line into the room. No sensor ever works out a place by
// itself: all lines of all sensors go into one sum, and with one sensor it is the same sum with fewer lines.
//
// Step 1: where the sensors stand, solved together from moments when they saw the same flash.
// Step 2: where the headset is, for every flash anew. No motion sensor, nothing smoothed.
//   Spots    bright spots of a picture, with their middle.
//   Blinks   follows spots from picture to picture and reads which light of the headset each one is.
//   Place    one thing with lights, from everybody's lines at once.
//   Stand    all sensors and all those moments in one sum.
//   Fix      one flash, all sensors that saw it, one place.
// It uses nothing of the older tracking.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Lines {

struct Vec { double x = 0, y = 0, z = 0; };
inline Vec operator+(Vec a, Vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec operator-(Vec a, Vec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec operator*(Vec a, double k) { return { a.x * k, a.y * k, a.z * k }; }
inline double In(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double Long(Vec a) { return std::sqrt(In(a, a)); }
inline Vec Across(Vec a, Vec b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }

// A turn and then a shift: from a thing to the room, or from a sensor to the room.
struct Spot3 {
    std::array<Vec, 3> row{ Vec{ 1, 0, 0 }, Vec{ 0, 1, 0 }, Vec{ 0, 0, 1 } };
    Vec at;
    Vec Turn(Vec p) const { return { In(row[0], p), In(row[1], p), In(row[2], p) }; }
    Vec Unturn(Vec p) const { return row[0] * p.x + row[1] * p.y + row[2] * p.z; }
    Vec Out(Vec p) const { return Turn(p) + at; }        // from it to the room
    Vec Into(Vec p) const { return Unturn(p - at); }     // from the room to it
};
inline std::array<Vec, 3> Around(Vec w) {   // turned by |w| radians around w
    const double a = Long(w), s = a < 1e-9 ? 1 : std::sin(a) / a, c = a < 1e-9 ? 0.5 : (1 - std::cos(a)) / (a * a);
    return { Vec{ 1 - c * (w.y * w.y + w.z * w.z), c * w.x * w.y - s * w.z, c * w.x * w.z + s * w.y },
             Vec{ c * w.x * w.y + s * w.z, 1 - c * (w.x * w.x + w.z * w.z), c * w.y * w.z - s * w.x },
             Vec{ c * w.x * w.z - s * w.y, c * w.y * w.z + s * w.x, 1 - c * (w.x * w.x + w.y * w.y) } };
}
inline Spot3 Moved(const Spot3& s, const double* d) {   // turned in the room by d[0..2], shifted by d[3..5]
    const auto r = Around({ d[0], d[1], d[2] });
    const Vec c[3] = { s.Turn({ 1, 0, 0 }), s.Turn({ 0, 1, 0 }), s.Turn({ 0, 0, 1 }) };
    Spot3 o;
    for (int i = 0; i < 3; ++i) o.row[i] = { In(r[i], c[0]), In(r[i], c[1]), In(r[i], c[2]) };
    o.at = s.at + Vec{ d[3], d[4], d[5] };
    return o;
}

struct Dot { double x = 0, y = 0; };
// How the glass of a sensor bends light: by the factory's numbers.
struct Glass {
    double f = 0, cx = 0, cy = 0, k[4]{};
    Dot See(Vec p) const {
        const double side = std::hypot(p.x, p.y), a = std::atan2(side, p.z), b = a * a;
        const double out = side < 1e-12 ? f : f * a * (1 + b * (k[0] + b * (k[1] + b * (k[2] + b * k[3])))) / side;
        return { cx + out * p.x, cy + out * p.y };
    }
    Vec Line(Dot d) const {   // the other way: by halving, it only ever grows
        const double x = (d.x - cx) / f, y = (d.y - cy) / f, distant = std::hypot(x, y);
        if (distant < 1e-12) return { 0, 0, 1 };
        double low = 0, high = 1.6;
        for (int i = 0; i < 45; ++i) { const double a = (low + high) / 2, b = a * a; (a * (1 + b * (k[0] + b * (k[1] + b * (k[2] + b * k[3])))) < distant ? low : high) = a; }
        return { std::sin(low) * x / distant, std::sin(low) * y / distant, std::cos(low) };
    }
};
struct Lamp { Vec at, facing; int code = -1; };   // code: ten flashes, bright or dim. bit 0 is step 0

// ---- Spots ----
// A light close by is overexposed and its glow melts into its neighbours'. So the bar is raised bit by bit: whatever falls
// apart into several peaks are several lights. The middle is taken from the upper half of each peak alone.
struct Bright { double x = 0, y = 0, light = 0; int size = 0; };
class Finder {
public:
    std::vector<Bright> Look(const uint8_t* raw, int wide, int high, int bar) {
        wide_ = wide; high_ = high;
        // Next to very bright pixels this camera sometimes says black where it should say white. Those holes are filled.
        whole_.assign(raw, raw + (size_t)wide * high);
        for (uint8_t& v : whole_) v = v < 24 ? 0 : v;   // only noise
        for (int round = 0; round < 2; ++round) for (int y = 1; y + 1 < high; ++y) for (int x = 1, i = y * wide + 1; x + 1 < wide; ++x, ++i) {
            if (whole_[i - 1] < 120 && whole_[i + 1] < 120) continue;
            int n = 0, sum = 0;
            for (int q : { i - 1, i + 1, i - wide, i + wide, i - wide - 1, i - wide + 1, i + wide - 1, i + wide + 1 }) if (whole_[q] > whole_[i] + 60) { ++n; sum += whole_[q]; }
            if (n >= 5) whole_[i] = (uint8_t)(sum / (double)n);
        }
        const uint8_t* gray = gray_ = whole_.data();
        mark_.assign((size_t)wide * high, 0);
        out_.clear();
        for (int i = 0; i < wide * high; ++i) if (gray[i] >= bar && mark_[i] < bar) Split(Patch(i, bar), bar);
        return out_;
    }
private:
    std::vector<int> Patch(int from, int bar) {   // all that hangs together above the bar. mark: the highest bar it was looked at with
        std::vector<int> all{ from };
        mark_[from] = (uint8_t)bar;
        for (size_t k = 0; k < all.size() && all.size() < 6000; ++k) {
            const int x = all[k] % wide_, y = all[k] / wide_;
            for (int b = std::max(0, y - 1); b <= std::min(high_ - 1, y + 1); ++b) for (int a = std::max(0, x - 1); a <= std::min(wide_ - 1, x + 1); ++a)
                if (const int n = b * wide_ + a; gray_[n] >= bar && mark_[n] < bar) { mark_[n] = (uint8_t)bar; all.push_back(n); }
        }
        return all;
    }
    void Split(const std::vector<int>& patch, int bar) {
        if (patch.size() < 2 || patch.size() >= 6000) return;
        int peak = 0;
        for (int i : patch) peak = std::max(peak, (int)gray_[i]);
        for (int higher = bar + 12; higher <= std::min(peak - 8, 250); higher += 12) {
            std::vector<std::vector<int>> parts;
            for (int i : patch) if (gray_[i] >= higher && mark_[i] < higher) if (auto q = Patch(i, higher); q.size() >= 3) parts.push_back(std::move(q));
            if (parts.size() > 1) { for (const auto& q : parts) Split(q, higher); return; }
        }
        if (Round(patch)) return;
        Bright b;
        const int half = std::max(bar, peak / 2);
        double sum = 0;
        int left = wide_, right = 0, top = high_, low = 0;
        for (int i : patch) if (gray_[i] >= half) {
            const int x = i % wide_, y = i / wide_;
            const double w = gray_[i] - half * 0.7;
            b.x += w * x; b.y += w * y; sum += w; ++b.size;
            left = std::min(left, x); right = std::max(right, x); top = std::min(top, y); low = std::max(low, y);
        }
        if (b.size > 400 || std::max(right - left, low - top) > 30) return;
        b.x /= sum; b.y /= sum;
        // How bright: always the same round window, so that it does not hang on where the bar was.
        const int cx = (int)std::lround(b.x), cy = (int)std::lround(b.y);
        for (int y = std::max(0, cy - 5); y <= std::min(high_ - 1, cy + 5); ++y) for (int x = std::max(0, cx - 5); x <= std::min(wide_ - 1, cx + 5); ++x)
            if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= 27) b.light += gray_[(size_t)y * wide_ + x];
        out_.push_back(b);
    }
    // A white patch: several overexposed lights in one. Each is round, so their middles are where a round window holds most.
    bool Round(const std::vector<int>& patch) {
        int white = 0;
        for (int i : patch) white += gray_[i] >= 235;
        if (white < 250) return false;
        struct Top { double sum; int x, y; };
        std::vector<Top> tops;
        for (int i : patch) if (gray_[i] >= 200) {
            const int cx = i % wide_, cy = i / wide_;
            if (cx < 6 || cy < 6 || cx >= wide_ - 6 || cy >= high_ - 6) continue;
            double sum = 0;
            for (int y = -5; y <= 5; ++y) for (int x = -5; x <= 5; ++x) if (x * x + y * y <= 27) { const double v = gray_[i + y * wide_ + x]; sum += v * v; }
            tops.push_back({ sum, cx, cy });
        }
        std::sort(tops.begin(), tops.end(), [](const Top& a, const Top& b) { return a.sum > b.sum; });
        std::vector<Bright> found;
        for (const Top& t : tops) {
            bool fresh = true;
            for (const Bright& b : found) fresh = fresh && std::hypot(b.x - t.x, b.y - t.y) > 8;
            if (!fresh || t.sum < tops[0].sum * 0.5) continue;
            Bright b{ (double)t.x, (double)t.y };
            for (int go = 0; go < 6; ++go) {   // to the middle of what is in the window
                double x = 0, y = 0, n = 0;
                for (int j = (int)b.y - 6; j <= (int)b.y + 7; ++j) for (int i = (int)b.x - 6; i <= (int)b.x + 7; ++i) {
                    if (i < 0 || j < 0 || i >= wide_ || j >= high_ || std::hypot(i - b.x, j - b.y) > 6) continue;
                    const double v = gray_[(size_t)j * wide_ + i], w = v * v; x += w * i; y += w * j; n += w;
                }
                b.x = x / n; b.y = y / n; b.light = n / 255; b.size = 60;
            }
            for (const Bright& o : found) fresh = fresh && std::hypot(b.x - o.x, b.y - o.y) > 7;
            if (fresh) found.push_back(b);
        }
        for (const Bright& b : found) out_.push_back(b);
        return true;
    }
    const uint8_t* gray_ = nullptr;
    std::vector<uint8_t> whole_;
    int wide_ = 0, high_ = 0;
    std::vector<uint8_t> mark_;
    std::vector<Bright> out_;
};

// ---- Blinks ----
// All the headset's lights share one clock of ten steps, one step per flash. A spot that was followed for ten flashes has
// shown its whole code; which step it is now is what most spots agree on.
class Blinks {
public:
    struct Known { int light; Dot at; };
    std::vector<Known> Look(double t, const std::vector<Bright>& spots, const std::vector<Lamp>& lamps) {
        const int passed = last_ < 0 ? 1 : std::max(1, (int)std::lround((t - last_) / kFlash));
        last_ = t;
        clock_ += passed;
        if (passed > 1) for (Trail& r : trails_) { r.n = 0; }   // a picture is missing: read the codes anew, but keep the names
        struct Near { double off; int trail, spot; };
        std::vector<Near> close;
        for (int i = 0; i < (int)trails_.size(); ++i) for (int j = 0; j < (int)spots.size(); ++j) {
            const Trail& r = trails_[i];
            const double off = std::hypot(spots[j].x - r.x - r.vx * passed, spots[j].y - r.y - r.vy * passed);
            if (off < (r.age > 1 ? 8 : 14) * std::min(passed, 3)) close.push_back({ off, i, j });
        }
        std::sort(close.begin(), close.end(), [](const Near& a, const Near& b) { return a.off < b.off; });
        std::vector<int> whose(spots.size(), -1);
        std::vector<char> gone(trails_.size(), 1);
        for (const Near& n : close) if (gone[n.trail] && whose[n.spot] < 0) { gone[n.trail] = 0; whose[n.spot] = n.trail; }
        std::vector<Trail> now;
        for (size_t j = 0; j < spots.size(); ++j) {
            Trail r = whose[j] >= 0 ? trails_[whose[j]] : Trail{};
            if (r.age) { r.vx = (spots[j].x - r.x) / passed; r.vy = (spots[j].y - r.y) / passed; }
            r.x = spots[j].x; r.y = spots[j].y; ++r.age;
            r.light[clock_ % 10] = spots[j].light; r.n = std::min(10, r.n + 1);
            now.push_back(r);
        }
        trails_ = std::move(now);
        // Each spot's last ten flashes beside every light's code, at every step it could be now. Getting closer or turning
        // away changes the brightness slowly; that is taken out first.
        for (double& v : votes_) v *= 0.97;
        std::vector<std::array<double, 10>> wave(trails_.size());
        std::vector<char> whole(trails_.size());
        auto alike = [](const std::array<double, 10>& w, int code) {
            double on = 0, n = 0, all = 0;
            for (int k = 0; k < 10; ++k) if (code >> k & 1) { on += w[k]; ++n; }
            for (double v : w) all += v * v;
            return n < 1 || n > 9 || all < 1e-9 ? 0 : on / std::sqrt(all * n * (10 - n) / 10);
        };
        for (size_t i = 0; i < trails_.size(); ++i) {
            const Trail& r = trails_[i];
            if (r.n < 10) continue;
            double m = 0, slope = 0, spread = 0;
            std::array<double, 10> w;   // oldest first
            for (int k = 0; k < 10; ++k) { w[k] = std::log(r.light[(clock_ + 1 + k) % 10] + 1); m += w[k] / 10; }
            for (int k = 0; k < 10; ++k) slope += (w[k] - m) * (k - 4.5) / 82.5;
            for (int k = 0; k < 10; ++k) { w[k] -= m + slope / 2 * (k - 4.5); spread += w[k] * w[k]; }
            if (spread < 10 * 0.02 * 0.02) continue;   // it does not blink
            whole[i] = 1;
            for (int k = 0; k < 10; ++k) wave[i][(clock_ + 1 + k) % 10] = w[k];
            for (int shift = 0; shift < 10; ++shift) {
                double top = 0;
                for (const Lamp& l : lamps) top = std::max(top, alike(wave[i], Turned(l.code, 10 - shift)));
                if (top > 0.9) votes_[shift] += (top - 0.9) * 10;
            }
        }
        int best = 0;
        for (int k = 1; k < 10; ++k) if (votes_[k] > votes_[best]) best = k;
        double second = 0;
        for (int k = 0; k < 10; ++k) if (k != best) second = std::max(second, votes_[k]);
        step_ = votes_[best] > 5 && votes_[best] > 1.5 * second ? (int)((clock_ + best) % 10) : -1;
        if (step_ < 0) return {};
        std::vector<int> seen(trails_.size(), -2);   // -1: no light's code, -2: cannot tell yet
        for (size_t i = 0; i < trails_.size(); ++i) if (whole[i]) {
            double top = 0, next = 0;
            for (int l = 0; l < (int)lamps.size(); ++l) { const double a = alike(wave[i], Turned(lamps[l].code, 10 - best)); if (a > top) { next = top; top = a; seen[i] = l; } else next = std::max(next, a); }
            if (top < 0.88 || top - next < 0.08) seen[i] = top < 0.7 ? -1 : -2;
        }
        std::vector<Known> out;
        std::vector<int> count(lamps.size());
        for (size_t i = 0; i < trails_.size(); ++i) {
            if (const int is = seen[i]; is >= -1) { if (is != trails_[i].is) { trails_[i].is = is; trails_[i].sure = is >= 0; } else ++trails_[i].sure; }
            if (trails_[i].is >= 0 && trails_[i].sure >= 2) { out.push_back({ trails_[i].is, { trails_[i].x, trails_[i].y } }); ++count[trails_[i].is]; }
        }
        out.erase(std::remove_if(out.begin(), out.end(), [&](const Known& k) { return count[k.light] > 1; }), out.end());
        return out;
    }
    int step() const { return step_; }
    static constexpr double kFlash = 0.0192;
private:
    struct Trail { double x = 0, y = 0, vx = 0, vy = 0; int age = 0, n = 0, is = -1, sure = 0; std::array<double, 10> light{}; };
    static int Turned(int code, int by) { return (code << by | code >> (10 - by)) & 1023; }
    std::vector<Trail> trails_;
    std::array<double, 10> votes_{};
    double last_ = -1;
    long long clock_ = 0;
    int step_ = -1;
};

// ---- Sums ----
inline bool Even(std::vector<double>& A, int n, std::vector<double>& b, int wide = 1) {   // A x = b, the answer comes in b
    for (int c = 0; c < n; ++c) {
        int p = c;
        for (int r = c + 1; r < n; ++r) if (std::fabs(A[r * n + c]) > std::fabs(A[p * n + c])) p = r;
        if (std::fabs(A[p * n + c]) < 1e-15) return false;
        if (p != c) { for (int k = 0; k < n; ++k) std::swap(A[p * n + k], A[c * n + k]); for (int k = 0; k < wide; ++k) std::swap(b[p * wide + k], b[c * wide + k]); }
        for (int r = 0; r < n; ++r) if (r != c) if (const double m = A[r * n + c] / A[c * n + c]; m != 0) {
            for (int k = c; k < n; ++k) A[r * n + k] -= m * A[c * n + k];
            for (int k = 0; k < wide; ++k) b[r * wide + k] -= m * b[c * wide + k];
        }
    }
    for (int r = 0; r < n; ++r) for (int k = 0; k < wide; ++k) b[r * wide + k] /= A[r * n + r];
    return true;
}

struct Eye { Spot3 stands; Glass glass; };                 // a sensor
struct Seen { int eye; Vec light; Dot dot; };              // this light of the thing was there in this sensor's picture
constexpr double kSoft = 1;                                // pixels: beyond this a light counts less and less
inline double Off(const Eye& e, const Spot3& thing, const Seen& s, double* ex = nullptr, double* ey = nullptr) {
    const Dot d = e.glass.See(e.stands.Into(thing.Out(s.light)));
    if (ex) { *ex = s.dot.x - d.x; *ey = s.dot.y - d.y; }
    return std::hypot(s.dot.x - d.x, s.dot.y - d.y);
}
constexpr double kWrong = 4;                               // pixels: farther off than this it is another light
inline double Cost(double off) { return off < kSoft ? off * off : 2 * kSoft * off - kSoft * kSoft; }

// Where a thing is, from everybody's lines at once. Returns how many pixels its lights are off (half are off by less), or -1.
inline double Place(const std::vector<Eye>& eyes, const std::vector<Seen>& seen, Spot3& thing, bool anew) {
    if (seen.size() < 4) return -1;
    auto total = [&](const Spot3& s) { double c = 0; for (const Seen& o : seen) c += Cost(Off(eyes[o.eye], s, o)); return c; };
    auto settle = [&](Spot3& s, int rounds) {
        double now = total(s), hold = 1e-3;
        for (int i = 0; i < rounds; ++i) {
            std::vector<double> A(36), b(6);
            for (const Seen& o : seen) {
                double x, y, J[2][6];
                const double off = Off(eyes[o.eye], s, o, &x, &y), w = off < kSoft ? 1 : kSoft / off;
                for (int k = 0; k < 6; ++k) { double d[6]{}, x2, y2; d[k] = 1e-6; Off(eyes[o.eye], Moved(s, d), o, &x2, &y2); J[0][k] = (x - x2) * 1e6; J[1][k] = (y - y2) * 1e6; }
                for (int k = 0; k < 6; ++k) { b[k] += w * (J[0][k] * x + J[1][k] * y); for (int m = 0; m < 6; ++m) A[k * 6 + m] += w * (J[0][k] * J[0][m] + J[1][k] * J[1][m]); }
            }
            for (int k = 0; k < 6; ++k) A[k * 7] *= 1 + hold;
            if (!Even(A, 6, b)) return now;
            const Spot3 next = Moved(s, b.data());
            const double then = total(next);
            if (then < now) { const bool done = now - then < 1e-7 * now; s = next; now = then; hold *= 0.2; if (done) break; } else if ((hold *= 8) > 1e6) break;
        }
        return now;
    };
    if (anew) {
        // For any turn the best place follows directly: the point that is nearest to all lines. So only turns are tried.
        double best = 1e300;
        Spot3 found;
        for (int i = 0; i < 64; ++i) {
            Spot3 s;
            const double a = std::acos(1 - 2 * ((i / 4) + 0.5) / 16), b = (i / 4) * 2.39996, c = (i % 4) * 1.5708;
            const double tip[6] = { a * std::cos(b), 0, a * std::sin(b) }, spin[6] = { 0, c, 0 };
            s = Moved(Moved(s, spin), tip);
            std::vector<double> A(9), r(3);
            for (const Seen& o : seen) {
                const Eye& e = eyes[o.eye];
                const Vec d = e.stands.Turn(e.glass.Line(o.dot)), p = e.stands.at - s.Turn(o.light);
                const double v[3] = { d.x, d.y, d.z }, q[3] = { p.x, p.y, p.z };
                for (int k = 0; k < 3; ++k) for (int m = 0; m < 3; ++m) { const double w = (k == m) - v[k] * v[m]; A[k * 3 + m] += w; r[k] += w * q[m]; }
            }
            if (!Even(A, 3, r)) continue;
            s.at = { r[0], r[1], r[2] };
            bool ahead = true;
            for (const Seen& o : seen) ahead = ahead && eyes[o.eye].stands.Into(s.Out(o.light)).z > 0.05;
            if (!ahead) continue;
            settle(s, 10);
            double c0 = 0;   // a light with a wrong name may be off as far as it likes
            for (const Seen& o : seen) { const double off = Off(eyes[o.eye], s, o); c0 += std::min(off * off, kWrong * kWrong); }
            if (c0 < best) { best = c0; found = s; }
        }
        if (best > 1e299) return -1;
        thing = found;
    }
    settle(thing, 25);
    std::vector<double> off;
    for (const Seen& o : seen) { if (eyes[o.eye].stands.Into(thing.Out(o.light)).z < 0.05) return -1; off.push_back(Off(eyes[o.eye], thing, o)); }
    std::nth_element(off.begin(), off.begin() + off.size() / 2, off.end());
    return off[off.size() / 2];
}

// The same, and lights that got a wrong name are found out: they do not fit one solid thing. False if too few are left.
inline bool PlaceSure(const std::vector<Eye>& eyes, std::vector<Seen>& seen, Spot3& thing, bool anew) {
    const size_t all = seen.size();
    if (Place(eyes, seen, thing, anew) < 0) return false;
    for (int round = 0; round < 4; ++round) {
        std::vector<Seen> good;
        const double bar = round < 2 ? 2 * kWrong : kWrong;
        for (const Seen& o : seen) if (Off(eyes[o.eye], thing, o) < bar) good.push_back(o);
        const bool same = good.size() == seen.size();
        if (good.size() < 5 || good.size() * 3 < all * 2) return false;
        seen = std::move(good);
        if (same && round >= 2) break;
        if (Place(eyes, seen, thing, false) < 0) return false;
    }
    return true;
}

// Which spot is which light, now that it is known where the thing is: from all sensors, so one that hardly reads any code
// still gets its names from what the others saw. wide: pixels the whole pattern may be shifted by, if it is not known well yet.
inline void Name(const std::vector<Eye>& eyes, const Spot3& thing, const std::vector<Lamp>& lamps, int eye, const std::vector<Bright>& spots, double gate, double wide, std::vector<Seen>& out) {
    struct Due { int lamp; Dot at; };
    std::vector<Due> due;
    for (int i = 0; i < (int)lamps.size(); ++i) {
        const Vec p = eyes[eye].stands.Into(thing.Out(lamps[i].at)), f = eyes[eye].stands.Unturn(thing.Turn(lamps[i].facing));
        if (p.z > 0.1 && In(p, f) / Long(p) < -0.2) due.push_back({ i, eyes[eye].glass.See(p) });
    }
    Dot shift;
    if (wide > 0) {   // the shift that puts most lights on a spot
        double most = 4;
        for (const Due& d : due) for (const Bright& b : spots) {
            const Dot by{ b.x - d.at.x, b.y - d.at.y };
            if (std::hypot(by.x, by.y) > wide) continue;
            double votes = -std::hypot(by.x, by.y) / wide;
            for (const Due& o : due) { double near_by = 3; for (const Bright& c : spots) near_by = std::min(near_by, std::hypot(c.x - o.at.x - by.x, c.y - o.at.y - by.y)); votes += 1 - near_by / 3; }
            if (votes > most) { most = votes; shift = by; }
        }
        if (most <= 4) return;
    }
    // Only pairs that are each other's nearest, and clearly so.
    for (const Due& d : due) {
        int best = -1;
        double off = gate, next = 1e9;
        for (int j = 0; j < (int)spots.size(); ++j) { const double a = std::hypot(spots[j].x - d.at.x - shift.x, spots[j].y - d.at.y - shift.y); if (a < off) { next = off; off = a; best = j; } else next = std::min(next, a); }
        if (best < 0 || next < 2 * off) continue;
        bool mine = true;
        for (const Due& o : due) mine = mine && (o.lamp == d.lamp || std::hypot(spots[best].x - o.at.x - shift.x, spots[best].y - o.at.y - shift.y) > 2 * off + 1);
        if (mine) out.push_back({ eye, lamps[d.lamp].at, { spots[best].x, spots[best].y } });
    }
}

// Where the sensors stand. Each moment has its own place of the thing, and all of it is one sum. The first sensor stays.
struct Moment { double t = 0; std::vector<Seen> seen; Spot3 thing; };
inline double Stand(std::vector<Eye>& eyes, std::vector<Moment>& moments, int rounds = 40, const std::atomic<bool>* quit = nullptr) {
    const int n = 6 * ((int)eyes.size() - 1);
    auto total = [&](const std::vector<Eye>& e, const std::vector<Moment>& all) { double c = 0; for (const Moment& m : all) for (const Seen& o : m.seen) c += Cost(Off(e[o.eye], m.thing, o)); return c; };
    double now = total(eyes, moments), hold = 1e-3;
    for (int round = 0; round < rounds && !(quit && *quit); ++round) {
        std::vector<double> S(n * n), g(n);
        struct Part { std::vector<double> A, back; };   // what the sensors' answer means for each moment
        std::vector<Part> parts;
        for (const Moment& m : moments) {
            std::vector<double> A(36), B(6 * (n + 1)), C(n * n), c(n);
            for (const Seen& o : m.seen) {
                double x, y, J[2][6], K[2][6]{};
                const double off = Off(eyes[o.eye], m.thing, o, &x, &y), w = off < kSoft ? 1 : kSoft / off;
                for (int k = 0; k < 6; ++k) {
                    double d[6]{}, x2, y2; d[k] = 1e-6;
                    Off(eyes[o.eye], Moved(m.thing, d), o, &x2, &y2); J[0][k] = (x - x2) * 1e6; J[1][k] = (y - y2) * 1e6;
                    if (!o.eye) continue;
                    Eye e = eyes[o.eye]; e.stands = Moved(e.stands, d);
                    Off(e, m.thing, o, &x2, &y2); K[0][k] = (x - x2) * 1e6; K[1][k] = (y - y2) * 1e6;
                }
                const int at = 6 * (o.eye - 1);
                for (int k = 0; k < 6; ++k) {
                    for (int q = 0; q < 6; ++q) A[k * 6 + q] += w * (J[0][k] * J[0][q] + J[1][k] * J[1][q]);
                    B[k * (n + 1) + n] += w * (J[0][k] * x + J[1][k] * y);
                    if (!o.eye) continue;
                    c[at + k] += w * (K[0][k] * x + K[1][k] * y);
                    for (int q = 0; q < 6; ++q) { B[k * (n + 1) + at + q] += w * (J[0][k] * K[0][q] + J[1][k] * K[1][q]); C[(at + k) * n + at + q] += w * (K[0][k] * K[0][q] + K[1][k] * K[1][q]); }
                }
            }
            for (int k = 0; k < 6; ++k) A[k * 7] *= 1 + hold;
            std::vector<double> back = B;
            if (!Even(A, 6, back, n + 1)) back.assign(back.size(), 0);
            for (int a = 0; a < n; ++a) {
                g[a] += c[a];
                for (int k = 0; k < 6; ++k) g[a] -= B[k * (n + 1) + a] * back[k * (n + 1) + n];
                for (int b = 0; b < n; ++b) { S[a * n + b] += C[a * n + b]; for (int k = 0; k < 6; ++k) S[a * n + b] -= B[k * (n + 1) + a] * back[k * (n + 1) + b]; }
            }
            parts.push_back({ {}, back });
        }
        for (int k = 0; k < n; ++k) S[k * (n + 1)] = S[k * (n + 1)] * (1 + hold) + 1e-9;   // one that saw nothing stays where it is
        if (!Even(S, n, g)) break;
        std::vector<Eye> e = eyes;
        std::vector<Moment> all = moments;
        for (size_t i = 1; i < e.size(); ++i) e[i].stands = Moved(e[i].stands, &g[6 * (i - 1)]);
        for (size_t i = 0; i < all.size(); ++i) {
            double d[6];
            for (int k = 0; k < 6; ++k) { d[k] = parts[i].back[k * (n + 1) + n]; for (int a = 0; a < n; ++a) d[k] -= parts[i].back[k * (n + 1) + a] * g[a]; }
            all[i].thing = Moved(all[i].thing, d);
        }
        const double then = total(e, all);
        if (then < now) { const bool done = now - then < 1e-7 * now; eyes = e; moments = all; now = then; hold *= 0.2; if (done) break; } else if ((hold *= 8) > 1e6) break;
    }
    size_t lights = 0;
    for (const Moment& m : moments) lights += m.seen.size();
    return std::sqrt(now / std::max<size_t>(1, lights));
}

// ---- Step 2 ----
struct Flash { double t = 0; std::vector<std::vector<Bright>> spots; std::vector<Seen> named; };   // per sensor; named: by their blinking
struct Fixed {
    Spot3 thing;
    std::vector<Seen> seen;      // the lines it stands on
    std::vector<int> lights;     // how many of each sensor
    double off = 0;              // pixels: half the lights are off by less
    double unsure = 0;           // metres, for one pixel of error in every light: what these lines can tell at best
};
// hint: about where it was at the last flash, or nullptr. It only helps to name the lights; the answer comes from this flash's lines alone.
inline bool Fix(const std::vector<Eye>& eyes, const std::vector<Lamp>& lamps, const Flash& flash, const Spot3* hint, Fixed& out) {
    auto name = [&](const Spot3& from, double wide) {
        std::vector<Seen> all;
        for (int e = 0; e < (int)eyes.size(); ++e) Name(eyes, from, lamps, e, flash.spots[e], 4, wide, all);
        return all;
    };
    auto settle = [&](Spot3 from, double wide) {
        for (int go = 0; go < 4; ++go) {
            out.seen = name(from, go ? 0 : wide);
            if (out.seen.size() < 6 || !PlaceSure(eyes, out.seen, from, false)) return false;
        }
        out.thing = from;
        return true;
    };
    // The blinking has the last word: if it says otherwise, the names were one light too far.
    auto agrees = [&] {
        int yes = 0, no = 0;
        for (const Seen& a : flash.named) for (const Seen& b : out.seen) if (a.eye == b.eye && a.dot.x == b.dot.x && a.dot.y == b.dot.y) ++(Long(a.light - b.light) < 1e-6 ? yes : no);
        return no <= 1 || yes > 2 * no;
    };
    bool good = hint && settle(*hint, 30) && agrees();
    if (!good) {
        std::vector<Seen> sure = flash.named;
        Spot3 p;
        good = PlaceSure(eyes, sure, p, true) && settle(p, 30) && agrees();
    }
    if (!good) return false;
    out.lights.assign(eyes.size(), 0);
    std::vector<double> A(36), B(36), off;
    for (const Seen& o : out.seen) {
        ++out.lights[o.eye];
        double x, y, J[2][6];
        off.push_back(Off(eyes[o.eye], out.thing, o, &x, &y));
        for (int k = 0; k < 6; ++k) { double d[6]{}, x2, y2; d[k] = 1e-6; Off(eyes[o.eye], Moved(out.thing, d), o, &x2, &y2); J[0][k] = (x - x2) * 1e6; J[1][k] = (y - y2) * 1e6; }
        for (int k = 0; k < 6; ++k) for (int m = 0; m < 6; ++m) A[k * 6 + m] += J[0][k] * J[0][m] + J[1][k] * J[1][m];
    }
    for (int k = 0; k < 6; ++k) B[k * 7] = 1;
    if (!Even(A, 6, B, 6)) return false;
    out.unsure = std::sqrt(B[21] + B[28] + B[35]);
    std::nth_element(off.begin(), off.begin() + off.size() / 2, off.end());
    out.off = off[off.size() / 2];
    return true;
}

}  // namespace Lines
