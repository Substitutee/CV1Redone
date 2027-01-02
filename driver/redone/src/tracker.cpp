#include <initguid.h>
#include "tracker.h"
#include "cv1.h"
#include "fusion.h"
#include "sensor.h"
#include "room.h"
#include "settle.h"
#include "sight.h"
#include "tape.h"
#include "room_feed.h"
#include "simple.h"
#include "base.h"
#include "touch_body.h"
#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <shared_mutex>
#include <fstream>

namespace {
constexpr double kFlash = 0.0192;     // seconds between two flashes
constexpr double kLate = 0.019;   // a picture arrives about this long after its flash, until that is learned
constexpr int kAhead = 1;             // the lights are this many steps further in their code than the headset's report says
constexpr double kStray = 5;          // degrees: leaning more than this off gravity is a mix-up
constexpr int kRefused = 12;          // pictures in a row that do not fit: it is somewhere else
constexpr int kSure = 8;              // pictures that fit before a controller's new place is believed
constexpr int kThaw = 3;               // pictures that fit before a controller that nobody saw goes on
// Seconds without a picture until a controller stays where it is. Its motion sensor alone is off by some 3 cm after half a
// second. If nobody saw a hard swing itself it is off by half a metre, but then stopping sooner is no better.
constexpr double kUnseen = 0.5;
constexpr double kReeled = 0.1;       // the same if it was turned faster than it can measure since: that goes wrong at once
// SteamVR shows a hand some 30 ms ahead as if it kept its speed, so one that stops flies on. It takes no braking, so the
// speed it is told is the one half way there. Measured on fast moves: off by half as much, and hardly ever too far out.
constexpr double kHalfWay = 0.018;
constexpr double kStop = 0.04, kMostOut = 2;   // seconds, m/s: how a controller that is lost comes to a stop. Its speed is not to be trusted then
// Turned faster than it can measure, a controller's motion sensor may be wrong about "up" by 60 degrees, for seconds. Then
// other ways it may lean are tried as well: 6 about half a radian off, and 10 about one.
constexpr int kLeans = 16, kLeansAtOnce = 3;
constexpr double kLeanFor = 4;        // seconds
constexpr double kSearch = 0.003;     // seconds: the longest a picture may be searched for one controller
constexpr double kTouchPush = 9.80665 / 2048, kTouchTurn = 2000 * 3.141592653589793 / 180 / 32768;   // one step of a Touch's motion sensor: up to 16 g and 2000 degrees a second

double Now() {
    static const double per = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / (double)f.QuadPart; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * per;
}

// Turned so that x, y and z point there.
Quat TurnOf(V3 a, V3 b, V3 c) {
    Quat q;
    if (const double t = a.x + b.y + c.z; t > 0) { const double s = std::sqrt(t + 1) * 2; q = { s / 4, (b.z - c.y) / s, (c.x - a.z) / s, (a.y - b.x) / s }; }
    else if (a.x > b.y && a.x > c.z) { const double s = std::sqrt(1 + a.x - b.y - c.z) * 2; q = { (b.z - c.y) / s, s / 4, (b.x + a.y) / s, (c.x + a.z) / s }; }
    else if (b.y > c.z) { const double s = std::sqrt(1 + b.y - a.x - c.z) * 2; q = { (c.x - a.z) / s, (b.x + a.y) / s, s / 4, (c.y + b.z) / s }; }
    else { const double s = std::sqrt(1 + c.z - a.x - b.y) * 2; q = { (a.y - b.x) / s, (c.x + a.z) / s, (c.y + b.z) / s, s / 4 }; }
    return Unit(q);
}
// How the headset is turned, from how its lights are.
Quat TurnOf(const Pose& lights) { return TurnOf(lights.Turn({ -1, 0, 0 }), lights.Turn({ 0, 1, 0 }), lights.Turn({ 0, 0, -1 })); }
// Where the headset is, if it is turned like this: from a guess, moved until its lights are on the dots.
V3 PlaceOf(const Pose& camera, const Lens& lens, const std::vector<Pair>& pairs, Quat q, V3 at, bool headset = true) {
    const Pose room = Inverse(camera);
    for (int round = 0; round < 8; ++round) {
        std::vector<double> A(9), b(3);
        for (const Pair& p : pairs) {
            const V3 light = Turned(q, headset ? FromLights(p.light) : p.light) + at, y = room(light);
            if (y.z < 0.05) continue;
            const P2 now = lens.Project(y);
            const double ex = p.dot.x - now.x, ey = p.dot.y - now.y, eps = 1e-6;
            const V3 way[3] = { room.Turn({ 1, 0, 0 }), room.Turn({ 0, 1, 0 }), room.Turn({ 0, 0, 1 }) };
            double jx[3], jy[3];
            for (int k = 0; k < 3; ++k) { const P2 s = lens.Project(y + way[k] * eps); jx[k] = (s.x - now.x) / eps; jy[k] = (s.y - now.y) / eps; }
            for (int k = 0; k < 3; ++k) {
                b[k] += p.weight * (jx[k] * ex + jy[k] * ey);
                for (int m = 0; m < 3; ++m) A[k * 3 + m] += p.weight * (jx[k] * jx[m] + jy[k] * jy[m]);
            }
        }
        if (!Eliminate(A, 3, b, 1)) break;
        at = at + V3{ b[0], b[1], b[2] };
    }
    return at;
}
}  // namespace

struct Tracker::Inside {
    static constexpr double kOther = 0.02;   // metres: farther apart than this it is another sensor
    // Learn the small relative pointing error of each sensor against the
    // first sensor. Keep the saved room, baseline lengths and HMD fixed.
    struct Alignment {
        struct Bearing { double flash = -1; V3 direction{}; } hand[kTrackedTouches];
        struct Sample { V3 gradient; double error; } data[64];
        int count = 0;
        double last = -1, accepted = -1;
        V3 correction{};

        V3 at(double t) const {
            if (accepted < 0 || t < accepted) return {};
            return correction * std::clamp((60 - (t - accepted)) / 30, 0.0, 1.0);
        }

        void observe(double t, V3 baseline, V3 a, V3 b) {
            if (t <= last) return;
            const V3 normal = Cross(a, baseline);
            if (Len(normal) < 0.25 * Len(baseline) || Len(normal) < 0.05) return;
            const V3 n = Unit(normal);
            const double error = -Dot(n, b);
            if (std::fabs(error) > 0.003) return;
            if (t - last > 3) count = 0;
            last = t;
            data[count++] = { Cross(b, n), error };
            if (count < 64) return;
            count = 0;
            // Fit the first half, test on later flashes. Penalize rotation
            // around axes that the available directions hardly constrain.
            std::vector<double> matrix(9), rhs(3);
            matrix[0] = matrix[4] = matrix[8] = 1.6;
            double diversity = 0;
            for (int i = 0; i < 32; ++i) {
                const auto& row = data[i];
                diversity = std::max(diversity, Len(row.gradient - data[0].gradient));
                const double d[] = { row.gradient.x, row.gradient.y, row.gradient.z };
                for (int j = 0; j < 3; ++j) {
                    rhs[j] += d[j] * row.error;
                    for (int k = 0; k < 3; ++k) matrix[3*j+k] += d[j]*d[k];
                }
            }
            if (diversity < 0.08 || !Eliminate(matrix, 3, rhs, 1)) return;
            const V3 fit{ rhs[0], rhs[1], rhs[2] };
            if (Len(fit) > 0.003) return;
            const V3 from = at(t);
            const V3 trial = from + (fit - from) * 0.5;
            double initial = 0, prior = 0, next = 0;
            int wins = 0;
            for (int i = 32; i < 64; ++i) {
                const auto& row = data[i];
                const double old = std::fabs(row.error - Dot(row.gradient, from));
                const double residual = std::fabs(row.error - Dot(row.gradient, trial));
                initial += std::fabs(row.error); prior += old; next += residual;
                if (residual < old) ++wins;
            }
            if (wins >= 22 && next < 0.90 * prior && next < 0.90 * initial) {
                correction = trial;
                accepted = t;
            }
        }
    };

    struct Eye {   // one sensor
        Lines::Finder finder;           // of tracking 3.0
        Alignment alignment;
        struct RingFit { double flash = -1; V3 at; int misses = 0; } ringFit[kTrackedTouches];
        int leans[kTrackedTouches] = {};              // for each controller: which other ways of leaning were tried
        int looks[kTrackedTouches] = {};              // for each controller: how often this sensor had to search. Its own count, or two sensors take turns and one never gets to look afresh
        std::string serial;
        Pose camera;
        Pose from, to;                  // on its way to a better place
        double leaves = -1, takes = 0;
        double glanced = -1;            // when it last looked for a controller that only others see
        Lens lens;
        // A stalled stream can resume with an old image. Isolated late
        // frames are common. Only guard a stream with recurring gaps.
        double previousFrame = -1, previousGap = -1;
        bool skippedHands = false;
        bool UncertainFrame(double now) {
            const double gap = now - previousFrame;
            const bool missed = previousFrame >= 0 && gap > 1.5 * kFlash && gap < 0.15;
            previousFrame = now;
            const bool skip = missed && !skippedHands && previousGap >= 0 && now - previousGap < 0.5;
            if (missed) previousGap = now;
            skippedHands = skip;
            return skip;
        }
        double late = kLate;            // how long its pictures take, learned
        bool learned = false;
        std::vector<double> lates;      // to learn it from
        double picture = -10;           // when the last one came
        int used = 0, refused = 0, blind = 0;   // since the last line in the log
        double miss = 0;
        std::thread thread;
    };
    struct Flash { double t; int step; };
    enum class Hold { Reset, ReportGap, Unseen, Reacquire };
    // A camera's estimate of the bearing to the full ring, even when only one side is lit.
    struct RingRay {
        double flash = -1;
        V3 origin, direction;
    };

    static bool RingCenter(const RingRay& a, const RingRay& b, V3& center) {
        if (a.flash < 0 || b.flash < 0 || std::fabs(a.flash - b.flash) > 0.001) return false;
        const V3 base = b.origin - a.origin;
        const double c = Dot(a.direction, b.direction), det = 1 - c * c;
        if (det < 0.067) return false;   // within 15 degrees of parallel or opposed
        const double along = Dot(b.direction, base);
        const double x = (Dot(a.direction, base) - c * along) / det, y = c * x - along;
        if (x < 0.1 || y < 0.1) return false;
        const V3 u = a.origin + a.direction * x, v = b.origin + b.direction * y;
        if (Len(u - v) > 0.006) return false;
        center = (u + v) * 0.5;
        return true;
    }

