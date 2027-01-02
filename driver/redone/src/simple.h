// simple.h - Tracking 3.0. One headset or controller, one pose, and every sensor works on that same pose.
//
//   Move  the motion sensor carries the pose on, some hundred times a second.
//   See   a sensor's picture: the lights are expected where the pose says, each takes its nearest dot, and the pose is
//         nudged until they fit. All sensors that saw the same flash are in that one sum, light by light, so there are
//         never two answers to choose between or to mix. One sensor alone is the same sum with fewer lights.
//   Start somebody found the controller: go on from there.
//
// Nothing here knows about 2.0. What can be tuned is at the top.
#pragma once
#include "imu.h"
#include "pose.h"
#include "touch_body.h"
#include <deque>
#include <vector>

class Simple {
public:
    static constexpr double kPixel = 1.5;         // how far a light may be off: lens, calibration and dot together
    static constexpr double kFits = 1.5;          // pixels: a picture that is off by more does not count
    static constexpr double kFitsAlone = 2.5;     // the same with one sensor: then nobody else says otherwise
    static constexpr double kFitsKnown = 6;       // the same if the lights say which one they are: sensors that disagree then meet in the middle
    static constexpr double kForget = 0.3;        // seconds without a picture before its place is no longer believed
    static constexpr double kSlows = 0.2;         // seconds in which it then comes to a stop, if it is still followed
    static constexpr double kSoft = 0.05;         // seconds over which a correction comes in
    // How far the motion sensor is trusted. Leaning a little wrong already pushes it along, so too much trust here makes
    // it drift off slowly while every picture still seems to fit.
    static constexpr double kPushNoise = 0.1, kPushShare = 0.01, kTurnNoise = 0.004, kTurnShare = 0.0015;

    static constexpr double kOff = 0.1, kOffLasts = 10;   // m/s2 its push is usually wrong by, and seconds until that is another

    // camera: to the room. known: which light is which dot, if its lights blink to say so. Else they are matched here.
    struct View { int sensor; Pose camera; Lens lens; std::vector<P2> dots; std::vector<char> taken; std::vector<Pair> known; };
    struct Fit { int sensor; std::vector<Pair> pairs; std::vector<int> dots; int expected = 0; double miss = 0; };
    struct Shown { V3 at, going, turning; Quat q; };

    struct Noise { double push = kPushNoise, pushShare = kPushShare, turn = kTurnNoise, turnShare = kTurnShare, pixel = kPixel, off = kOff, offLasts = kOffLasts; } noise;   // of its motion sensor, and of its lights in a picture
    Model lights;
    V3 imu;              // from the middle of the lights to the motion sensor
    V3 drift;            // of the gyro, to start with
    unsigned together = 0, single = 0;   // flashes solved with several sensors, and with one

    bool on() const { return on_; }
    double unseen() const { return on_ ? now_.t - seen_ : 1e9; }
    double flash() const { return seen_; }
    double miss() const { return miss_; }
    Quat turned() const { return now_.q; }
    V3 drifts() const { return now_.drift; }

    void Start(double t, V3 at, Quat q, V3 going) {
        State s;
        s.t = t; s.q = q; s.p = at + Turned(q, imu); s.v = going;
        s.off = off_; s.drift = drift;
        for (int i = 0; i < N; ++i) { const double w = i < 3 ? 0.03 : i < 6 ? 1.5 : i < 9 ? 0.1 : i < 12 ? noise.off : 0.01; s.P[i][i] = w * w; }
        on_ = true; seen_ = t; miss_ = 0;
        prior_ = last_ = s; views_.clear(); fits_.clear(); slip_ = {}; twist_ = {};
        now_ = Carried(s, 1e18);
    }
    void Stop() { if (on_) off_ = last_.off; on_ = false; views_.clear(); fits_.clear(); }
    void Forget() { Stop(); moves_.clear(); }   // its clock started over

    // wild: 1 pushed, 2 turned harder than it can measure.
    void Move(double t, V3 push, V3 turn, int wild) {
        if (!moves_.empty() && t <= moves_.back().t) return;
        if (on_ && !moves_.empty() && t - moves_.back().t > 0.1) Stop();
        const double dt = moves_.empty() ? 0 : t - moves_.back().t;
        moves_.push_back({ t, push, turn, wild });
        while (moves_.size() > 2 && moves_[1].t < t - 0.5) {
            if (on_ && last_.t < moves_[1].t) { last_ = Carried(last_, moves_[1].t); views_.clear(); }   // unseen for long: what it did is not lost
            moves_.pop_front();
        }
        if (!on_) return;
        Step(now_, moves_.back(), t);
        slip_ = slip_ * std::exp(-dt / kSoft); twist_ = twist_ * std::exp(-dt / kSoft);
    }

