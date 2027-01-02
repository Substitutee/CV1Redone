// fusion.h - where the headset is and how it is turned: from its motion sensor, a thousand times a second, put right by
// the lights that the sensors see.
//
// A Kalman filter that keeps its own errors. Pictures arrive some 20 to 30 ms after their flash, so it goes back to that
// moment, puts it right, and works through the motion since then again. Every light of every sensor counts by itself, so
// any number of sensors will do, and a few lights still help when they are too few to tell a place from.
#pragma once
#include "imu.h"
#include "pose.h"
#include <deque>
#include <memory>

// The headset as the motion sensor has it: x right, y up, z back, from the middle between the eyes. The lights are
// written down with x and z the other way round, from the same point.
inline V3 FromLights(V3 p) { return { -p.x, p.y, -p.z }; }

// What is followed: the headset, or a controller. Its lights and its motion sensor are written down in the same way there.
struct Followed {
    V3 arm = FromLights({ -0.0166, 0.0345, 0.0331 });   // from its middle to the motion sensor
    bool headset = true;                                 // the lights are turned half round
    double most_push = 38, jolt = 12;                    // a tap: m/s2, and m/s2 from one sample to the next
    double push_noise = 0.01, turn_noise = 0.0007;
    double push_share = 0, turn_share = 0;              // and this much more for how hard it is pushed and turned
    double rest_speed = 0.25;                            // m/s: once nobody sees it, it is taken to be about this slow
    double start_speed = 0.5, start_lean = 0.015;        // how far off the start may be: m/s, radians
    V3 Light(V3 p) const { return headset ? FromLights(p) : p; }
};

struct Tracked {
    V3 at, going, turning;   // of the eyes, in the room; turning as the headset has it, in radians a second
    Quat q;
};

class Fusion {
public:
    explicit Fusion(const Followed& what = {}) : what_(what), arm_(what.arm) {}
    bool on() const { return on_; }
    double now() const { return on_ ? past_.back().t : 0; }
    double unseen() const { return on_ ? past_.back().t - seen_ : 1e9; }   // seconds since the last picture that helped
    double miss() const { return miss_; }                                  // pixels, of the last picture before it was used
    V3 drift() const { return past_.empty() ? V3{} : past_.back().s.gyro; }
    V3 push_error() const { return past_.empty() ? V3{} : past_.back().s.push; }
    void tilt(double& x, double& z) const { x = z = 0; if (on_) { x = past_.back().s.tilt[0]; z = past_.back().s.tilt[1]; } }
    unsigned jointCount() const { return jointCount_; }
    void clearPair() { canPair_ = false; }
    void Stop() {
        if (on_) {
            const Step& s = past_.back();
            learned_ = s.s;
            for (int i = 0; i < 3; ++i) if (s.over & 4 << i) Axis(learned_.push, i) = s.usual[i];
        } on_ = false; past_.clear(); pictures_.clear(); slip_ = {}; twist_ = {}; glides_ = false; }

    // Starts from a place and a turn (of the eyes, in the room).
    void Begin(double t, V3 at, Quat q, V3 drift, V3 going = {}) {
        on_ = true;
        past_.clear(); pictures_.clear();
        slip_ = {}; twist_ = {}; glides_ = false;
        Step s;
        s.t = t;
        s.s.q = q;
        s.s.p = at + Turned(q, arm_);
        s.s.v = going;
        s.s.gyro = drift;
        s.s.push = learned_.push; s.s.tilt[0] = learned_.tilt[0]; s.s.tilt[1] = learned_.tilt[1];
        const double wide[] = { 0.03, what_.start_speed, 0.05, 0.01, 0.15 };
        for (int i = 0; i < 15; ++i) s.P[i][i] = wide[i / 3] * wide[i / 3];
        s.P[6][6] = s.P[8][8] = what_.start_lean * what_.start_lean;   // which way is up is known from gravity
        s.P[15][15] = s.P[16][16] = 0.02 * 0.02;
        past_.push_back(s);
        seen_ = t;
        refused_ = 0;
        summed_ = blocks_ = 0; calm_ = false; jolted_ = t - 1; last_push_ = usual_push_ = Turned(Back(q), { 0, 9.80665, 0 }); sum_push_ = sum_turn_ = {};
    }