    // A stationary controller is another measurement. Keep it outside the optical
    // predictor so it cannot prevent a new LED match or feed back into itself.
    struct RestEstimate {
        V3 center{};
        double sample = -1, confidence = 0, duration = 0;
        V3 camera{};
        double last = -1, other = -1;
        void observe(double t, V3 origin) {
            if (last >= 0 && Len(camera - origin) > kOther)
                other = std::max(other, std::min(t, last));
            if (t > last) { last = t; camera = origin; }
        }
        // Handheld stillness allows wrist tremor. Estimate only range, leaving
        // the bearing, rotation and the input to camera matching untouched.
        double stamp = -1, range = 0, trust = 0, radial = 0, rate = 0, power = 0, held = 0;
        void handheld(double now, const Tracked& t) {
            const double dt = now - stamp;
            stamp = now;
            const V3 ray = t.at - camera;
            const double r = Len(ray);
            if (dt <= 0 || dt > 0.02 || r < 0.1) { range = r; held = trust = radial = rate = power = 0; return; }
            // Sustained speed in one direction is evidence for a deliberate slow reach.
            const double v = Dot(t.going, ray) / r;
            if (held == 0) range = r;
            const double k = 1 - std::exp(-dt / 0.09);
            radial += (v - radial) * k;
            power += (v * v - power) * k;
            const double coherent = std::clamp((radial * radial / (power + 1e-7) - 0.85) / 0.13, 0.0, 1.0);
            const double motion = std::max({Len(t.turning) / 0.24, Len(t.going) / 0.065,
                                            std::fabs(radial) / 0.026, std::fabs(r - range) / 0.008});
            const double quiet = std::clamp((1.0 - motion) * 1.7, 0.0, 1.0);
            trust += (quiet - trust) * (1 - std::exp(-dt / (quiet < trust ? 0.025 : 0.10)));
            const double tau = 0.018 + 0.48 * trust * trust * (1 - 0.75 * coherent);
            const double speed = std::max(Len(t.going), Len(t.turning)*0.25);
            const double limit = 0.005 + 0.27 * speed;
            const double follow = std::max(coherent, 1 - trust * 1.5);
            range += follow * v * dt;
            const double correction = std::clamp((r - range) / tau, -limit, limit);
            range += correction * std::min(dt, tau);
            rate = follow * v + correction;
            // Require sustained quiet before engaging. Limit the release rate on brief tremors.
            if (speed > 0.09) { range = r; held = trust = 0; }
            else if (trust > 0.42) held = std::min(1.0, held + dt / 0.15);
            else if (trust < 0.2) held = std::max(0.0, held - dt / 0.12);
        }
        void steady(V3& at, V3& velocity, V3 turning) const {
            if (stamp < 0 || held == 0 || last - other < 0.08) return;
            const V3 ray = at - camera;
            const double r = Len(ray);
            if (r < 0.1) return;
            const V3 axis = ray * (1 / r);
            const double fade = held * std::clamp(std::min((0.09 - Len(velocity)) / 0.045,
                                                          (0.33 - Len(turning)) / 0.065), 0.0, 1.0);
            at = at + axis * (fade * std::clamp(range - r, -0.004, 0.004));
            velocity = velocity + axis * ((rate - Dot(velocity, axis)) * std::min(1.0, trust * 4) * fade);
        }
        void update(const Fusion& f, bool valid) {
            if (valid && f.on() && last >= 0 && f.unseen() <= 0.08 && f.now() - other >= 0.12)
                handheld(f.now(), f.Now());
            else { stamp = -1; trust = 0; }
            if (!valid || !f.calm() || f.unseen() > 0.08 || last < 0 || f.now() - other < 0.12) {
                sample = -1; confidence = 0; return;
            }
            const Tracked t = f.Now();
            const double dt = f.now() - sample;
            if (sample < 0 || dt > 0.02) { center = t.at; confidence = duration = 0; }
            sample = f.now();
            const double motion = std::max({Len(t.going) / 0.025, Len(t.turning) / 0.035,
                                            Len(t.at - center) / 0.003});
            if (motion >= 1) { sample = -1; confidence = 0; return; }
            // Bound the influence of old samples. Sustained displacement releases the estimate.
            const double step = std::clamp(dt, 0.0, 0.01);
            duration = std::min(1.0, duration + step);
            center = center + (t.at - center) * (step / std::max(duration, 0.001));
            confidence = std::min(std::min(1.0, (1 - motion) * 4), confidence + step / 0.1);
        }
        void apply(V3& at, V3& velocity, V3 turning) const {
            if (confidence <= 0) { steady(at, velocity, turning); return; }
            if (last - other < 0.08 || Len(turning) >= 0.05) return;
            const double move = std::max(Len(at - center) / 0.003, Len(velocity) / 0.025);
            if (move >= 1) return;
            const double weight = confidence * std::min({1.0, (1 - move) * 4, (0.05 - Len(turning)) / 0.02});
            at = at + (center - at) * weight;
            velocity = velocity * (1 - weight);
        }
    };

    // A partial ring can look sharp even when its scale disagrees with the filter.
    // Estimate only the range error at exposure, independently of the displayed pose.
    struct RangeCheck {
        // Use a short history from one sensor. Four of six flashes have to agree.
        double error[6]{}, last = -1, stamp = -1;
        int count = 0, next = 0;
        V3 target{}, offset{};

        void clear() { last = -1; count = next = 0; target = {}; }

        // Fit a translation along the line of sight. For each ray, the required
        // lateral shift is linear in range. Centering removes that shared shift.
        static bool measure(const Pose& pose, const Lens& lens, const std::vector<Pair>& pairs, double& delta) {
            if (pairs.size() < 5 || pairs.size() > 64 || pose.t.z < 0.1) return false;
            const V3 axis = Unit(pose.t);
            V3 slopes[64], offsets[64];
            size_t index = 0;
            V3 sum{}, shifts{};
            double spread = 0, cross = 0, total = 0, scatter = 0;
            for (const Pair& p : pairs) {
                const V3 point = pose(p.light), ray = lens.Ray(p.dot);
                const double c = Dot(axis, ray);
                if (c < 0.95) return false;
                const V3 slope = ray * (1 / c) - axis;
                const V3 shift = ray * (Dot(axis, point) / c) - point;
                slopes[index] = slope;
                offsets[index++] = shift;
                sum = sum + slope * p.weight;
                shifts = shifts + shift * p.weight;
                spread += p.weight * Dot(slope, slope);
                cross += p.weight * Dot(slope, shift);
                scatter += p.weight * Dot(shift, shift);
                total += p.weight;
            }
            if (total < 4.5) return false;
            spread -= Dot(sum, sum) / total;
            cross -= Dot(sum, shifts) / total;
            scatter -= Dot(shifts, shifts) / total;
            const double scale = lens.f / Len(pose.t);
            // Reject small arcs with over 17 cm of range uncertainty per pixel.
            if (spread * scale * scale < 36) return false;
            delta = -cross / spread;
            if (std::fabs(delta) > 0.15 || (scatter + delta * cross) * scale * scale > total * 0.55 * 0.55)
                return false;

            // One wrong LED can set the apparent scale of a short arc. Check
            // how much of the correction survives dropping any one match.
            double supported = delta;
            for (size_t i = 0; i < pairs.size(); ++i) {
                const V3 u = slopes[i] - sum * (1 / total);
                const V3 v = offsets[i] - shifts * (1 / total);
                const double w = pairs[i].weight * total / (total - pairs[i].weight);
                const double left = spread - w * Dot(u, u);
                if (left <= 1e-9) return false;
                const double correction = (w * Dot(u, v) - cross) / left;
                if (correction * delta <= 0) { supported = 0; break; }
                if (std::fabs(correction) < std::fabs(supported)) supported = correction;
            }
            if (std::fabs(supported) < 0.4 * std::fabs(delta)) delta = 0;
            return true;
        }

        void observe(double t, const Pose& camera, const Lens& lens, const std::vector<Pair>& pairs, const Fusion& f) {
            if (t <= last) return;
            Pose world;
            double delta;
            if (!f.Guess(t, world) || !measure(Inverse(camera) * world, lens, pairs, delta)) return;
            if (t - last > 0.065) clear();
            last = t;
            error[next] = delta;
            next = (next + 1) % 6;
            if (count < 6) ++count;
            if (count < 6) return;
            double sorted[6];
            std::copy_n(error, 6, sorted);
            std::sort(sorted, sorted + 6);
            const V3 ray = world.t - camera.t;
            // Reserve one percent for model and lens error before intervening.
            const double band = 0.010 * Len(ray);
            const double sign = sorted[3] < 0 ? -1.0 : 1.0;
            const double support = sign * (sign > 0 ? sorted[2] : sorted[3]);
            const double weight = std::clamp((support - band) / band, 0.0, 1.0);
            target = Unit(ray) * (sign * weight * std::clamp(support - 0.5 * band, 0.0, 0.04));
        }

        // The zero-velocity update can repair the same error in a single IMU
        // step. Retire only the part it already moved along our correction.
        void settled(V3 step) {
            clear();
            const double squared = Dot(offset, offset);
            if (squared > 0) offset = offset * (1 - std::clamp(Dot(step, offset) / squared, 0.0, 1.0));
        }

        void advance(double t) {
            const double dt = t - stamp;
            stamp = t;
            if (dt <= 0 || dt > 0.1) { clear(); offset = {}; return; }
            if (last >= 0 && t - last > 0.085) clear();
            if (Dot(target, target) == 0 && Dot(offset, offset) == 0) return;
            const V3 change = target - offset;
            offset = offset + change * std::min(1 - std::exp(-dt / 0.055), 0.32 * dt / std::max(1e-9, Len(change)));
            if (Dot(offset, offset) < 1e-12 && Dot(target, target) == 0) offset = {};
        }
    };

    // One camera pair per hand. Only adjust the published position, never
    // the predictor or the next search for LEDs.
    struct Parallax {
        V3 primary{}, secondary{}, goal{}, offset{};
        double last = -1, stamp = -1, recent[8]{}, speeds[8]{};
        int count = 0, slot = 0;

        // The moving estimate has priority. At low speeds require a tighter
        // multi-flash consensus before blending in secondary depth.
        struct Slow {
            V3 primary{}, secondary{}, goal{};
            double samples[12]{}, last = -1, accepted = -1;
            int filled = 0, cursor = 0;

            void observe(double t, V3 a, V3 b, V3 axis, double value, double speed) {
                if (t <= last || (t - last <= 0.05 && Len(a - primary) < kOther && Len(b - secondary) > kOther)) return;
                if (speed > 0.45) { *this = {}; return; }
                if (std::fabs(value) > 0.060) return;
                if (Len(a - primary) > kOther || Len(b - secondary) > kOther) *this = {};
                // A short break discards the votes, not an already settled
                // correction. Its separate deadline still applies.
                if (t - last > 0.22) filled = cursor = 0;
                primary = a; secondary = b; last = t;
                samples[cursor] = value;
                cursor = (cursor + 1) % 12;
                if (filled < 12) ++filled;
                if (filled < 12) return;
                double sorted[12];
                std::copy_n(samples, 12, sorted);
                std::sort(sorted, sorted + 12);
                const double spread = sorted[9] - sorted[2];
                if (spread > 0.008) return;
                const double mid = (sorted[5] + sorted[6]) * 0.5;
                if (accepted < 0 && std::fabs(mid) < 0.012) return;
                const double confidence = std::clamp((0.011 - spread) / 0.006, 0.0, 1.0);
                const V3 measured = axis * std::clamp(mid, -0.040, 0.040);
                if (accepted < 0) goal = measured * confidence;
                // Avoid chasing small depth fluctuations during a steady hold.
                else if (speed > 0.055 || Len(measured - goal) > 0.0025)
                    goal = goal + (measured - goal) * (confidence * 0.22);
                accepted = t;
            }
        } slow;

        // Let a correction fade at the same rate when the hand is still.
        bool fromSlow = false;

        void resetMotion() { goal = {}; count = slot = 0; last = -1; }
        void release() { resetMotion(); slow = {}; }

        void observe(double t, V3 a, V3 b, V3 axis, double correction, double speed) {
            if (t <= last) return;
            // With more than two sensors keep a consistent confirming view.
            if (t - last <= 0.05 && Len(a - primary) < kOther && Len(b - secondary) > kOther) return;
            if (t - last > 0.05 || Len(a - primary) > kOther) resetMotion();
            // Do not start correcting a resting hand from intermittent sightings.
            if (speed < 0.18 && Dot(goal, goal) == 0) { resetMotion(); return; }
            primary = a; secondary = b; last = t;
            // At the first complete window the outgoing slot has no history.
            const double priorSpeed = count == 7 ? speeds[0] : speeds[slot];
            speeds[slot] = speed;
            recent[slot] = correction;
            slot = (slot + 1) % 8;
            if (count < 16) ++count;
            if (count < 8) return;
            double sorted[8];
            std::copy_n(recent, 8, sorted);
            std::sort(sorted, sorted + 8);
            // Require six of eight flashes to agree, allowing for a moving hand.
            if (sorted[6] - sorted[1] > 0.014) { resetMotion(); return; }
            // A tight window can start early. Noisier depth estimates
            // still need two full windows before engagement.
            if (count < 16 && Dot(goal, goal) == 0 && sorted[6] - sorted[1] > 0.006) return;
            const double middle = (sorted[3] + sorted[4]) * 0.5;
            // Avoid starting a shift just as the hand is braking to a stop.
            // Require a substantial discrepancy to start, then follow it down.
            if (Dot(goal, goal) == 0 && (speed < 0.30 || speed < priorSpeed * 0.9 ||
                                         std::fabs(middle) < 0.020)) return;
            const double weight = std::clamp((std::fabs(middle) - 0.010) / 0.012, 0.0, 1.0);
            goal = axis * (weight * std::clamp(middle, -0.050, 0.050));
        }

        void advance(double t, bool resting = false) {
            const double dt = t - stamp;
            stamp = t;
            if (dt <= 0 || dt > 0.1) { release(); offset = {}; fromSlow = false; return; }
            if (last >= 0 && t - last > 0.075) resetMotion();
            if (slow.accepted >= 0 && (t - slow.accepted > (resting ? 0.80 : 0.25) || Dot(goal, goal) > 0)) slow = {};
            const bool useSlow = slow.accepted >= 0 && Dot(goal, goal) == 0;
            const V3 target = useSlow ? slow.goal : goal;
            if (Dot(target, target) == 0 && Dot(offset, offset) == 0) return;
            const V3 diff = target - offset;
            if (useSlow) fromSlow = true;
            else if (!resting || Dot(goal, goal) > 0) fromSlow = false;
            const double rate = fromSlow ? (resting ? 0.070 : 0.075) : 0.24;
            offset = offset + diff * std::min(1 - std::exp(-dt / 0.050), rate * dt / std::max(1e-9, Len(diff)));
            if (Dot(offset, offset) < 1e-12 && Dot(target, target) == 0) offset = {};
        }
    };