    // True if the lights of this picture fit. Then fits() has which dots they were.
    bool See(double t, View view) {
        if (!on_ || moves_.empty() || t < moves_.front().t || t < last_.t - 0.001) return false;
        const bool same = !views_.empty() && std::fabs(t - last_.t) < 0.001;
        if (!same) prior_ = Carried(last_, t);
        std::vector<View> all;
        if (same) all = views_;
        all.push_back(std::move(view));
        State s;
        std::vector<Fit> fits;
        if (!Solve(prior_, all, s, fits)) {
            if (!same) return false;
            // One sensor alone can be centimetres off in how far away it is, and then the next one does not fit. The two
            // together know better, so they may move it that much. If that does not help either, the first one stays.
            State loose = prior_;
            for (int i = 0; i < 3; ++i) loose.P[i][i] += 0.05 * 0.05;
            if (!Solve(loose, all, s, fits)) return false;
        }
        const State before = now_;
        if (same) { if (all.size() == 2) { ++together; --single; } } else ++single;
        last_ = s; views_ = std::move(all); fits_ = std::move(fits); seen_ = t;
        now_ = Carried(s, 1e18);
        slip_ = slip_ + (At(before) - At(now_)); twist_ = twist_ + Vector(before.q * Back(now_.q));
        if (Len(slip_) > 0.25 || Len(twist_) > 0.35) { slip_ = {}; twist_ = {}; }
        return true;
    }
    const std::vector<Fit>& fits() const { return fits_; }
    // As this picture by itself has it, even where the sensors do not agree: that tells how far off they are from each other.
    bool Alone(double t, const View& view, Pose& lightsToCamera, std::vector<Pair>& pairs) {
        if (!on_ || moves_.empty() || t < moves_.front().t) return false;
        State from = Carried(last_, t), s;
        for (int i = 0; i < 3; ++i) from.P[i][i] += 0.05 * 0.05;
        std::vector<Fit> fits;
        const double miss = miss_;
        const bool good = Solve(from, { view }, s, fits);
        miss_ = miss;
        if (!good) return false;
        lightsToCamera = Inverse(view.camera) * LightsOf(s);
        pairs = fits[0].pairs;
        return true;
    }

    // Where the lights are at t.
    Pose Lights(double t) const { return LightsOf(Carried(last_, t)); }

    // To be shown, with the speeds it has in a moment if it goes on speeding up or braking like this.
    Shown Show(double moment) const {
        Shown o;
        o.q = Unit(Around(twist_) * now_.q);
        o.at = At(now_) + slip_;
        V3 more, gain; double dt = 0;
        const size_t n = moves_.size();
        size_t i = n - 1;
        while (i > 0 && moves_[n - 1].t - moves_[i].t < 0.008) --i;
        if (n > 1 && (dt = moves_[n - 1].t - moves_[i].t) > 0 && dt < 0.03) {
            for (size_t k = i + 1; k < n; ++k) gain = gain + (Turned(now_.q, moves_[k].push) - V3{ 0, kG, 0 } - Turned(now_.q, now_.off)) * (moves_[k].t - moves_[k - 1].t);
            more = (moves_[n - 1].turn - moves_[i].turn) * (moment / dt);
            gain = gain * (moment / dt);
        }
        o.turning = (n ? moves_[n - 1].turn - now_.drift : V3{}) + more;
        o.going = now_.v + gain - Turned(now_.q, Cross(o.turning, imu));
        return o;
    }

    static Quat Back(Quat q) { return { q.w, -q.x, -q.y, -q.z }; }

private:
    static constexpr double kG = 9.80665;
    struct Sample { double t; V3 push, turn; int wild; };
    static constexpr int N = 15;
    // p: of the motion sensor. off: what is wrong with its push, as it lies in the sensor. P: how unsure place, speed, turn, off and drift are, and how those errors belong together.
    struct State { double t = 0; V3 p, v; Quat q; V3 off, drift; double P[N][N]{}; };   // drift: of the gyro