    // One sample of the motion sensor. t in seconds, on the headset's clock.
    // over: it was pushed (1) or turned (2) harder than it can measure, so the pictures are believed about that instead.
    // 4, 8, 16: which of its axes were pushed that hard.
    void Move(double t, V3 push, V3 turn, int over = 0) {
        if (!on_ || t <= past_.back().t) return;
        const double gap = t - past_.back().t;
        if (gap > 0.1) { Stop(); return; }
        // Lying still? Then averages of 20 samples hardly differ for a third of a second; on a head they always do.
        sum_push_ = sum_push_ + push; sum_turn_ = sum_turn_ + turn;
        if (++summed_ == 20) {
            rest_[blocks_++ % kBlocks] = { sum_push_ * 0.05, sum_turn_ * 0.05 };
            sum_push_ = sum_turn_ = {};
            summed_ = 0;
            V3 p, r;
            for (const Rest& b : rest_) { p = p + b.push * (1.0 / kBlocks); r = r + b.turn * (1.0 / kBlocks); }
            calm_ = blocks_ >= kBlocks && Len(r - past_.back().s.gyro) < 0.012;
            for (const Rest& b : rest_) calm_ = calm_ && Len(b.push - p) < 0.12 && Len(b.turn - r) < 0.012;
        }
        // A tap on the shell is a jolt beyond the 4 g this sensor can measure. The cut-off peaks would add up to a headset
        // that flies away, while it hardly moved: so what was usual just before counts for that moment, and the pictures
        // are believed about the speed again.
        const double top = std::max({ std::fabs(push.x), std::fabs(push.y), std::fabs(push.z) });
        if (top > what_.most_push || Len(push - last_push_) > what_.jolt) jolted_ = t;
        last_push_ = push;
        const bool jolt = t - jolted_ < kJoltLasts;
        if (jolt) push = usual_push_;
        else usual_push_ = usual_push_ + (push - usual_push_) * std::min(1.0, gap / 0.01);
        Step next;
        next.calm = calm_ && t - jolted_ > 0.3;
        next.jolt = jolt; next.over = over;
        Forward(past_.back(), next, t, push, turn);
        past_.push_back(next);
        while (past_.size() > 200) past_.pop_front();
        const double fade = std::exp(-gap / 0.05);   // corrections come in gently; that does not hold back the motion itself
        slip_ = slip_ * fade; twist_ = twist_ * fade;
        if (Len(slip_) < 0.004) glides_ = false;
    }