    struct Hand {   // one controller
        Parallax parallax;
        RangeCheck depth;
        RestEstimate rest;
        RingRay ray, priorRay;
        Simple simple;                  // what 3.0 has of it
        int holds[4]{}, poorFit = 0;
        bool here = false;
        TouchBody body;
        Fusion fusion;
        Turning level;
        struct Sample { double t; V3 push, turn; int over; };
        std::deque<Sample> recent;      // to begin at a flash that is over already
        bool clocked = false, placed = false;   // placed: the filter's place is one that was seen, not only how it is turned
        uint32_t micros = 0;
        double time = 0, offset = 0;    // its own clock, and how much the PC's is ahead of it
        int good = 0;                   // pictures that fitted since it was found
        bool shown = false;             // it was followed for a few pictures: from then on it is always somewhere
        // Nobody sees it: then it stays where it was last shown, and only turns. Guessing on from there goes wrong within
        // moments. It goes on once a few pictures in a row fit. Meta's does the same.
        bool frozen = false, stiff = false;   // stiff: how it is turned is not known either
        V3 held, held_going; Quat held_q;
        bool back = false;              // held_going leads back to the spot; that is not how it moves
        double held_t = 0;
        double over = -1;               // when it was last pushed or turned harder than it can measure
        double reeled = -1;             // when it was last turned faster than it can measure, unless the pictures put that right since
        V3 spot;                        // where it was seen last
        V3 seen_at; double seen_t = -1; // where a search found it last, and at which flash
        double sure = 0;                // when the pictures last put its sense of "up" right
        std::string trustedCamera;
        double trustedAt = -1;
        int conflicts = 0;
        double blur = 0;                // by how many pixels its lights are off, on average over the last pictures
        double turned = 0;              // radians it turned since it was last seen: the more, the less its gyro is to be trusted
        double lost = 0;                // when it was last seen, on the PC's clock
        int used = 0, refused = 0, found = 0, froze = 0, hard = 0;   // since the last line in the log
        double miss = 0;
    };

    std::function<void(const char*)>* log = nullptr;
    mutable std::mutex lock;            // for all of these
    Model lights;
    unsigned char radio[5]{};
    int session = 0;                    // goes up with every headset that is plugged in; odd while it is there
    ImuCalibration factory;
    Fusion fusion;
    Simple head = HeadLike();            // the headset in tracking 3.0
    int head_refused = 0;
    V3 head_push;
    static Simple HeadLike() { Simple s; const Followed is; s.imu = is.arm; s.noise = { is.push_noise, is.push_share, is.turn_noise, is.turn_share, 6, 0.2, 100 }; return s; }
    Hand hands[kTrackedTouches];
    Quat level;                         // from the motion sensor alone, to know which way is up at the start
    V3 drift;
    bool level_known = false;
    std::deque<Flash> flashes;          // on the headset's clock, in seconds
    int flash_count = -1;
    bool clocked = false;
    uint32_t micros = 0;
    double time = 0, offset = 0;        // the headset's clock, and how much the PC's is ahead of it
    double logged = 0;

    std::vector<std::unique_ptr<Eye>> eyes;
    std::atomic<bool> quit{ false }, running{ false };
    HANDLE taken = nullptr;

    void Say(const char* format, ...) {
        char text[300];
        va_list args;
        va_start(args, format);
        vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        if (log && *log) (*log)(text);
    }

    // ---- Keeping the places of the sensors right ----
    Settle settle;
    std::wstring places;                // the file they are saved in
    Layout layout;                      // as it is in use, or soon will be
    std::thread settler;
    bool alone = false;                 // test programs: work it out on the spot
    double tried = -1;