    V3 At(const State& s) const { return s.p - Turned(s.q, imu); }
    Pose LightsOf(const State& s) const {
        const V3 x = Turned(s.q, { 1, 0, 0 }), y = Turned(s.q, { 0, 1, 0 }), z = Turned(s.q, { 0, 0, 1 });
        Pose o;
        o.r[0] = { x.x, y.x, z.x }; o.r[1] = { x.y, y.y, z.y }; o.r[2] = { x.z, y.z, z.z };
        o.t = At(s);
        return o;
    }
    static V3 Vector(Quat q) {
        if (q.w < 0) q = { -q.w, -q.x, -q.y, -q.z };
        const V3 v{ q.x, q.y, q.z };
        const double s = Len(v);
        return s < 1e-12 ? v * 2 : v * (2 * std::atan2(s, q.w) / s);
    }
    static Pose Inverse(const Pose& c) {
        Pose o;
        o.r[0] = { c.r[0].x, c.r[1].x, c.r[2].x }; o.r[1] = { c.r[0].y, c.r[1].y, c.r[2].y }; o.r[2] = { c.r[0].z, c.r[1].z, c.r[2].z };
        o.t = o.Turn(c.t) * -1;
        return o;
    }

    void Step(State& s, const Sample& m, double t) const {
        const double dt = t - s.t;
        if (dt <= 0) return;
        const V3 turn = m.turn - s.drift;
        const V3 pull = Turned(Unit(s.q * Around(turn * (dt / 2))), m.push), acc = pull - V3{ 0, kG, 0 } - Turned(s.q, s.off);
        s.off = s.off * (1 - dt / noise.offLasts);
        s.p = s.p + s.v * dt + acc * (dt * dt / 2);
        s.v = s.v + acc * dt;
        if (t - seen_ > kForget) s.v = s.v * std::exp(-dt / kSlows);   // nobody sees it: better too slow than gone
        s.q = Unit(s.q * Around(turn * dt));
        s.t = t;
        // A wrong turn points the push the wrong way, which makes a wrong speed, which makes a wrong place.
        const double X[3][3] = { { 0, pull.z, -pull.y }, { -pull.z, 0, pull.x }, { pull.y, -pull.x, 0 } };
        const V3 x = Turned(s.q, { 1, 0, 0 }), y = Turned(s.q, { 0, 1, 0 }), z = Turned(s.q, { 0, 0, 1 });
        const double R[3][3] = { { x.x, y.x, z.x }, { x.y, y.y, z.y }, { x.z, y.z, z.z } };
        for (int side = 0; side < 2; ++side) for (int j = 0; j < N; ++j) {
            auto at = [&](int i) -> double& { return side ? s.P[j][i] : s.P[i][j]; };
            for (int i = 0; i < 3; ++i) at(i) += dt * at(3 + i);
            for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) at(3 + i) += dt * (X[i][k] * at(6 + k) - R[i][k] * at(9 + k));
            for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) at(6 + i) -= dt * R[i][k] * at(12 + k);
            for (int i = 0; i < 3; ++i) at(9 + i) *= 1 - dt / noise.offLasts;
        }
        const double a = noise.push + noise.pushShare * Len(acc), b = noise.turn + noise.turnShare * Len(turn);
        for (int i = 0; i < 3; ++i) { s.P[3 + i][3 + i] += (a * a + (m.wild & 1 ? 4 : 0)) * dt; s.P[6 + i][6 + i] += (b * b + (m.wild & 2 ? 1 : 0)) * dt; s.P[9 + i][9 + i] += noise.off * noise.off * 2 * dt / noise.offLasts; s.P[12 + i][12 + i] += 1e-9 * dt; }
    }
    State Carried(State s, double t) const {
        for (const Sample& m : moves_) {
            if (m.t <= s.t) continue;
            Step(s, m, std::min(t, m.t));
            if (m.t >= t) break;
        }
        return s;
    }

    // Which dot is which light, if the lights are at this pose. wide: pixels all of them together may be shifted by.
    bool Match(const View& v, const Pose& toCamera, double wide, double gate, Fit& out) const {
        if (!v.known.empty()) {
            out = {}; out.sensor = v.sensor; out.pairs = v.known;
            double sum = 0;
            for (const Pair& p : v.known) { const double d = Dist(v.lens.Project(toCamera(p.light)), p.dot); sum += d * d; }
            out.miss = std::sqrt(sum / v.known.size());
            return v.known.size() >= 4;
        }
        struct Spot { int light; P2 at; };
        std::vector<Spot> spots;
        int sure = 0;
        for (int i = 0; i < (int)lights.size(); ++i) {
            const V3 p = toCamera(lights[i].pos);
            const double away = Dot(p, toCamera.Turn(lights[i].facing)) / Len(p);   // -1: it points right at the sensor
            if (p.z < 0.1 || away > 0.4) continue;
            spots.push_back({ i, v.lens.Project(p) });
            sure += away < -0.25;
        }
        out = {}; out.sensor = v.sensor; out.expected = sure;
        P2 shift;
        if (wide > 0) {   // the shift that most of them agree on
            std::vector<P2> offs;
            for (const Spot& s : spots) for (size_t j = 0; j < v.dots.size(); ++j)
                if (const P2 d{ v.dots[j].x - s.at.x, v.dots[j].y - s.at.y }; !v.taken[j] && std::hypot(d.x, d.y) < wide) offs.push_back(d);
            double best = 0;
            for (const P2& a : offs) {
                double votes = -0.5 * std::hypot(a.x, a.y) / wide, x = 0, y = 0, n = 0;
                for (const P2& b : offs) if (const double d = Dist(a, b); d < 2) { const double w = 1 - d / 2; votes += w; x += w * b.x; y += w * b.y; n += w; }
                if (votes > best) { best = votes; shift = { x / n, y / n }; }
            }
        }
        struct Near { double off; int spot, dot; };
        std::vector<Near> near_by;
        for (int i = 0; i < (int)spots.size(); ++i) for (int j = 0; j < (int)v.dots.size(); ++j)
            if (const double d = Dist({ spots[i].at.x + shift.x, spots[i].at.y + shift.y }, v.dots[j]); !v.taken[j] && d < gate) near_by.push_back({ d, i, j });
        std::sort(near_by.begin(), near_by.end(), [](const Near& a, const Near& b) { return a.off < b.off; });
        std::vector<char> had(spots.size()), used(v.dots.size());
        double sum = 0;
        for (const Near& n : near_by) {
            if (had[n.spot] || used[n.dot]) continue;
            had[n.spot] = used[n.dot] = 1;
            out.pairs.push_back({ lights[spots[n.spot].light].pos, v.dots[n.dot], 1 });
            out.dots.push_back(n.dot);
            const double d = Dist(spots[n.spot].at, v.dots[n.dot]);
            sum += d * d;
        }
        if (out.pairs.size() < 4) return false;
        out.miss = std::sqrt(sum / out.pairs.size());
        return true;
    }

    // From where it should be, and how sure that is, to where all the lights of all these pictures fit best.
    bool Solve(const State& from, const std::vector<View>& views, State& out, std::vector<Fit>& fits) {
        static constexpr int at[6] = { 0, 1, 2, 6, 7, 8 };   // pictures tell place and turn. The speed follows from how those were unsure together
        std::vector<Pose> rooms;
        for (const View& v : views) rooms.push_back(Inverse(v.camera));
        fits.assign(views.size(), {});
        double moved[N]{}, info[6][6];
        std::vector<double> A, r;
        out = from;
        const double gates[] = { 2.5, 3, 2.5, 2.5 };
        for (int round = 0; round < 4; ++round) {
            const Pose now = LightsOf(out);
            double g[6]{};
            for (auto& row : info) for (double& x : row) x = 0;
            double worst = 0;
            for (size_t n = 0; n < views.size(); ++n) {
                const View& v = views[n];
                const Pose here = rooms[n] * now;
                double wide = 0;
                if (!round) {
                    const double unsure = std::sqrt(from.P[0][0] + from.P[1][1] + from.P[2][2]);
                    wide = std::clamp(3 + 3 * unsure * v.lens.f / std::max(0.2, here.t.z), 4.0, 40.0);
                }
                if (!Match(v, here, wide, gates[round], fits[n])) return false;
                worst = std::max(worst, fits[n].miss);
                // The lights of one picture are all off in much the same way, so they do not count as if by chance.
                const double share = std::min(1.0, 6.0 / fits[n].pairs.size()) / (noise.pixel * noise.pixel);
                for (const Pair& pair : fits[n].pairs) {
                    const V3 room = now(pair.light), y = rooms[n](room);
                    const P2 q = v.lens.Project(y);
                    const double ex = pair.dot.x - q.x, ey = pair.dot.y - q.y, off = std::hypot(ex, ey), soft = round ? 1.5 : 6, w = share * (off < soft ? 1 : soft / off);
                    double J[2][6];
                    for (int k = 0; k < 6; ++k) {
                        const V3 axis{ k % 3 == 0 ? 1.0 : 0, k % 3 == 1 ? 1.0 : 0, k % 3 == 2 ? 1.0 : 0 };
                        const P2 s = v.lens.Project(y + rooms[n].Turn(k < 3 ? axis : Cross(axis, room - out.p)) * 1e-6);
                        J[0][k] = (s.x - q.x) * 1e6; J[1][k] = (s.y - q.y) * 1e6;
                    }
                    for (int k = 0; k < 6; ++k) {
                        g[k] += w * (J[0][k] * ex + J[1][k] * ey);
                        for (int m = 0; m < 6; ++m) info[k][m] += w * (J[0][k] * J[0][m] + J[1][k] * J[1][m]);
                    }
                }
            }
            if (!round) miss_ = worst;
            if (round == 3) {
                for (size_t n = 0; n < fits.size(); ++n) {
                    const Fit& f = fits[n];
                    if (f.miss > (!views[n].known.empty() ? kFitsKnown : views.size() > 1 ? kFits : kFitsAlone) || f.pairs.size() * 2 < (size_t)f.expected) return false;
                }
                break;
            }
            A.assign(36, 0); r.assign(6, 0);
            for (int k = 0; k < 6; ++k) {
                r[k] = g[k];
                for (int m = 0; m < 6; ++m) {
                    r[k] += info[k][m] * moved[at[m]];
                    A[k * 6 + m] = k == m;
                    for (int n = 0; n < 6; ++n) A[k * 6 + m] += info[k][n] * from.P[at[n]][at[m]];
                }
            }
            if (!Eliminate(A, 6, r, 1)) return false;
            for (int i = 0; i < N; ++i) { moved[i] = 0; for (int k = 0; k < 6; ++k) moved[i] += from.P[i][at[k]] * r[k]; }
            out = from;
            out.p = from.p + V3{ moved[0], moved[1], moved[2] };
            out.v = from.v + V3{ moved[3], moved[4], moved[5] };
            out.q = Unit(Around({ moved[6], moved[7], moved[8] }) * from.q);
            out.off = from.off + V3{ moved[9], moved[10], moved[11] };
            out.drift = from.drift + V3{ moved[12], moved[13], moved[14] };
        }
        for (int k = 0; k < 6; ++k) if (std::fabs(moved[at[k]]) > 8 * std::sqrt(from.P[at[k]][at[k]] + 0.006 * 0.006)) return false;   // farther than it can have gone
        // How unsure it is now.
        std::vector<double> B(36);
        A.assign(36, 0);
        for (int k = 0; k < 6; ++k) for (int m = 0; m < 6; ++m) {
            A[k * 6 + m] = k == m; B[k * 6 + m] = info[k][m];
            for (int n = 0; n < 6; ++n) A[k * 6 + m] += info[k][n] * from.P[at[n]][at[m]];
        }
        if (!Eliminate(A, 6, B, 6)) return false;
        for (int i = 0; i < N; ++i) for (int j = 0; j < N; ++j) {
            double d = 0;
            for (int k = 0; k < 6; ++k) for (int m = 0; m < 6; ++m) d += from.P[i][at[k]] * B[k * 6 + m] * from.P[at[m]][j];
            out.P[i][j] = from.P[i][j] - d;
        }
        for (int i = 0; i < N; ++i) for (int j = 0; j < i; ++j) out.P[i][j] = out.P[j][i] = (out.P[i][j] + out.P[j][i]) / 2;
        return true;
    }

    bool on_ = false;
    std::deque<Sample> moves_;    // the last half second
    State prior_, last_, now_;    // at the newest flash before and after its pictures, and carried on to the newest motion
    std::vector<View> views_;     // everybody who saw that flash
    std::vector<Fit> fits_;
    double seen_ = -1, miss_ = 0;
    V3 off_;                      // kept for the next start
    V3 slip_, twist_;             // what is shown comes to where it is softly
};