    // One picture of one sensor: which light was where. camera: from that sensor to the room. False if it does not fit.
    bool See(double t, const Pose& camera, const Lens& lens, const std::vector<Pair>& pairs, bool joint = false, const std::vector<Pair>* refit = nullptr) {
        if (!on_ || pairs.size() < 3 || t < past_.front().t || t > past_.back().t + 0.002) return false;
        size_t i = past_.size() - 1;
        while (i > 0 && past_[i].t > t) --i;
        if (i + 1 < past_.size() && past_[i + 1].t - t < t - past_[i].t) ++i;
        const Tracked was = Raw();
        Step fixed = past_[i];
        // Never wait for a second view. Replace the latest single update only
        // when both cameras observed the very same controller flash.
        const bool eligible = joint && !what_.headset && pairs.size() >= 4;
        bool merged = false;
        if (refit && eligible && canPair_ && !pictures_.empty()) {
            Picture first = pictures_.back();
            first.pairs = *refit;
            if (first.step == fixed.t && first.t == t && Len(first.camera.t - camera.t) > 0.01) {
                fixed = prior_;
                merged = Correct(fixed, t - fixed.t, camera, lens, pairs, &first);
                if (!merged) fixed = past_[i];
            }
        }
        if (refit && !merged) return false;
        if (!merged && !Correct(fixed, t - fixed.t, camera, lens, pairs)) {
            // Right after a jolt the speed is what is wrong: a real knock, not just a tap. Let the pictures tell it.
            if (++refused_ % 3 == 0 && t - jolted_ < 0.6)
                for (size_t k = i; k < past_.size(); ++k) for (int a = 3; a < 6; ++a) past_[k].P[a][a] += 0.3 * 0.3;
            return false;
        }
        refused_ = 0;
        canPair_ = eligible && !merged && (pictures_.empty() || pictures_.back().step < fixed.t);
        if (canPair_) prior_ = past_[i];
        past_[i] = fixed;
        // Pictures of the sensors come out of order. What a later one said, and was used already, counts again on the way.
        const double miss = miss_;
        size_t p = 0;
        while (p < pictures_.size() && pictures_[p].step <= fixed.t) ++p;
        if (merged) {
            auto first = std::make_shared<Picture>(std::move(pictures_.back()));
            first->pairs = *refit;
            pictures_.back() = { fixed.t, t, camera, lens, pairs, std::move(first) };
            --p;
            ++jointCount_;
        } else pictures_.insert(pictures_.begin() + p, { fixed.t, t, camera, lens, pairs });
        ++p;
        for (; i + 1 < past_.size(); ++i) { Step next; next.calm = past_[i + 1].calm; next.jolt = past_[i + 1].jolt; next.over = past_[i + 1].over; Forward(past_[i], next, past_[i + 1].t, past_[i + 1].push, past_[i + 1].turn); past_[i + 1] = next;
            for (; p < pictures_.size() && pictures_[p].step <= next.t; ++p) {
                const Picture& o = pictures_[p];
                Step again = past_[i + 1];
                if (Correct(again, o.t - again.t, o.camera, o.lens, o.pairs, o.first.get())) past_[i + 1] = again;
            }
        }
        miss_ = miss;
        while (!pictures_.empty() && (pictures_.front().step < past_.front().t || pictures_.size() > 24)) pictures_.pop_front();
        seen_ = std::max(seen_, t);
        const Tracked is = Raw();
        const V3 step = was.at - is.at, bend = Vector(was.q * Back(is.q));
        slip_ = slip_ + step;
        twist_ = twist_ + bend;
        if (Len(step) > 0.25 || (!glides_ && Len(slip_) > 0.25) || Len(twist_) > 0.35) { slip_ = {}; twist_ = {}; glides_ = false; }
        return true;
    }
    // It was shown there last, by somebody who knew no better: from there it comes quickly to where it is.
    void Glide(V3 from) {
        if (!on_) return;
        slip_ = from - Raw().at;
        glides_ = Len(slip_) < 1;
        if (!glides_) slip_ = {};
    }
    bool calm() const { return on_ && past_.back().calm; }
    int refused() const { return refused_; }   // pictures in a row that did not fit