    void Settled(const Settle::Answer& a) {   // holds the lock
        if (!a.ok || a.layout.sensors.size() != eyes.size()) return;
        double shift = 0, turned = 0;
        for (size_t i = 0; i < eyes.size(); ++i) {
            shift = std::max(shift, Len(a.layout.sensors[i].pose.t - eyes[i]->camera.t));
            turned = std::max(turned, Between(a.layout.sensors[i].pose, eyes[i]->camera));
        }
        if (shift < 0.002 && turned < 0.05) return;
        if (joint && base_solved && !a.from_base && shift <= 0.10 && turned <= 5) return;   // base.h knows it better. This one is for a sensor that was moved
        // So slowly that nobody sees the room move. One that was knocked over is useless where it was: there at once.
        const bool knocked = shift > 0.10 || turned > 5;
        for (size_t i = 0; i < eyes.size(); ++i) {
            Eye& e = *eyes[i];
            e.from = e.camera; e.to = a.layout.sensors[i].pose; e.leaves = time; e.takes = knocked ? 0 : std::max(shift / 0.004, turned / 0.1);
        }
        layout = a.layout;
        if (knocked) settle.Forget();
        if (a.from_base) return;
        Say("cv1: sensors put right by %.1f cm and %.2f degrees: %.2f pixels off before, %.2f now, from %d places\n", shift * 100, turned, a.before, a.after, a.places);
        if (!places.empty() && !SaveLayout(places, layout, true)) Say("cv1: could not save the places of the sensors\n");
    }
    void Glide(Eye& e) {   // holds the lock
        if (e.leaves < 0) return;
        const double f = e.takes > 0 ? std::clamp((time - e.leaves) / e.takes, 0.0, 1.0) : 1;
        if (f >= 1) { e.camera = e.to; e.leaves = -1; return; }
        Pose p;
        p.t = e.from.t * (1 - f) + e.to.t * f;
        p.r[0] = Unit(e.from.r[0] * (1 - f) + e.to.r[0] * f);
        const V3 y = e.from.r[1] * (1 - f) + e.to.r[1] * f;
        p.r[1] = Unit(y - p.r[0] * Dot(y, p.r[0]));
        p.r[2] = Cross(p.r[0], p.r[1]);
        e.camera = p;
    }
    bool DueNow(Settle::Task& job) {   // holds the lock
        if (eyes.size() < 2 || layout.sensors.size() != eyes.size() || !settle.Due() || (tried >= 0 && time - tried < 3)) return false;
        for (const auto& e : eyes) if (e->leaves >= 0) return false;
        tried = time;
        std::vector<Lens> lenses;
        for (const auto& e : eyes) lenses.push_back(e->lens);
        job = settle.Take(lenses, layout);
        return true;
    }
    void KeepSettled() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        while (!quit) {
            Sleep(100);
            Settle::Task job;
            { std::lock_guard<std::mutex> l(lock); if (!DueNow(job)) continue; }
            const Settle::Answer a = Settle::Work(std::move(job));
            std::lock_guard<std::mutex> l(lock);
            if (!quit) Settled(a);
        }
    }
    int Number(const Eye& e) const { int i = 0; while (eyes[i].get() != &e) ++i; return i; }
    // A controller as this sensor alone sees it, whether that fits with the others or not.
    void Glimpsed(const Eye& e, int which, const Hand& h, const HandSight& s, double t) {   // holds the lock
        if (s.pairs.size() < 6 || s.miss > 0.8 || h.good < kSure || !h.fusion.on() || h.over >= t) return;
        const Tracked m = h.fusion.Now();
        if (Len(m.going) > 1.5 || Len(m.turning) > 6) return;
        settle.Saw(which, Number(e), t, s.pose, s.pairs, Turned(Fusion::Back(LevelAt(h, t)), { 0, 1, 0 }));
    }

    Tape tape;
    std::shared_mutex pipeline;
    std::wstring modePath;
    bool joint = false;
    // Tracking 3.0 places the headset with base.h: from all sensors' lights together, for every flash anew. Turning still comes
    // from the motion sensor in head, and so do the controllers from simple.h, until base.h can do those too.
    Base both;
    bool base_live = true, base_solved = false;
    std::vector<Pose> base_told;
    std::vector<bool> base_glass;
    std::vector<Lines::Eye> BaseEyes() {   // holds the lock
        std::vector<Lines::Eye> all;
        base_told.clear(); base_glass.clear();
        for (const auto& e : eyes) {
            base_told.push_back(e->camera); base_glass.push_back(e->previousFrame >= 0);
            Lines::Eye o;
            for (int i = 0; i < 3; ++i) o.stands.row[i] = { e->camera.r[i].x, e->camera.r[i].y, e->camera.r[i].z };
            o.stands.at = { e->camera.t.x, e->camera.t.y, e->camera.t.z };
            o.glass = { e->lens.f, e->lens.cx, e->lens.cy, { e->lens.k[0], e->lens.k[1], e->lens.k[2], e->lens.k[3] } };
            all.push_back(o);
        }
        return all;
    }
    void BaseCare() {   // holds the lock
        for (const std::string& n : both.News()) Say("%s", n.c_str());
        if (both.on()) {
            std::vector<Lines::Eye> better;
            if (both.Better(better) && better.size() == eyes.size()) {
                // All of 3.0 uses them, or the controllers would be off from the headset. Not written down: it learns this anew each time.
                Settle::Answer a;
                a.ok = true; a.layout = layout; a.from_base = true;
                for (size_t i = 0; i < better.size() && i < a.layout.sensors.size(); ++i) {
                    Pose& p = a.layout.sensors[i].pose;
                    for (int k = 0; k < 3; ++k) p.r[k] = { better[i].stands.row[k].x, better[i].stands.row[k].y, better[i].stands.row[k].z };
                    p.t = { better[i].stands.at.x, better[i].stands.at.y, better[i].stands.at.z };
                }
                base_solved = true;
                Settled(a);
                for (size_t i = 0; i < base_told.size() && i < a.layout.sensors.size(); ++i) base_told[i] = a.layout.sensors[i].pose;
                return;
            }
            bool moved = false;
            for (size_t i = 0; i < eyes.size(); ++i) {
                if (eyes[i]->leaves >= 0) return;
                moved = moved || base_glass[i] != (eyes[i]->previousFrame >= 0) || Len(eyes[i]->camera.t - base_told[i].t) > 0.1 || Between(eyes[i]->camera, base_told[i]) > 5;
            }
            if (moved) { both.Stands(BaseEyes()); base_solved = false; }
            return;
        }
        base_solved = false;
        const std::vector<Lines::Eye> all = BaseEyes();
        std::vector<Lines::Lamp> lamps;
        for (const Light& l : lights) lamps.push_back({ { l.pos.x, l.pos.y, l.pos.z }, { l.facing.x, l.facing.y, l.facing.z }, l.code });
        const V3 arm = FromLights(Followed().arm);
        both.carry.arm = { arm.x, arm.y, arm.z };
        both.Start(all, lamps, base_live);
    }
    double nextModeCheck = 0;

    // Local replay-derived alignment is valid only for the exact saved layout.
    // A fresh calibration automatically invalidates it.
    void ConfigureTrial(const Layout& saved, const std::wstring& path) {
        const auto files = LoadLayouts(path);
        if (files.size()!=2 || files[0].when!=saved.when || files[1].when!=saved.when ||
            files[0].sensors.size()!=eyes.size() || files[1].sensors.size()!=eyes.size()) return;
        for (size_t i=0; i<eyes.size(); ++i) {
            const auto& base = files[1].sensors[i];
            const auto& test = files[0].sensors[i];
            if (base.serial!=eyes[i]->serial || test.serial!=base.serial ||
                Len(base.pose.t-eyes[i]->camera.t)>1e-7 || Between(base.pose,eyes[i]->camera)>1e-5 ||
                Len(base.pose.t-test.pose.t)>1e-7 || Between(base.pose,test.pose)>3) return;
        }
        // Camera geometry belongs to the room. Change it only at startup, after
        // validating every sensor, so live hand-mode changes cannot move the headset.
        for (size_t i=0; i<eyes.size(); ++i) eyes[i]->camera = files[0].sensors[i].pose;
        Say("cv1: using matched local camera alignment for both modes\n");
    }

    void ReadMode() {
        std::ifstream in(modePath);
        std::string mode;
        if (!std::getline(in, mode) || (mode != "2.0" && mode != "3.0")) return;
        {
            std::lock_guard<std::mutex> guard(lock);
            if (joint == (mode == "3.0")) return;
        }
        std::unique_lock<std::shared_mutex> change(pipeline);
        std::lock_guard<std::mutex> guard(lock);
        if (joint == (mode == "3.0")) return;
        // The headset goes on from where it is, so the view does not jump.
        if (mode == "3.0") { if (fusion.on()) { const Tracked at = fusion.Now(); head.Stop(); head.drift = fusion.drift(); head.Start(time, at.at, at.q, at.going); head_refused = 0; } fusion.Stop(); }
        else { if (head.on()) { const Simple::Shown at = head.Show(0); fusion.Begin(time, at.at, at.q, head.drifts()); } head.Stop(); }
        joint = mode == "3.0";
        if (!joint) both.Stop();
        for (Hand& h : hands) {
            h.fusion.Stop(); h.simple.Stop(); h.placed = false; h.frozen = h.shown; h.good = 0; h.held = h.spot; h.held_going = {};
            h.rest = {}; h.parallax = {}; h.depth = {}; h.ray = {}; h.priorRay = {};
            h.trustedAt = -1; h.trustedCamera.clear(); h.blur = 0;
        }
        Say("cv1: controller tracking %s\n", mode.c_str());
    }

    void Take(const uint8_t* r, const Turning& turning, double pc) {
        if (tape.on()) tape.Put('H', 0, pc, r, 64);
        std::lock_guard<std::mutex> l(lock);
        if (!(session & 1)) return;
        uint32_t t, flash;
        std::memcpy(&t, r + 8, 4);
        std::memcpy(&flash, r + 60, 4);
        if (clocked) time += (int32_t)(t - micros) * 1e-6;   // the headset's own count starts over every 71 minutes
        micros = t;
        // The quickest report says how the clocks differ. The slow rise lets it follow when they drift apart.
        offset = clocked ? std::min(offset + 2e-7, pc - time) : pc - time;
        clocked = true;
        if (const int count = r[58] | r[59] << 8; count != flash_count) {
            flash_count = count;
            flashes.push_back({ time + (int32_t)(flash - t) * 1e-6, r[57] % 10 });
            if (flashes.size() > 40) flashes.pop_front();
        }
        level = turning.now(); drift = turning.drift(); level_known = turning.ready();
        const int n = r[3] > 1 ? 2 : r[3];
        for (int i = 0; i < n; ++i) {
            const uint8_t* s = r + 12 + 16 * i;
            const V3 push = ImuCalibration::Apply(factory.push, Packed(s) * 1e-4 - factory.push_off), turn = ImuCalibration::Apply(factory.turn, Packed(s + 8) * 1e-4 - factory.turn_off);
            const double when = time - 0.001 * (n - 1 - i);
            if (joint) { const V3 a = FromLights(push), b = FromLights(turn); both.Move({ when, { a.x, a.y, a.z }, { b.x, b.y, b.z }, Len(push) > 38 || Len(push - head_push) > 12 }); }
            if (joint) { head.Move(when, push, turn, Len(push) > 38 || Len(push - head_push) > 12 ? 1 : 0); head_push = push; }   // a tap is more than it can measure
            else fusion.Move(when, push, turn);
        }
        if (pc - logged > 30) {   // how well it goes
            if (logged > 0) for (const auto& e : eyes) if (e->used + e->refused) {
                Say("cv1: sensor %s: %d pictures used, %d did not fit, off by %.2f pixels, %.0f ms late\n", e->serial.c_str(), e->used, e->refused, e->used ? e->miss / e->used : 0, e->late * 1e3);
                e->used = e->refused = 0; e->miss = 0;
            }
            for (int h = 0; h < kTrackedTouches; ++h) if (Hand& a = hands[h]; a.used + a.refused + a.froze + a.poorFit + a.conflicts) {
                if (logged > 0) Say("cv1: %s controller: %d pictures used, %d did not fit, off by %.2f pixels, found %d times, stood still unseen %d times, %d of them after a hard flick\n", h % 2 ? "right" : "left", a.used, a.refused, a.used ? a.miss / a.used : 0, a.found, a.froze, a.hard);
                if (logged > 0 && (a.froze || a.poorFit || a.conflicts))
                    Say("cv1: %s tracking: holds reset=%d reportGap=%d unseen=%d reacquire=%d; poorFit=%d conflict=%d\n",
                        h % 2 ? "right" : "left", a.holds[0], a.holds[1], a.holds[2], a.holds[3], a.poorFit, a.conflicts);
                if (joint) Say("cv1: %s joint flashes (total) %u\n", h % 2 ? "right" : "left", a.simple.together);
                for (int& count : a.holds) count = 0;
                a.poorFit = a.conflicts = 0;
                a.used = a.refused = a.found = a.froze = a.hard = 0; a.miss = 0;
            }
            logged = pc;
        }
    }

    // The flash a picture shows. The step in the code tells it while there is nothing else, but it is off by one for a while
    // when a picture gets lost. How long a sensor's pictures take always stays the same, so once that is known it decides.
    bool FlashOf(Eye& e, int step, double came, double& t) {
        double by_step = 0, best = 0.1, near_by = 0.007;
        bool stepped = false, found = false;
        for (const Flash& f : flashes) {
            if (step >= 0 && (f.step + kAhead) % 10 == step)
                if (const double off = std::fabs(came - f.t - kLate); off < best) { best = off; by_step = came - f.t; stepped = true; }
            if (const double off = std::fabs(came - f.t - e.late); off < near_by) { near_by = off; t = f.t; found = true; }
        }
        // It takes as long as the chip needs to read a picture out, on any cable. A whole flash more or less is a miscounted step.
        if (stepped && std::fabs(by_step - kLate) < kFlash / 2) {
            e.lates.push_back(by_step);
            if (e.lates.size() >= (e.learned ? 200u : 25u)) {
                std::nth_element(e.lates.begin(), e.lates.begin() + e.lates.size() / 2, e.lates.end());
                e.late = e.lates[e.lates.size() / 2];
                e.learned = true;
                e.lates.clear();
            }
        }
        return found;
    }

    // Where the headset should be in this sensor's picture, to look for it there.
    bool Expect(const Eye& e, double now, Pose& near_by) {
        std::lock_guard<std::mutex> l(lock);
        Pose lights_at;
        if (joint) {
            if (!head.on() || head.unseen() > 1.5) return false;
            lights_at = head.Lights(now - offset - e.late);
            for (V3& r : lights_at.r) r = FromLights(r);   // its lights are written down turned half round
        } else if (!fusion.on() || fusion.unseen() > 1.5 || !fusion.Guess(now - offset - e.late, lights_at)) return false;
        near_by = Inverse(e.camera) * lights_at;
        return near_by.t.z > 0.1;
    }

    void HandSays(Hand& h, const uint8_t* m, double pc) {
        if (tape.on()) { uint8_t all[61] = { 0x0C }; std::memcpy(all + 5, m, 28); tape.Put('R', 0, pc, all, sizeof(all)); }
        std::lock_guard<std::mutex> l(lock);
        uint32_t t;
        std::memcpy(&t, m + 1, 4);
        if (!h.here || !t || !clocked) return;
        if (h.clocked) {
            const int32_t on = (int32_t)(t - h.micros);
            if (on <= 0 && on > -200000) return;
            if (on <= 0 || on > 1000000) { Freeze(h, Hold::Reset); h.trustedCamera.clear(); h.trustedAt = -1; h.stiff = true; h.clocked = false; h.time = 0; h.recent.clear(); h.fusion.Stop(); h.simple.Forget(); h.placed = false; h.level = Turning(); h.level.hand = true; h.sure = 0; h.over = h.reeled = -1; }   // it started over
            else h.time += on * 1e-6;
        }
        h.micros = t;
        h.offset = h.clocked ? std::min(h.offset + 2e-7, pc - h.time) : pc - h.time;
        h.clocked = true;
        int16_t v[6];
        std::memcpy(v, m + 5, 12);
        const V3 push = ImuCalibration::Apply(h.body.push, V3{ (double)v[0], (double)v[1], (double)v[2] } * kTouchPush - h.body.push_off);
        const V3 turn = ImuCalibration::Apply(h.body.turn, V3{ (double)v[3], (double)v[4], (double)v[5] } * kTouchTurn - h.body.turn_off);
        const double at = h.time + h.offset - offset - kTouchLate;   // on the headset's clock
        h.level.Sample(t, push, turn);
        auto most = [&](int i) { return std::max({ std::abs((int)v[i]), std::abs((int)v[i + 1]), std::abs((int)v[i + 2]) }) > 32000; };
        int over = (most(0) ? 1 : 0) | (most(3) ? 2 : 0);   // more than it can measure
        // The sensor sits turned in the controller, so its x is not the controller's x: the factory's numbers say which is which.
        for (int i = 0; i < 3; ++i) {
            const double x = std::fabs(h.body.push[i].x), y = std::fabs(h.body.push[i].y), z = std::fabs(h.body.push[i].z);
            if (std::abs((int)v[x > y && x > z ? 0 : y > z ? 1 : 2]) > 32000) over |= 4 << i;
        }
        if (over) h.over = at;
        if (over & 2) h.reeled = at;
        if (!h.recent.empty()) h.turned += Len(turn) * std::min(0.1, at - h.recent.back().t) * (over & 2 ? 10 : 1);
        h.recent.push_back({ at, push, turn, over });
        if (h.recent.size() > 100) h.recent.pop_front();
        if (h.fusion.on() && at - h.fusion.now() > 0.1) Freeze(h, Hold::ReportGap);   // a gap in its messages, where the filter stops
        if (joint) {
            h.simple.Move(at, push, turn, over);
            if (h.simple.on() && h.simple.unseen() > (h.reeled > h.simple.flash() ? kReeled : Simple::kForget)) { h.back = h.over > h.simple.flash() - 0.02; Hold3(h); h.simple.Stop(); h.back = false; }
            return;
        }
        const bool correcting = Dot(h.depth.offset, h.depth.offset) > 0 && h.fusion.on();
        V3 expected;
        if (correcting) {
            const Tracked before = h.fusion.Now();
            expected = before.at + before.going * (at - h.fusion.now());
        }
        h.fusion.Move(at, push, turn, over);
        if (correcting && h.fusion.calm()) h.depth.settled(h.fusion.Now().at - expected);
        if (over || !h.placed || h.frozen) h.depth.clear();
        h.depth.advance(at);
        if (over || !h.placed || h.frozen) h.parallax.release();
        else if (h.fusion.calm()) h.parallax.resetMotion();
        bool resting = false;
        if (h.fusion.on() && h.placed && !h.frozen && !over &&
            (h.parallax.slow.accepted >= 0 || h.parallax.fromSlow)) {
            const Tracked current = h.fusion.Now();
            resting = h.fusion.calm() || (Len(current.going) < 0.08 && Len(current.turning) < 0.3);
        }
        h.parallax.advance(at, resting);
        h.rest.update(h.fusion, h.placed && !h.frozen && !over);
        if (!h.fusion.on()) h.placed = false;
        // A picture is some 20 to 45 ms old while all is well.
        else if (h.shown && !h.frozen && h.fusion.unseen() > (h.reeled > h.fusion.sees() ? kReeled : kUnseen)) { h.hard += h.over > h.fusion.sees() - 0.02; Freeze(h, Hold::Unseen); }
    }

    static void Freeze(Hand& h, Hold reason) {
        h.parallax = {}; h.depth = {}; h.rest = {};
        if (!h.shown || h.frozen) return;
        h.held_going = {}; h.back = false;
        if (h.fusion.on()) {
            const Tracked t = h.fusion.Now();
            h.held = t.at; h.held_q = t.q; h.held_t = h.fusion.now();
            h.held_going = t.going * std::min(1.0, kMostOut / std::max(1e-9, Len(t.going)));
            // Pushed or turned beyond its limits since, it flew anywhere: then where it was seen last is the best there is.
            h.back = h.placed && h.over > h.fusion.sees() - 0.02;
            if (h.back) h.held_going = (h.spot - t.at) * (1 / kStop);
        }
        h.frozen = true; ++h.froze; ++h.holds[static_cast<int>(reason)];
    }

    // Where a controller that nobody sees is shown: it comes to a stop within moments, not at once.
    static V3 HeldAt(const Hand& h, V3* going = nullptr) {
        const double left = h.recent.empty() ? 0 : std::exp(-std::max(0.0, h.recent.back().t - h.held_t) / kStop);
        if (going) *going = h.back ? V3{} : h.held_going * left;
        return h.held + h.held_going * (kStop * (1 - left));
    }

    // How it was turned at t, a moment ago, from its motion sensor alone.
    static Quat LevelAt(const Hand& h, double t) {
        Quat q = h.level.now();
        for (size_t i = h.recent.size(); i-- > 1 && h.recent[i].t > t;)
            q = Unit(q * Around((h.recent[i].turn - h.level.drift()) * -(h.recent[i].t - std::max(t, h.recent[i - 1].t))));
        return q;
    }
    // Where to look for this controller, and how sure that is.
    static HandGuess GuessOf(const Hand& h, const Pose& room, double t, double now, bool afresh = false) {
        HandGuess g;
        g.up = room.Turn({ 0, 1, 0 });
        // While a hand moves, the pull is not only gravity: "up" from it is off by 5 to 10 degrees, and at first by more.
        const double most = h.level.since() < 5 ? 0.8 : 0.35;
        g.lean = h.sure && now - h.sure < 1 ? std::min(most, 0.09 + 0.02 * h.turned) : most;
        Pose at;
        g.afresh = afresh;
        const double gone = now - h.lost;
        if (h.lost > 0 && gone < 2) { g.spot = room(h.spot); g.gone = 0.1 + 0.6 * gone; }
        if (!afresh && h.sure && gone < 5) g.around = 0.15 + 0.03 * gone + 0.03 * h.turned;   // the motion sensor remembers for a while which way it points
        if (!afresh && h.placed && h.fusion.on() && gone < 1 && h.fusion.Guess(t, at)) {
            g.unseen = h.fusion.unseen();
            // Its speed is not known until it was seen a few times.
            g.stray = 0.005 + (h.good < 3 ? 3.0 : h.good < kSure ? 1.0 : 0.3) * g.unseen + 2 * g.unseen * g.unseen;
        } else {
            const Quat q = LevelAt(h, t);
            const V3 x = Turned(q, { 1, 0, 0 }), y = Turned(q, { 0, 1, 0 }), z = Turned(q, { 0, 0, 1 });
            at.r[0] = { x.x, y.x, z.x }; at.r[1] = { x.y, y.y, z.y }; at.r[2] = { x.z, y.z, z.z };
        }
        g.lights = room * at;
        return g;
    }
    // The same, if it leans another way than its motion sensor says.
    static void LeanTo(HandGuess& g, int way) {
        const bool near_ones = way < 6;
        const double angle = near_ones ? 0.55 : 1.05, where = 2 * 3.141592653589793 * (near_ones ? way / 6.0 : (way - 6) / 10.0);
        const V3 up = Unit(g.up), a = Unit(Cross(up, std::fabs(up.x) < 0.7 ? V3{ 1, 0, 0 } : V3{ 0, 1, 0 })), b = Cross(up, a);
        const Quat q = Around((a * std::cos(where) + b * std::sin(where)) * angle);
        Pose turned;
        V3 c[3];
        for (int k = 0; k < 3; ++k) c[k] = Turned(q, g.lights.Turn({ k == 0 ? 1.0 : 0, k == 1 ? 1.0 : 0, k == 2 ? 1.0 : 0 }));
        turned.r[0] = { c[0].x, c[1].x, c[2].x }; turned.r[1] = { c[0].y, c[1].y, c[2].y }; turned.r[2] = { c[0].z, c[1].z, c[2].z };
        turned.t = g.lights.t;
        g.lights = turned;
        g.afresh = true; g.lean = 0.35; g.around = 3.2; g.unseen = 1e9;
    }
    // How badly the lights explain the dots: misses in units of the usual half pixel, and lights that should show but do not.
    static double Doubt(const HandSight& s) { return s.pairs.size() * std::min(9.0, s.miss * s.miss / 0.25) + 4.0 * (s.expected - (int)s.pairs.size()); }

    // A stray dot can change the apparent ring size and pull depth in a single view.
    // Trim only when a majority agrees with the IMU prediction at exposure time.
    static void TrimRing(HandSight& s, const Pose& predicted, const Lens& lens, bool adjacent) {
        const double limit = adjacent ? 1.1 : 1.5;   // pixels
        int core = 0, kept = 0;
        double sum = 0;
        for (const Pair& pair : s.pairs) {
            const V3 point = predicted(pair.light);
            if (point.z <= 0.05) return;
            const double d = Dist(lens.Project(point), pair.dot);
            if (d < (adjacent ? limit : 0.75)) ++core;
            if (d <= limit) { ++kept; sum += d * d; }
        }
        const int count = (int)s.pairs.size();
        if (core * 2 <= count || kept == count || kept < 6 || kept < 0.6 * s.expected) return;
        for (size_t i = s.pairs.size(); i-- > 0;) {
            if (Dist(lens.Project(predicted(s.pairs[i].light)), s.pairs[i].dot) <= limit) continue;
            s.pairs.erase(s.pairs.begin() + i);
            s.dots.erase(s.dots.begin() + i);
        }
        s.miss = std::sqrt(sum / kept);
    }

    // When two tracked rings claim the same dots, check both predictions before
    // either hand can reserve them. Leave fresh searches and fast swings alone.
    void ValidateClaims(Eye& e, Stc* look, const Lens& lens, double t, double now,
                        const std::vector<char>& busy, std::vector<int>& order) {
        if (order.size() < 2) return;
        struct Claim {
            int index;
            HandGuess guess;
            Model lights;
            HandSight fit;
            bool checked = false;
            double error = 0;
        };
        std::vector<Claim> claims;
        Pose room;
        {
            std::lock_guard<std::mutex> guard(lock);
            room = Inverse(e.camera);
            for (int i : order) {
                const Hand& h = hands[i];
                if (!h.here || !h.placed || h.frozen || !h.level.ready() || !h.fusion.on() ||
                    h.good < kSure || h.fusion.unseen() > 0.08 || h.over >= h.fusion.sees()) continue;
                const Tracked pose = h.fusion.Now();
                if (Len(pose.going) > 1.5 || Len(pose.turning) > 4) continue;
                const auto guess = GuessOf(h, room, t, now);
                if (guess.unseen <= 0.08 && guess.lights.t.z >= 0.1)
                    claims.push_back({i, guess, h.body.lights, {}});
            }
        }
        // Score the original IMU prediction at the flash, before the optical fit
        // can move a candidate onto the other ring. Limit any one dot's influence.
        auto match = [&](Claim& c) {
            if (c.checked) return !c.fit.pairs.empty();
            c.checked = true;
            if (!StcHandNear(look, c.lights, c.guess, busy, c.fit) || c.fit.pairs.empty()) return false;
            for (const Pair& p : c.fit.pairs) {
                const V3 at = c.guess.lights(p.light);
                c.error += at.z > 0.05 ? std::min(10.0, Dist(lens.Project(at), p.dot)) : 10.0;
            }
            c.error /= c.fit.pairs.size();
            return true;
        };
        constexpr double maxPredictionError = 1.2; // pixels
        for (size_t j = 1; j < claims.size(); ++j) for (size_t i = 0; i < j; ++i) {
            Claim& a = claims[i];
            Claim& b = claims[j];
            if (Len(a.guess.lights.t - b.guess.lights.t) > 0.21 || !match(b)) continue;
            // A broad search must not take the dots of a ring that still fits its
            // predicted pose. Give that ring its normal validation pass first.
            if (!match(a)) {
                if (a.guess.unseen > 0.03 && b.fit.pairs.size() >= 6 &&
                    b.error < 0.8 && b.fit.miss < 0.8) {
                    auto first = std::find(order.begin(), order.end(), a.index);
                    auto second = std::find(order.begin(), order.end(), b.index);
                    if (first < second) std::iter_swap(first, second);
                }
                continue;
            }
            int shared = 0;
            for (int d : a.fit.dots)
                if (std::find(b.fit.dots.begin(), b.fit.dots.end(), d) != b.fit.dots.end()) ++shared;
            if (shared < 2 || b.fit.pairs.size() < 4 || b.error > maxPredictionError || b.fit.miss > 1.4) continue;

            // Only change priority when one order leaves both rings supported
            // and the other leaves fewer than four matches for the second hand.
            auto supported = [&](const Claim& first, const Claim& second) {
                auto used = busy;
                for (int d : first.fit.dots) used[d] = 1;
                HandSight fit;
                return StcHandNear(look, second.lights, second.guess, used, fit) && fit.pairs.size() >= 4;
            };
            if (!supported(b, a) || supported(a, b)) continue;
            auto first = std::find(order.begin(), order.end(), a.index);
            auto second = std::find(order.begin(), order.end(), b.index);
            if (first < second) std::iter_swap(first, second);
        }
    }

    // Two views can both follow the motion yet have slightly different pixel errors.
    // Preserve that track only while the motion filter and independent views support it.
    bool Supported(const Hand& h, int which) const {
        const double last = h.fusion.sees();
        if (h.blur >= 1.0 || h.over >= last) return false;
        const Tracked motion = h.fusion.Now();
        if (Len(motion.going) >= 2.0 || Len(motion.turning) >= 6.0) return false;
        int views = 0;
        bool fresh = false;
        for (const auto& eye : eyes) {
            const auto& fit = eye->ringFit[which];
            const double t = fit.flash;
            if (fit.misses >= kSure || t <= h.seen_t || t <= h.over || last - t >= 0.75) continue;
            // An older view can only support the same small area during a camera gap.
            if (last - t < kSure * kFlash) fresh = true;
            else if (Len(fit.at - motion.at) > 0.08) continue;
            ++views;
        }
        return fresh && views >= 2;
    }

    // Permit a slightly blurrier moving ring through a camera handoff while
    // the LEDs still agree with the IMU. Never use this for acquisition.
    static bool Handoff(const Hand& h, const HandSight& s, double t) {
        if (!h.placed || h.frozen || h.good < 4 * kSure || h.over >= t || h.blur >= 1.0 ||
            h.rest.other < 0 || t - h.rest.other >= 1.5 || s.pairs.size() < 5 ||
            s.miss >= 1.4 || h.fusion.miss() >= 1.75) return false;
        const Tracked motion = h.fusion.Now();
        const double speed = Len(motion.going);
        return speed >= 0.2 && speed < 1.25 && Len(motion.turning) < 3.0;
    }

    // Use the same point in the ring at the same flash in both cameras.
    // The filter already holds the orientation, so only center the bearing.
    void Align(Eye& e, int which, double t, const Lens& lens, const Pose& pose, const std::vector<Pair>& pairs) {
        if (eyes.size() < 2) return;
        V3 diff{};
        for (const Pair& p : pairs) {
            const V3 point = pose(p.light), ray = lens.Ray(p.dot);
            diff = diff + (ray * Dot(ray, point) - point);
        }
        const V3 direction = e.camera.Turn(Unit(pose.t + diff * (1.0 / pairs.size())));
        e.alignment.hand[which] = { t, direction };
        Eye& ref = *eyes.front();
        const auto& base = ref.alignment.hand[which];
        if (std::fabs(base.flash - t) > 0.001) return;
        for (const auto& eye : eyes) if (eye.get() != &ref && (&ref == &e || eye.get() == &e)) {
            const auto& same = eye->alignment.hand[which];
            if (std::fabs(same.flash - t) < 0.001)
                eye->alignment.observe(t, eye->camera.t - ref.camera.t, base.direction, same.direction);
        }
    }

    // ---- Tracking 3.0, see simple.h ----
    void Hands3(Eye& e, Stc* look, const Lens& lens, double t, double now) {
        std::lock_guard<std::mutex> guard(lock);
        std::vector<char> inUse = StcFree(look);
        const auto dots = StcCenters(look);
        // The one that was seen last is the surest, so it takes its dots first.
        int order[2] = { 0, 1 };
        if (hands[1].simple.flash() > hands[0].simple.flash()) std::swap(order[0], order[1]);
        for (const int which : order) {
            Hand& h = hands[which];
            if (!h.here || !h.level.ready()) continue;
            if (!h.simple.on()) h.simple.drift = h.level.drift();
            const Simple::View view{ Number(e), e.camera, lens, dots, inUse };
            const bool fits = h.simple.on() && h.simple.See(t, view);
            if (h.simple.on() && h.good >= kSure && h.over < t) {   // are the sensors where they are thought to be?
                const Simple::Shown is = h.simple.Show(0);
                Pose single;
                std::vector<Pair> pairs;
                if (Len(is.going) < 1.5 && Len(is.turning) < 6 && h.simple.Alone(t, view, single, pairs) && pairs.size() >= 6 && Refine(single, pairs, lens) < 0.8)
                    settle.Saw(which, Number(e), t, single, pairs, Turned(Fusion::Back(LevelAt(h, t)), { 0, 1, 0 }));
            }
            if (fits) {
                const Simple::Fit& mine = h.simple.fits().back();
                for (int d : mine.dots) inUse[d] = 1;
                ++h.used; ++h.good; h.miss += h.simple.miss(); h.lost = now; h.turned = 0;
                const Simple::Shown is = h.simple.Show(0);
                h.spot = is.at;
                if (h.good >= (h.shown ? kThaw : kSure)) { h.shown = true; h.frozen = h.stiff = false; }
                if (h.good >= kSure) {
                    h.level.Be(h.simple.turned(), h.simple.drifts()); h.sure = now; h.reeled = -1;
                    StcHandIs(look, mine.dots);
                }
                continue;
            }
            if (h.simple.on()) { ++h.refused; if (h.simple.unseen() < (h.good < kSure ? 0.04 : 0.1)) continue; }
            // Nobody knows where it is: look for it.
            const Pose room = Inverse(e.camera);
            HandSight found;
            h.placed = false;
            if (!StcHandSearch(look, h.body.lights, GuessOf(h, room, t, now, now - h.lost > 0.5), inUse, kSearch, found)) continue;
            if (const Hand& o = hands[1 - which]; o.here && !o.simple.on()) {   // or is it the other one? They are each other's mirror image
                std::vector<char> only(inUse.size(), 1);
                for (int d : found.dots) only[d] = 0;
                HandGuess g = GuessOf(o, room, t, now);
                g.around = 3.2;
                HandSight mirror;
                if (StcHandSearch(look, o.body.lights, g, only, kSearch, mirror) && Doubt(mirror) < Doubt(found) + 3) continue;
            }
            const Pose at = e.camera * found.pose;
            Hold3(h);
            // A ring of lights far away looks the same leaning either way, so how it leans comes from gravity.
            const V3 up = at.Turn(Turned(Fusion::Back(LevelAt(h, t)), { 0, 1, 0 }));
            const double believe = h.sure && now - h.sure < 1 ? 1.0 : h.reeled >= 0 ? 0.0 : h.level.since() < 5 ? 0.15 : 0.5;
            const Quat q = Unit(Around(Cross(up, { 0, 1, 0 }) * believe) * TurnOf(at.Turn({ 1, 0, 0 }), at.Turn({ 0, 1, 0 }), at.Turn({ 0, 0, 1 })));
            h.simple.Start(t, PlaceOf(e.camera, lens, found.pairs, q, at.t, false), q, {});
            h.good = 0; ++h.found; h.lost = now; h.turned = 0; h.spot = at.t;
            for (int d : found.dots) inUse[d] = 1;
        }
    }
    // Nobody sees it: it stays where it was last shown, and only turns.
    static void Hold3(Hand& h) {
        if (!h.shown || h.frozen) return;
        const Simple::Shown is = h.simple.Show(0);
        h.held = h.back ? h.spot : is.at; h.held_q = is.q; h.held_t = h.recent.empty() ? 0 : h.recent.back().t;
        h.held_going = h.back ? V3{} : is.going * std::min(1.0, kMostOut / std::max(1e-9, Len(is.going)));
        h.frozen = true; ++h.froze;
    }

    // Both controllers in the picture this sensor just processed.
    void Hands(Eye& e, Stc* look, const Lens& lens, double t, double now) {
        std::vector<char> busy;
        std::vector<int> order;
        {
            std::lock_guard<std::mutex> l(lock);
            for (int i = 0; i < kTrackedTouches; ++i) if (hands[i].here) {
                // Count pictures that fail to confirm the ring, not missing USB frames.
                if (e.ringFit[i].misses < kSure) ++e.ringFit[i].misses;
                order.push_back(i);
            }
            if (order.empty()) return;
            std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return hands[a].lost > hands[b].lost; });
        }
        busy = StcFree(look);
        ValidateClaims(e, look, lens, t, now, busy, order);
        bool in_it[kTrackedTouches] = { false, false };   // which of them were found in this picture
        for (const int which : order) {
            Hand& h = hands[which];
            HandGuess g, g2;
            Model lights_of, other_of;
            bool reeling = false, adjacentRing = false, confirm = false;
            const Pose room = Inverse(e.camera);
            {
                std::lock_guard<std::mutex> l(lock);
                if (!h.here || !h.level.ready()) continue;
                lights_of = h.body.lights;
                g = GuessOf(h, room, t, now, e.looks[which] % 4 == 3);   // what it was taken for before may have been wrong
                if (h.fusion.on() && h.placed && h.fusion.unseen() < 0.1) g = GuessOf(h, room, t, now);
                reeling = h.reeled >= 0 && now - h.lost < kLeanFor;
                // Near another ring, a sensor may see only a few lights during
                // handoff. Check proximity only to choose the validation rule.
                if (!reeling && h.placed && !h.frozen && h.good >= 4 * kSure && g.unseen < 0.08 &&
                    h.rest.other >= 0 && t - h.rest.other < 1.5) {
                    for (int i : order) if (i != which) {
                        const Hand& other = hands[i];
                        if (other.placed && !other.frozen && other.good >= kSure &&
                            std::fabs(t - other.rest.last) < 0.08 && Len(h.spot - other.spot) < 0.21) {
                            adjacentRing = true;
                            break;
                        }
                    }
                    // The other camera must have missed several flashes. Prefer
                    // normal two-view evidence whenever it is available. Allow
                    // one missed flash only for a measured gap in this camera.
                    const double fresh = (e.previousGap == now ? 2.5 : 1.5) * kFlash;
                    if (adjacentRing && t - h.rest.other >= 3 * kFlash && t - h.rest.other < 0.5 &&
                        t > h.trustedAt && h.trustedCamera == e.serial &&
                        t - h.trustedAt < fresh && h.over < h.trustedAt) {
                        const Tracked motion = h.fusion.Now();
                        const double speed = Len(motion.going);
                        confirm = speed >= 0.30 && speed < 1.0 && Len(motion.turning) < 3.0;
                    }
                }
                for (int i : order) if ((i % 2) != (which % 2) && !in_it[i]) {
                    const Hand& o = hands[i];
                    if (o.here && o.level.ready()) { other_of = o.body.lights; g2 = GuessOf(o, room, t, now); break; }
                }
            }
            HandSight s;
            const bool near_by = g.unseen < 1 && g.lights.t.z > 0.1 && StcHandNear(look, lights_of, g, busy, s, confirm);
            if (!near_by) ++e.looks[which];
            bool searched = !near_by && g.unseen > 0.03 && StcHandSearch(look, lights_of, g, busy, kSearch, s);
            if (!near_by && !searched && reeling) for (int k = 0; k < kLeansAtOnce && !searched; ++k) {
                HandGuess other = g;
                LeanTo(other, e.leans[which]++ % kLeans);
                searched = StcHandSearch(look, lights_of, other, busy, kSearch, s);
            }
            // The rings are nearly mirror images. Unless the other one is elsewhere in this picture, it must not fit here as well.
            if (searched && !other_of.empty()) {
                std::vector<char> rest(busy.size(), 1);
                for (int d : s.dots) rest[d] = 0;
                HandSight o;
                g2.around = 3.2;
                if (StcHandSearch(look, other_of, g2, rest, kSearch, o) && Doubt(o) < Doubt(s) + 3) searched = false;
            }
            // Another sensor has it, but this one does not see it where it should be: then one of them may have been moved.
            // Looking all over the picture tells where, but changes nothing about the controller itself.
            if (!near_by && !searched && g.unseen <= 0.03 && now - e.glanced > 0.1) {
                e.glanced = now;
                HandSight far_off;
                HandGuess anywhere = g;
                anywhere.unseen = 1; anywhere.stray = 0.3;
                if (StcHandSearch(look, lights_of, anywhere, busy, kSearch, far_off)) {
                    std::lock_guard<std::mutex> l(lock);
                    if (h.here && h.level.ready()) Glimpsed(e, which, h, far_off, t);
                }
            }
            if (!near_by && !searched) continue;
            std::unique_lock<std::mutex> l(lock);
            if (!h.here || !h.level.ready()) continue;
            Glimpsed(e, which, h, s, t);
            // When a slow-moving ring still fits one camera, do not let a contradictory
            // observation from the other camera pull the hand away and restart tracking.
            if (!h.trustedCamera.empty() && h.trustedCamera != e.serial && std::fabs(t - h.trustedAt) < 0.025 &&
                h.good >= kSure && h.placed && !h.frozen && h.fusion.on() &&
                h.over < h.trustedAt && Len(h.fusion.Now().going) < 0.5) {
                Pose expected;
                if (h.fusion.Guess(t, expected)) {
                    const Pose predicted = room * expected;
                    int outside = 0;
                    for (const Pair& pair : s.pairs) {
                        const V3 point = predicted(pair.light);
                        if (point.z <= 0.05 || Dist(lens.Project(point), pair.dot) > 1.5) ++outside;
                    }
                    if (outside * 2 > (int)s.pairs.size()) { ++h.conflicts; continue; }
                }
            }
            const bool recent = h.trustedCamera == e.serial && h.placed && h.good >= kSure && !h.frozen && !reeling &&
                h.fusion.on() && h.fusion.unseen() < 0.08 && h.over < h.fusion.sees();
            if (recent && near_by && s.pairs.size() >= 7 && s.miss > 0.5 && Len(h.fusion.Now().going) < 0.3) {
                // If the fit is deteriorating near another tracked ring, leave doubtful dots
                // available to the other hand instead of using them to estimate depth.
                bool adjacent = false;
                if (h.blur > 0.7 && s.miss > 0.85) for (int i : order) if (i != which) {
                    const Hand& other = hands[i];
                    Pose at;
                    if (!other.here || !other.placed || other.frozen || other.good < kSure ||
                        !other.fusion.on() || other.fusion.unseen() >= 0.08 || !other.fusion.Guess(t, at)) continue;
                    if (Len(room(at.t) - g.lights.t) < 0.16) { adjacent = true; break; }
                }
                TrimRing(s, g.lights, lens, adjacent);
            }
            RingRay ray;
            if (near_by && h.placed && !h.frozen && !reeling && h.good >= kSure && h.fusion.on() &&
                h.fusion.unseen() < 0.08 && h.over < h.fusion.sees() && !lights_of.empty() &&
                s.pairs.size() >= 6 && s.miss < 0.8 && Len(h.fusion.Now().going) < 1.0 &&
                Len(h.fusion.Now().turning) < 3.0) {
                // Project the same physical point in each view, not the centroid of the visible dots.
                V3 middle{};
                for (const Light& light : lights_of) middle = middle + light.pos;
                middle = middle * (1.0 / lights_of.size());
                const V3 estimate = s.pose(middle);
                if (estimate.z > 0.1) ray = { t, e.camera.t, e.camera.Turn(Unit(estimate)) };
                V3 center;
                // A third sensor can see this flash from a better angle than the second.
                // Use one valid pair only, preserving the two-camera path.
                bool paired = RingCenter(h.ray, ray, center);
                V3 alternate;
                if (RingCenter(h.priorRay, ray, alternate) &&
                    (!paired || std::fabs(Dot(h.priorRay.direction, ray.direction)) <
                                std::fabs(Dot(h.ray.direction, ray.direction))) &&
                    Len(room(alternate) - g.lights(middle)) < 0.025) {
                    center = alternate;
                    paired = true;
                }
                if (paired) {
                    const V3 local = room(center);
                    // Keep the IMU orientation. Do not feed the same observations to fusion twice.
                    if (Len(local - g.lights(middle)) < 0.025) {
                        for (Pair& pair : s.pairs) {
                            const V3 point = local + g.lights.Turn(pair.light - middle);
                            const double off = Dist(lens.Project(point), pair.dot);
                            if (off > 1.2) pair.weight *= 1.2 / off;
                        }
                    }
                }
            }
            if (h.fusion.on() && h.placed && h.fusion.See(t, e.camera, lens, s.pairs)) {
                h.rest.observe(t, e.camera.t);
                h.priorRay = h.ray;
                h.ray = ray;
                ++h.used; ++h.good; if (h.good >= kThaw) Thaw(h); h.miss += h.fusion.miss();
                if (h.good >= kSure && h.fusion.miss() < 1.0 && t >= h.trustedAt) {
                    h.trustedCamera = e.serial; h.trustedAt = t;
                }
                const Tracked motion = h.fusion.Now();
                h.lost = now; h.turned = 0; h.spot = motion.at;
                if (near_by && !reeling && h.good >= kSure && !h.frozen && s.pairs.size() >= 6 &&
                    s.miss < 0.8 && h.fusion.miss() < 1.25 && Len(motion.going) < 1.25 && Len(motion.turning) < 3.0) {
                    Pose accepted;
                    if (h.fusion.Guess(t, accepted)) Align(e, which, t, lens, room * accepted, s.pairs);
                }
                if (h.rest.last - h.rest.other < 0.06 || reeling || h.over >= t ||
                    Len(motion.going) > 1.6 || Len(motion.turning) > 5) h.parallax.release();
                else if (Len(motion.going) > 0.45 || Len(motion.turning) > 2.0) h.parallax.slow = {};
                // Only check a fresh single-camera lock. A second view or an
                // established track is a better reference than apparent size.
                if (h.rest.other >= 0 || t - h.seen_t > 1.5 || reeling || h.over >= t ||
                    Len(motion.going) > 1.8 || Len(motion.turning) > 14 ||
                    Len(motion.at - h.fusion.Raw().at) > 0.020 || h.fusion.calm()) h.depth.clear();
                else if (near_by && !h.frozen && h.good >= kSure && t >= h.rest.last && s.miss < 0.75)
                    h.depth.observe(t, e.camera, lens, s.pairs, h.fusion);
                // Allow a little motion blur only when most of a moving ring fits.
                const bool movingRing = s.pairs.size() >= 8 && Len(motion.going) >= 0.5;
                if (near_by && s.pairs.size() >= 6 && s.miss < (movingRing ? 1.2 : 1.0) &&
                    h.fusion.miss() < 1.5)
                    e.ringFit[which] = { t, h.spot, 0 };
                if (h.good >= kSure && t > h.reeled) h.reeled = -1;
                if (h.good >= kSure) { h.level.Be(h.fusion.Now().q, h.fusion.drift()); h.sure = now; }
            } else {
                if (near_by) {
                    ++h.refused;
                    if (h.fusion.refused() > (h.good < kSure ? 3 : kRefused)) { h.placed = false; h.good = 0; }
                    // It is right there, but not where it was thought to be: then it flew off, and starts over at once.
                    if (h.fusion.refused() >= 2) {
                        l.unlock();
                        searched = StcHandSearch(look, lights_of, g, busy, kSearch, s) && s.pairs.size() >= 7 && s.miss < 0.8;
                        l.lock();
                        if (!h.here) continue;
                    }
                }
                if (!searched) continue;
                // A rejected search in another view can restart a good track at the wrong depth.
                // Only accepted pictures extend this window. Keep normal recovery for fast swings.
                if (h.placed && !h.frozen && !reeling && h.good >= kSure && h.fusion.on() &&
                    Len(h.rest.camera - e.camera.t) > kOther && h.rest.last > h.over &&
                    std::fabs(t - h.rest.last) < 0.125 && Len(h.fusion.Now().going) < 2.0 &&
                    Len(h.fusion.Now().turning) < 6.0) { ++h.conflicts; continue; }
                // A broad search can find the other ring. If fusion rejected it,
                // let the camera that just tracked this hand confirm one more flash.
                if (adjacentRing && h.placed && !h.frozen && !reeling && h.good >= 4 * kSure &&
                    h.trustedCamera != e.serial && h.trustedAt > h.over && h.blur < 0.75 &&
                    std::fabs(t - h.trustedAt) < 0.025 && h.fusion.refused() <= 1 &&
                    h.fusion.unseen() < 0.060) {
                    const Tracked motion = h.fusion.Now();
                    if (Len(motion.going) < 1.5 && Len(motion.turning) < 5) continue;
                }
                // A fresh search can match the wrong depth after a single missed frame.
                // Let the IMU bridge a brief disagreement, then allow normal recovery.
                if (recent && h.placed) {
                    Pose expected;
                    if (h.fusion.Guess(t, expected) && Len((room * expected).t - s.pose.t) > 0.12) continue;
                }
                // After repeated gaps a camera can return a ring assembled from different
                // flashes. If its broad search failed the motion filter, keep the established
                // track briefly. Only accepted observations refresh this deadline.
                if (!near_by && e.previousGap >= 0 && now - e.previousGap < 0.5 &&
                    h.placed && !h.frozen && !reeling && h.good >= kThaw && h.fusion.on() &&
                    h.over < h.fusion.sees() && h.fusion.refused() <= 1 && h.fusion.unseen() < 0.16) {
                    const Tracked motion = h.fusion.Now();
                    if (Len(motion.going) < 2.0 && Len(motion.turning) < 6.0) continue;
                }
                Begin(h, e, lens, t, s, now);
                h.lost = now; h.turned = 0;
            }
            for (int d : s.dots) busy[d] = 1;
            // The right lights fit within half a pixel. Always worse: then it is something else, the other controller perhaps.
            h.blur = h.good < 2 ? s.miss : h.blur + (s.miss - h.blur) * 0.06;
            if (h.good > 15 && h.blur > 0.85 && (!near_by || reeling ||
                !(Supported(h, which) || (adjacentRing && Handoff(h, s, t))))) {
                ++h.poorFit; h.placed = false; h.good = 0;
            }
            in_it[which] = h.good >= kSure;
            if (h.good >= kSure) StcHandIs(look, s.dots);
        }
        // Recheck depth throughout play, including after the first sensor
        // changes. Search only after both controllers have reserved their dots.
        // With two unresolved hands the same free dots could support either.
        if (std::count_if(order.begin(), order.end(), [&](int i) { return !in_it[i]; }) != 1) return;
        for (int which : order) if (!in_it[which]) {
            std::unique_lock<std::mutex> guard(lock);
            Hand& h = hands[which];
            if (!h.here || !h.placed || h.frozen || !h.fusion.on() || h.good < kSure ||
                h.over >= h.fusion.sees() || h.fusion.unseen() > 0.070 ||
                h.rest.last < 0 || std::fabs(t - h.rest.last) > 0.025 ||
                h.rest.last - h.rest.other < 0.12 || Len(h.rest.camera - e.camera.t) < 0.1 ||
                t - h.seen_t < 1.5 ||
                Len(h.depth.offset) > 0.001) continue;
            const Tracked motion = h.fusion.Now();
            if (Len(motion.going) > 1.25 || Len(motion.turning) > 3.0) continue;
            Pose world;
            if (!h.fusion.Guess(t, world)) continue;
            const Pose room = Inverse(e.camera);
            const V3 source = h.rest.camera, axis = Unit(world.t - source);
            const bool slow = Len(motion.going) <= 0.45 && Len(motion.turning) <= 2.0;
            if (!slow && (h.rest.last - h.rest.other < 1.5 || h.rest.trust > 0.25 || h.fusion.calm())) continue;
            if (slow) {
                // Apply a first-order pointing correction only to this depth
                // search. Never feed the result back into the alignment fit.
                for (const auto& eye : eyes) if (Len(eye->camera.t - source) < kOther) {
                    world.t = world.t + Cross(eye->alignment.at(t), world.t - source);
                    break;
                }
                world.t = world.t - Cross(e.alignment.at(t), world.t - e.camera.t);
            }
            const Model ringLights = h.body.lights;
            const double start = h.seen_t;
            guard.unlock();
            double delta = 0;
            std::optional<double> strong;
            const bool valid = StcHandRange(look, ringLights, room * world, room.Turn(axis), busy, delta, slow ? &strong : nullptr);
            if (!valid && !strong) continue;
            guard.lock();
            if (h.here && h.placed && !h.frozen && h.seen_t == start && h.fusion.on() &&
                h.rest.last - h.rest.other >= 0.12 && h.over < h.fusion.sees() &&
                Len(h.rest.camera - source) < kOther && std::fabs(t - h.rest.last) <= 0.025)
            {
                // A controller already at rest must not start sliding to a
                // new depth. It can continue to confirm an existing estimate.
                const bool still = h.fusion.calm() || (Len(motion.going) < 0.04 && Len(motion.turning) < 0.05);
                if (strong && (!still || h.parallax.slow.accepted >= 0))
                    h.parallax.slow.observe(t, source, e.camera.t, axis, *strong, Len(motion.going));
                if (valid && h.rest.trust <= 0.25 && !h.fusion.calm() && h.rest.last - h.rest.other >= 1.5)
                    h.parallax.observe(t, source, e.camera.t, axis, delta, Len(motion.going));
            }
        }
    }

    // Seen for sure again: go on from there, and glide to it instead of leaping.
    static void Thaw(Hand& h) {
        if (h.shown && h.frozen) h.fusion.Glide(HeldAt(h));
        h.shown = true; h.frozen = h.stiff = false;
    }

    // A controller was found at the flash at t: the filter starts there and catches up with the motion since.
    void Begin(Hand& h, const Eye& e, const Lens& lens, double t, const HandSight& s, double now) {
        const Pose room = e.camera * s.pose;
        const Quat q = TurnOf(room.Turn({ 1, 0, 0 }), room.Turn({ 0, 1, 0 }), room.Turn({ 0, 0, 1 }));
        // Leaning comes from its motion sensor if the pictures put that right just now, else half from each. Right after it
        // started, in the middle of a swing perhaps, the motion sensor hardly knows.
        const bool young = h.reeled >= 0 || (h.level.since() < 5 && !(h.sure && now - h.sure < 1));
        const V3 leaning = room.Turn(Turned(Fusion::Back(LevelAt(h, t)), { 0, 1, 0 })), axis = Cross(leaning, { 0, 1, 0 }) * (young ? h.reeled >= 0 ? 0.0 : 0.15 : h.sure && now - h.sure < 1 ? 1.0 : 0.5);
        const Quat level_q = Unit(Around(axis) * q);
        const V3 at = PlaceOf(e.camera, lens, s.pairs, level_q, room.t, false), here = at + Turned(level_q, h.body.imu);
        const double since = t - h.seen_t;
        V3 going;
        if (h.seen_t > 0 && since > 0.01 && since < 0.12) going = (here - h.seen_at) * (1 / since);
        if (Len(going) > 8) going = {};
        h.seen_at = here; h.seen_t = t;
        Freeze(h, Hold::Reacquire);   // until more pictures say so
        h.trustedCamera.clear(); h.trustedAt = -1;
        h.parallax = {}; h.depth = {}; h.rest = {}; h.ray = {}; h.priorRay = {};
        h.fusion.Begin(t, at, level_q, h.level.drift(), going);
        for (const Hand::Sample& m : h.recent) h.fusion.Move(m.t, m.push, m.turn, m.over);
        h.placed = h.fusion.on();
        if (h.placed && young && s.pairs.size() >= 8 && s.miss < 0.6) h.level.Be(h.fusion.Now().q, h.level.drift());
        h.good = 0;
        ++h.found;
    }

    void See(Eye& e, const Lens& lens, const Sight& s, double t) {
        std::lock_guard<std::mutex> l(lock);
        if (!(session & 1)) return;
        if (joint ? head.on() && head_refused > kRefused : fusion.on() && fusion.refused() > kRefused) { Say("cv1: lost the headset, looking for it again\n"); fusion.Stop(); head.Stop(); }
        if (joint ? !head.on() : !fusion.on()) {
            if (s.step < 0 || s.pairs.size() < 8 || s.miss > 0.9 || !level_known) return;
            const Pose room = e.camera * s.pose;
            const V3 up = Turned(Fusion::Back(level), { 0, 1, 0 });
            const V3 leaning = room.Turn({ -up.x, up.y, -up.z }), axis = Cross(leaning, { 0, 1, 0 });
            if (Between(leaning, V3{ 0, 1, 0 }) > kStray) return;
            // A little leaning is nearly invisible to a sensor, so that comes from gravity, and the place is what fits with it.
            const Quat q = Unit(Around(axis) * TurnOf(room));
            const V3 at = PlaceOf(e.camera, lens, s.pairs, q, room.t);
            if (joint) { head.drift = drift; head.Start(time, at, q, {}); head_refused = 0; }
            else fusion.Begin(time, at, q, drift);
            Say("cv1: sensor %s found the headset, %.2f m away\n", e.serial.c_str(), Len(s.pose.t));
            return;
        }
        if (level_known && !s.rear && s.pairs.size() >= 6 && s.miss < 1) settle.Saw(Settle::kHeadset, Number(e), t, s.pose, s.pairs, FromLights(Turned(Fusion::Back(level), { 0, 1, 0 })));
        if (joint) {
            Simple::View view{ Number(e), e.camera, lens };
            view.known = s.pairs;
            for (Pair& p : view.known) p.light = FromLights(p.light);
            if (head.See(t, std::move(view))) { ++e.used; e.miss += head.miss(); head_refused = 0; }
            else { ++e.refused; ++head_refused; }
            return;
        }
        if (fusion.See(t, e.camera, lens, s.pairs)) { ++e.used; e.miss += fusion.miss(); }
        else ++e.refused;
    }

    template <class Done> void Picture(Eye& e, Stc* look, const Lens& lens, const unsigned char* gray, double now, Done done) {
        std::shared_lock<std::shared_mutex> active(pipeline);
        Pose near_by;
        Settle::Task job;
        bool due = false;
        { std::lock_guard<std::mutex> l(lock); e.lens = lens; Glide(e); due = alone && DueNow(job); }
        if (due) { const Settle::Answer a = Settle::Work(std::move(job)); std::lock_guard<std::mutex> l(lock); Settled(a); }
        const bool uncertain = e.UncertainFrame(now);
        const bool expected = Expect(e, now, near_by);
        Sight s;
        const bool found = StcSight(look, gray, s, expected ? &near_by : nullptr);
        std::vector<Lines::Bright> spots;
        if (joint) spots = e.finder.Look(gray, 1280, 960, 48);
        done();
        double t = 0;
        { std::lock_guard<std::mutex> l(lock); if (!(session & 1) || !FlashOf(e, s.step, now - offset, t)) return;
          if (joint) BaseCare(); }
        if (joint) both.Take(Number(e), t, std::move(spots));
        if (found && s.pairs.size() >= (s.step < 0 ? 6u : 4u) && s.miss < 1.5) See(e, lens, s, t);
        if (!uncertain) {
            if (joint) Hands3(e, look, lens, t, now);
            else Hands(e, look, lens, t, now);
        }
    }

    // Pictures of one sensor, for as long as it runs. If it is unplugged, busy or drops out, again and again.
    void Watch(Eye* e) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        std::string trouble;
        while (!quit) {
            int mine = 0;
            Model model;
            unsigned char id[5];
            { std::lock_guard<std::mutex> l(lock); mine = session; model = lights; std::copy(radio, radio + 5, id); }
            std::wstring path;
            if (mine & 1) for (const std::wstring& p : FindSensorPaths()) if (Serial(p) == e->serial) path = p;
            if (!path.empty()) try {
                Device dev(path);
                struct Stopper { Device& d; ~Stopper() { d.Stop(); } } stopper{ dev };
                dev.Start();
                std::unique_ptr<Stc, decltype(&StcClose)> look(StcWith(model), &StcClose);
                const Bytes glass = dev.LensData();
                StcLens(look.get(), glass.data());
                int number = 0;
                while (eyes[number].get() != e) ++number;
                if (tape.on()) { std::vector<uint8_t> all(32 + glass.size()); std::memcpy(all.data(), e->serial.c_str(), std::min<size_t>(31, e->serial.size())); std::copy(glass.begin(), glass.end(), all.begin() + 32); tape.Put('L', number, Now(), all.data(), all.size()); }
                const Lens lens = StcLensOf(look.get());
                dev.Synced(id);
                { std::lock_guard<std::mutex> l(lock); e->learned = false; e->lates.clear(); e->late = kLate; }
                double last = Now();
                bool first = true;
                for (;;) {
                    bool check = false;
                    {
                        std::lock_guard<std::mutex> l(lock);
                        if (quit || session != mine) break;
                        if (last >= nextModeCheck) { nextModeCheck = last + 0.5; check = true; }
                    }
                    if (check) ReadMode();
                    const BYTE* gray = dev.Next(100);
                    const double now = gray ? dev.came() : Now();
                    if (!gray) {
                        if (now - last > 3) throw SensorError("hears no flashes from the headset", CV1_NO_PICTURE, 0);
                        continue;
                    }
                    last = now;
                    { std::lock_guard<std::mutex> l(lock); e->picture = now; }
                    if (first) { first = false; trouble.clear(); std::lock_guard<std::mutex> l(lock); Say("cv1: sensor %s is watching\n", e->serial.c_str()); }
                    tape.Picture(number, now, gray, 1280, 960);
                    Picture(*e, look.get(), lens, gray, now, [&] {
                        RoomFeed::Offer(e->serial, gray, now, lens);
                        dev.Release();
                    });
                }
                try { dev.Free(); } catch (const SensorError&) {}
            } catch (const SensorError& x) {
                if (trouble != x.what()) { trouble = x.what(); std::lock_guard<std::mutex> l(lock); Say("cv1: sensor %s: %s\n", e->serial.c_str(), x.what()); }
            }
            for (int i = 0; i < 50 && !quit; ++i) Sleep(20);
        }
    }
};

Tracker::Tracker() : in_(std::make_unique<Inside>()) { in_->log = &log; }
Tracker::~Tracker() { Stop(); }
bool Tracker::on() const { return in_->running; }

bool Tracker::Possible(const std::wstring& file) {
    const std::vector<Layout> known = LoadLayouts(file);
    if (known.empty()) return false;
    for (const std::wstring& p : FindSensorPaths()) for (const Placed& s : known[0].sensors) if (Serial(p) == s.serial) return true;
    return false;
}

void Tracker::Start(const std::wstring& file) {
    if (in_->running) return;
    const std::vector<Layout> known = LoadLayouts(file);
    if (known.empty()) return;
    in_->modePath = file.substr(0, file.find_last_of(L"\\/") + 1) + L"controller-tracking.txt";
    in_->joint = false;
    in_->nextModeCheck = 0;
    in_->taken = CreateEventW(nullptr, TRUE, FALSE, kSensorsTaken);
    in_->quit = false;
    in_->tape.Open(file.substr(0, file.find_last_of(L"\\/") + 1));
    in_->running = true;
    in_->eyes.clear();
    for (const Placed& s : known[0].sensors) {
        auto e = std::make_unique<Inside::Eye>();
        e->serial = s.serial; e->camera = s.pose;
        in_->eyes.push_back(std::move(e));
    }
    in_->ConfigureTrial(known[0], file.substr(0, file.find_last_of(L"\\/")+1) + L"optical-trial.txt");
    in_->ReadMode();
    in_->Say("cv1: places of %d sensors, from %s\n", (int)in_->eyes.size(), known[0].when.c_str());
    in_->places = file;
    in_->layout = known[0];
    for (size_t i = 0; i < in_->eyes.size(); ++i) in_->layout.sensors[i].pose = in_->eyes[i]->camera;
    in_->settle.Forget(); in_->tried = -1;
    for (auto& e : in_->eyes) e->thread = std::thread(&Inside::Watch, in_.get(), e.get());
    in_->settler = std::thread(&Inside::KeepSettled, in_.get());
}