    // Right now, without the jumps of the corrections.
    Tracked Now() const {
        Tracked o = Raw();
        o.at = o.at + slip_;
        o.q = Unit(Around(twist_) * o.q);
        return o;
    }
    // The same, with the speeds it will have in a moment if it goes on braking or speeding up as in the last 8 ms.
    Tracked Soon(double moment) const {
        Tracked o = Now();
        const Step& s = past_.back();
        size_t i = past_.size() - 1;
        while (i > 0 && s.t - past_[i].t < 0.008) --i;
        const double dt = s.t - past_[i].t;
        if (dt <= 0 || dt > 0.03) return o;
        V3 gain;
        for (size_t k = i + 1; k < past_.size(); ++k)
            gain = gain + (Turned(past_[k].s.q, past_[k].push - s.s.push) - V3{ 0, 9.80665, 0 }) * (past_[k].t - past_[k - 1].t);
        const V3 more = (s.turn - past_[i].turn) * (moment / dt);
        o.turning = o.turning + more;
        o.going = o.going + gain * (moment / dt) - Turned(s.s.q, Cross(more, arm_));
        return o;
    }
    double sees() const { return seen_; }   // when the last picture that helped was taken
    Tracked Raw() const {
        const Step& s = past_.back();
        const V3 turn = s.turn - s.s.gyro, out = Turned(s.s.q, arm_);
        return { s.s.p - out, s.s.v - Turned(s.s.q, Cross(turn, arm_)), turn, s.s.q };
    }
    // Where the lights of a sensor's camera would be, to look for them there.
    bool Guess(double t, Pose& lights_to_room) const {
        if (!on_) return false;
        size_t i = past_.size() - 1;
        while (i > 0 && past_[i].t > t) --i;
        const Step& s = past_[i];
        lights_to_room = LightsPose(s.s.p + s.s.v * (t - s.t), Unit(s.s.q * Around((s.turn - s.s.gyro) * (t - s.t))));
        return true;
    }
    static Quat Back(Quat q) { return { q.w, -q.x, -q.y, -q.z }; }
    static V3 Vector(Quat q) {
        if (q.w < 0) q = { -q.w, -q.x, -q.y, -q.z };
        const V3 v{ q.x, q.y, q.z };
        const double s = Len(v);
        return s < 1e-12 ? v * 2 : v * (2 * std::atan2(s, q.w) / s);
    }

private:
    static constexpr int N = 17;   // place, speed, turn, gyro error, push error, and how far the sensors' "up" is from gravity's
    struct State { V3 p, v; Quat q; V3 gyro, push; double tilt[2]{}; };
    struct Step { double t = 0; bool calm = false, jolt = false; int over = 0; V3 push, turn; State s; double P[N][N]{}; double usual[3]{}, usual_p[3]{}; };   // usual: the push error of an axis from before it was at its limit

    struct Picture { double step, t; Pose camera; Lens lens; std::vector<Pair> pairs; std::shared_ptr<const Picture> first{}; };

    Pose LightsPose(V3 p, Quat q) const {
        const V3 x = Turned(q, what_.Light({ 1, 0, 0 })), y = Turned(q, { 0, 1, 0 }), z = Turned(q, what_.Light({ 0, 0, 1 }));
        Pose o;
        o.r[0] = { x.x, y.x, z.x }; o.r[1] = { x.y, y.y, z.y }; o.r[2] = { x.z, y.z, z.z };
        o.t = p - Turned(q, arm_);
        return o;
    }