void Tracker::Stop() {
    if (!in_->running) return;
    in_->quit = true;
    for (auto& e : in_->eyes) e->thread.join();
    if (in_->settler.joinable()) in_->settler.join();
    std::lock_guard<std::mutex> l(in_->lock);
    in_->eyes.clear();
    in_->tape.Close();
    in_->fusion.Stop(); in_->head.Forget(); in_->both.Stop();
    in_->running = false;
    if (in_->taken) CloseHandle(in_->taken);
    in_->taken = nullptr;
}

void Tracker::Begin(const std::vector<Light>& lights, const unsigned char radio[5], const ImuCalibration& factory) {
    std::lock_guard<std::mutex> l(in_->lock);
    in_->lights = lights;
    std::copy(radio, radio + 5, in_->radio);
    in_->factory = factory;
    if (in_->tape.on()) {
        in_->tape.Put('c', 0, Now(), &factory, sizeof(factory));
        std::vector<double> all;
        for (const Light& o : lights) for (double v : { o.pos.x, o.pos.y, o.pos.z, o.facing.x, o.facing.y, o.facing.z, (double)o.code }) all.push_back(v);
        in_->tape.Put('M', 0, Now(), all.data(), all.size() * 8);
    }
    in_->fusion.Stop(); in_->head.Forget(); in_->both.Stop();
    in_->flashes.clear();
    in_->flash_count = -1;
    in_->clocked = false;
    in_->time = 0;
    in_->session = in_->session + 1 | 1;
}