    void Forward(const Step& a, Step& b, double t, V3 push, V3 turn) const {
        const double dt = t - a.t, g = 9.80665;
        const bool calm = b.calm, jolt = b.jolt;
        const int over = b.over;
        b = a;
        b.calm = calm; b.jolt = jolt; b.over = over;
        b.t = t; b.push = push; b.turn = turn;
        State& s = b.s;
        // An axis at its limit was pushed harder than it says: in a hard swing by 2 to 7 g, for a tenth of a second. How much
        // is taken for an error of that axis, which the pictures put right, and forgotten when it can measure again.
        for (int i = 0; i < 3; ++i) {
            const bool now = over & 4 << i, before = a.over & 4 << i;
            double& off = Axis(s.push, i);
            double& sure = b.P[12 + i][12 + i];
            if (now && before) { sure += kMoreChanges * kMoreChanges * dt; continue; }
            if (!now && !before) continue;
            if (now) { b.usual[i] = off; b.usual_p[i] = sure; off -= Axis(push, i) > 0 ? kMore : -kMore; }
            else off = b.usual[i];
            for (int j = 0; j < N; ++j) b.P[12 + i][j] = b.P[j][12 + i] = 0;
            sure = now ? kMoreUnsure * kMoreUnsure : b.usual_p[i];
        }
        s.q = Unit(s.q * Around((turn - s.gyro) * dt));
        // The push was felt on the way from a to b, so it points as the hand did halfway. At the end it would be off to the side in a swing.
        const Quat halfway = what_.headset ? s.q : Unit(s.q * Around((turn - s.gyro) * (-0.5 * dt)));
        const V3 pull = Turned(halfway, push - s.push), up = Unit(V3{ s.tilt[0], 1, s.tilt[1] });
        const V3 acc = pull - up * g;
        s.p = s.p + s.v * dt + acc * (dt * dt / 2);
        s.v = s.v + acc * dt;

        // How the errors grow into each other: first the rows, then the columns.
        const V3 c[3] = { Turned(s.q, { 1, 0, 0 }), Turned(s.q, { 0, 1, 0 }), Turned(s.q, { 0, 0, 1 }) };
        double R[3][3] = { { c[0].x, c[1].x, c[2].x }, { c[0].y, c[1].y, c[2].y }, { c[0].z, c[1].z, c[2].z } };
        const double X[3][3] = { { 0, pull.z, -pull.y }, { -pull.z, 0, pull.x }, { pull.y, -pull.x, 0 } };   // turn error to push
        auto grow = [&](auto at) {
            for (int j = 0; j < N; ++j) {
                for (int i = 0; i < 3; ++i) at(i, j) += dt * at(3 + i, j);
                double dv[3], dq[3];
                for (int i = 0; i < 3; ++i) {
                    dv[i] = dq[i] = 0;
                    for (int k = 0; k < 3; ++k) { dv[i] += X[i][k] * at(6 + k, j) - R[i][k] * at(12 + k, j); dq[i] -= R[i][k] * at(9 + k, j); }
                }
                dv[0] -= g * at(15, j); dv[2] -= g * at(16, j);
                for (int i = 0; i < 3; ++i) { at(3 + i, j) += dt * dv[i]; at(6 + i, j) += dt * dq[i]; }
            }
        };
        grow([&](int i, int j) -> double& { return b.P[i][j]; });
        grow([&](int i, int j) -> double& { return b.P[j][i]; });
        const double pushes = what_.push_noise + what_.push_share * Len(acc), turns = what_.turn_noise + what_.turn_share * Len(turn);
        const double noise[] = { 0, pushes * pushes, turns * turns, 2e-5 * 2e-5, 2e-3 * 2e-3 };
        for (int i = 0; i < 15; ++i) b.P[i][i] += noise[i / 3] * dt;
        if (b.jolt) for (int i = 0; i < 3; ++i) { b.P[3 + i][3 + i] += kJoltSpeed * kJoltSpeed * dt / kJoltLasts; b.P[6 + i][6 + i] += 0.002 * 0.002 * dt / kJoltLasts; }
        if (b.over) for (int i = 0; i < 3; ++i) { if (b.over & 1) b.P[3 + i][3 + i] += 4 * dt; if (b.over & 2) b.P[6 + i][6 + i] += dt; }
        b.P[15][15] += 1e-9 * dt; b.P[16][16] += 1e-9 * dt;
        if (b.calm) for (int i = 0; i < 3; ++i) Measure(b, 3 + i, 0, 0.004 * 0.004 / (dt * 10));
        // Nobody sees it: then it is taken to come to rest soon. That also lets gravity keep it upright.
        else if (t - seen_ > 0.15) {
            const double about = t - seen_ > 0.6 ? 0.25 : what_.rest_speed;
            for (int i = 0; i < 3; ++i) Measure(b, 3 + i, 0, about * about / (dt * 10));
        }
    }
    static constexpr double kMore = 40, kMoreUnsure = 30, kMoreChanges = 300;   // m/s2, and by how much that changes in a second
    template <class V> static auto& Axis(V& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
    static void Add(State& s, const double d[N]) {
        s.p = s.p + V3{ d[0], d[1], d[2] };
        s.v = s.v + V3{ d[3], d[4], d[5] };
        s.q = Unit(Around({ d[6], d[7], d[8] }) * s.q);
        s.gyro = s.gyro + V3{ d[9], d[10], d[11] };
        s.push = s.push + V3{ d[12], d[13], d[14] };
        s.tilt[0] += d[15]; s.tilt[1] += d[16];
    }
    // One number of the state is known to be this, about.
    static void Measure(Step& b, int i, double value, double noise) {
        const double have = i == 3 ? b.s.v.x : i == 4 ? b.s.v.y : b.s.v.z, k = 1 / (b.P[i][i] + noise);
        double d[N], row[N];
        for (int j = 0; j < N; ++j) { row[j] = b.P[i][j]; d[j] = b.P[j][i] * k; }
        for (int a = 0; a < N; ++a) for (int j = 0; j < N; ++j) b.P[a][j] -= d[a] * row[j];
        for (double& x : d) x *= value - have;
        Add(b.s, d);
    }

    bool Correct(Step& b, double later, const Pose& view, const Lens& optics, const std::vector<Pair>& dots, const Picture* first = nullptr) {
        static constexpr int at[6] = { 0, 1, 2, 6, 7, 8 };   // what a picture says something about: place and turn
        const State from = b.s;
        // Lying still, picture after picture is wrong in the same way: leaning a little is nearly invisible to the sensors,
        // and would be put down to the motion sensor. That one's errors only show while moving, so only then they are learned.
        const double learn = b.calm ? 0 : 1, blur = b.calm ? 3 : what_.headset ? 0.7 : 1.5;   // a hand is seen by few lights, and two sensors never quite agree
        // The lights and lenses are off by a little that is the same in the next picture, so many lights do not make it
        // as exact as they would if chance were all. They count as so many at most.
        double all[N]{}, info[6][6], M[36], errs = 0;
        std::vector<double> A, r;
        for (int round = 0; round < 3; ++round) {
            const V3 p = b.s.p + b.s.v * later;
            const Pose lights = LightsPose(p, Unit(b.s.q * Around((b.turn - b.s.gyro) * later)));
            double g[6]{};
            for (auto& x : info) for (double& y : x) y = 0;
            // Accumulate both sets of LED residuals into one six-axis solve.
            // Check each camera independently so a good view cannot hide a bad one.
            if (!round) miss_ = 0;
            auto accumulate = [&](const Pose& camera, const Lens& lens, const std::vector<Pair>& pairs) {
                const double share = std::min(1.0, 6.0 / pairs.size());
                double weight = 0, sum = 0;
                int near_enough = 0;
                for (const Pair& l : pairs) {
                    const V3 room = lights(l.light), d = room - camera.t;
                    const V3 y{ camera.r[0].x * d.x + camera.r[1].x * d.y + camera.r[2].x * d.z, camera.r[0].y * d.x + camera.r[1].y * d.y + camera.r[2].y * d.z,
                                camera.r[0].z * d.x + camera.r[1].z * d.y + camera.r[2].z * d.z };
                    if (y.z < 0.05) continue;
                    const P2 q = lens.Project(y);
                    const double ex = l.dot.x - q.x, ey = l.dot.y - q.y, off = std::hypot(ex, ey);
                    sum += l.weight * off * off; weight += l.weight;
                    near_enough += off < 3;
                    const double limit = round ? 1.5 : 6, w = l.weight * share / (blur * blur) * (off < limit ? 1 : limit / off);
                    constexpr double eps = 1e-6;
                    double J[2][6];
                    const V3 out = room - p;
                    for (int k = 0; k < 6; ++k) {
                        const V3 axis{ k % 3 == 0 ? 1.0 : 0, k % 3 == 1 ? 1.0 : 0, k % 3 == 2 ? 1.0 : 0 }, m = k < 3 ? axis : Cross(axis, out);
                        const V3 yy{ camera.r[0].x * m.x + camera.r[1].x * m.y + camera.r[2].x * m.z, camera.r[0].y * m.x + camera.r[1].y * m.y + camera.r[2].y * m.z,
                                     camera.r[0].z * m.x + camera.r[1].z * m.y + camera.r[2].z * m.z };
                        const P2 s = lens.Project(y + yy * eps);
                        J[0][k] = (s.x - q.x) / eps; J[1][k] = (s.y - q.y) / eps;
                    }
                    for (int k = 0; k < 6; ++k) {
                        g[k] += w * (J[0][k] * ex + J[1][k] * ey);
                        for (int m = 0; m < 6; ++m) info[k][m] += w * (J[0][k] * J[0][m] + J[1][k] * J[1][m]);
                    }
                }
                if (weight <= 0) return false;
                errs = std::sqrt(sum / weight);
                if (!round) miss_ = std::max(miss_, errs);
                return std::isfinite(errs) && (round != 2 || (errs <= (first ? 1.5 : 2.5) && near_enough * 2 >= (int)pairs.size()));
            };
            if (first && !accumulate(first->camera, first->lens, first->pairs)) return false;
            if (!accumulate(view, optics, dots)) return false;
            // From where it was: P_a (1 + info P_aa)^-1 (g + info * moved so far)
            A.assign(36, 0); r.assign(6, 0);
            for (int k = 0; k < 6; ++k) {
                r[k] = g[k];
                for (int m = 0; m < 6; ++m) {
                    r[k] += info[k][m] * all[at[m]];
                    A[k * 6 + m] = k == m;
                    for (int n = 0; n < 6; ++n) A[k * 6 + m] += info[k][n] * b.P[at[n]][at[m]];
                }
            }
            if (!Eliminate(A, 6, r, 1)) return false;
            for (int i = 0; i < N; ++i) { all[i] = 0; for (int k = 0; k < 6; ++k) all[i] += b.P[i][at[k]] * r[k]; if (i >= 12) all[i] *= learn; }
            // While it cannot measure, nothing is learned about its other errors.
            if (b.over) for (int i = 9; i < N; ++i) if (i < 12 || i > 14 || !(b.over & 4 << (i - 12))) all[i] = 0;
            b.s = from;
            Add(b.s, all);
        }
        // Farther than it can have gone?
        double far_off = 0;
        for (int k = 0; k < 6; ++k) far_off = std::max(far_off, std::fabs(all[at[k]]) / std::sqrt(b.P[at[k]][at[k]] + 0.006 * 0.006));
        if (far_off > 8) return false;
        // What is sure now: P - P_a (1 + info P_aa)^-1 info P_a'
        A.assign(36, 0);
        std::vector<double> B(36);
        for (int k = 0; k < 6; ++k) for (int m = 0; m < 6; ++m) {
            A[k * 6 + m] = k == m;
            B[k * 6 + m] = info[k][m];
            for (int n = 0; n < 6; ++n) A[k * 6 + m] += info[k][n] * b.P[at[n]][at[m]];
        }
        if (!Eliminate(A, 6, B, 6)) return false;
        std::copy(B.begin(), B.end(), M);
        double W[N][6], old[N][6];
        for (int i = 0; i < N; ++i) for (int k = 0; k < 6; ++k) old[i][k] = b.P[i][at[k]];
        for (int i = 0; i < N; ++i) for (int k = 0; k < 6; ++k) { W[i][k] = 0; for (int m = 0; m < 6; ++m) W[i][k] += old[i][m] * M[m * 6 + k]; }
        for (int i = 0; i < N; ++i) for (int j = 0; j <= i; ++j) {
            double d = 0;
            for (int k = 0; k < 6; ++k) d += W[i][k] * old[j][k];
            b.P[i][j] = b.P[j][i] = (b.P[i][j] + b.P[j][i]) / 2 - d * (1 - (i >= 12 ? 1 - learn : 0) * (j >= 12 ? 1 - learn : 0));
        }
        return true;
    }

    static constexpr double kJoltSpeed = 0.03, kJoltLasts = 0.006;   // m/s, seconds
    V3 last_push_, usual_push_;
    double jolted_ = -1;
    static constexpr int kBlocks = 15;
    struct Rest { V3 push, turn; } rest_[kBlocks];
    V3 sum_push_, sum_turn_;
    int summed_ = 0, blocks_ = 0;
    bool calm_ = false;
    State learned_;             // the motion sensor's errors, for when it starts again
    Followed what_;
    V3 arm_;                    // from the eyes to the motion sensor
    std::deque<Step> past_;     // the last fifth of a second
    Step prior_{};
    bool canPair_ = false;
    unsigned jointCount_ = 0;
    bool on_ = false;
    std::deque<Picture> pictures_;   // the ones used, oldest first
    double seen_ = 0, miss_ = 0;
    int refused_ = 0;
    V3 slip_, twist_;           // what is shown minus what is known, fading away
    bool glides_ = false;       // that is a long way, and meant to be
};