void Tracker::End() {
    std::lock_guard<std::mutex> l(in_->lock);
    in_->session = in_->session + 1 & ~1;
    in_->fusion.Stop(); in_->head.Forget(); in_->both.Stop();
}

void Tracker::Report(const uint8_t* report, const Turning& turning) { in_->Take(report, turning, Now()); }

Tracker::Where Tracker::now() const {
    std::lock_guard<std::mutex> l(in_->lock);
    Where w;
    if (in_->joint) {
        if (const Base::Where b = in_->both.Now(); b.known) {
            Pose p;
            for (int i = 0; i < 3; ++i) p.r[i] = { b.q.row[i].x, b.q.row[i].y, b.q.row[i].z };
            w.known = true;
            w.q = TurnOf(p);
            w.at = { b.at.x, b.at.y, b.at.z }; w.going = { b.going.x, b.going.y, b.going.z }; w.turning = FromLights({ b.turning.x, b.turning.y, b.turning.z });
            w.unseen = in_->time - b.t;
            return w;
        }
        if (!in_->head.on()) return w;   // until its first answer
        const Simple::Shown s = in_->head.Show(0);
        w.known = true;
        w.at = s.at; w.going = s.going; w.turning = s.turning; w.q = s.q;
        w.unseen = in_->head.unseen();
        return w;
    }
    if (!in_->fusion.on()) return w;
    const Tracked t = in_->fusion.Now();
    w.known = true;
    w.at = t.at; w.going = t.going; w.turning = t.turning; w.q = t.q;
    w.unseen = in_->fusion.unseen();
    return w;
}

void Tracker::HandHere(int hand, const TouchBody& body) {
    std::lock_guard<std::mutex> l(in_->lock);
    Inside::Hand& h = in_->hands[hand];
    h = Inside::Hand();
    h.body = body;
    Followed what;
    what.arm = body.imu;
    what.headset = false;
    what.most_push = what.jolt = 1e9;   // measures up to 16 g, so taps do not fool it. Hard swings reach that, and must not be taken for a tap
    what.push_noise = 0.03; what.turn_noise = 0.002;
    what.push_share = 0.003; what.turn_share = 0.0015;
    what.rest_speed = 2;
    what.start_speed = 1.5; what.start_lean = 0.1;
    h.fusion = Fusion(what);
    h.simple.lights = body.lights; h.simple.imu = body.imu;
    h.level.hand = true;
    h.here = true;
}
void Tracker::InvalidateTouchPoses() {
    std::lock_guard<std::mutex> l(in_->lock);
    // Keep factory data, but require a new optical fix after another tracker owned the cameras.
    for (int i = 0; i < 2; ++i) in_->hands[i].shown = false;
}
void Tracker::HandGone(int hand) { std::lock_guard<std::mutex> l(in_->lock); in_->hands[hand] = Inside::Hand(); }
void Tracker::HandSays(int hand, const uint8_t* message) { in_->HandSays(in_->hands[hand], message, Now()); }

Tracker::Where Tracker::hand(int hand) const {
    std::lock_guard<std::mutex> l(in_->lock);
    const Inside::Hand& h = in_->hands[hand];
    Where w;
    if (in_->joint) {
        if (!h.here || !h.shown || (!h.simple.on() && !h.frozen)) return w;
        w.known = true;
        if (h.frozen) { w.at = Inside::HeldAt(h, &w.going); w.frozen = true; w.unseen = 1; w.q = h.level.now(); w.turning = h.level.speed(); return w; }
        const Simple::Shown s = h.simple.Show(kHalfWay);
        w.at = s.at; w.going = s.going; w.turning = s.turning; w.q = s.q; w.unseen = h.simple.unseen();
        return w;
    }
    if (!h.here || !h.shown || (!h.fusion.on() && !h.frozen)) return w;
    w.known = true;
    if (h.frozen) {
        w.at = Inside::HeldAt(h, &w.going); w.frozen = true; w.unseen = h.fusion.on() ? h.fusion.unseen() : 1;
        w.q = h.stiff ? h.held_q : h.fusion.on() ? h.fusion.Now().q : h.level.now();
        if (!h.stiff && h.fusion.on()) w.turning = h.fusion.Now().turning;
        return w;
    }
    const Tracked t = h.fusion.Soon(kHalfWay);
    w.at = t.at; w.going = t.going; w.turning = t.turning; w.q = t.q;
    h.rest.apply(w.at, w.going, w.turning);
    w.at = w.at + h.depth.offset + h.parallax.offset;
    w.unseen = h.fusion.unseen();
    return w;
}

std::vector<Tracker::Eye> Tracker::sensors() const {
    std::lock_guard<std::mutex> l(in_->lock);
    std::vector<Eye> all;
    for (const auto& e : in_->eyes)
        all.push_back({ e->serial, e->camera.t, TurnOf(e->camera.Turn({ 1, 0, 0 }), e->camera.Turn({ 0, -1, 0 }), e->camera.Turn({ 0, 0, -1 })), Now() - e->picture < 1 });
    return all;
}
