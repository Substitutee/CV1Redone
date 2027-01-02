// carry.h - Step 3. The motion sensor carries the headset on from flash to flash, and the lines of all sensors pull it
// right. There is one place, one speed and one turn for all of it, and for each of those how unsure it is. So a sensor that
// cannot tell how far away the headset is does not get to say so: the others, or where it just was, know it better.
//
// Each sensor is also always a little off in its own way (where it stands, its glass, lights that glow too much): the whole
// pattern is shifted some pixels and a bit too large or too small. While several sensors see the headset that shows, and it
// is remembered for when one is left alone.
#pragma once
#include "lines.h"
#include <deque>

namespace Lines {

struct Push { double t = 0; Vec push, turn; bool wild = false; };   // what the motion sensor says. wild: more than it can measure

class Carry {
public:
    // What is assumed: of the motion sensor, of a light's middle in the picture, and of how far off a sensor may be as a whole.
    double push_noise = 0.03, push_share = 0.01, turn_noise = 0.001, turn_share = 0.001;   // per root second, and the share of how hard it goes
    double off_most = 0.2, off_lasts = 100;     // m/s2 the push may always be wrong by, and seconds in which that changes
    double pixel = 0.6;
    double shift = 0.7, size = 0.005, own_lasts = 60;   // pixels, share, seconds
    Vec arm;                                    // from the middle of the lights to the motion sensor

    struct State {
        double t = 0;
        Vec p, v;          // of the motion sensor, in the room
        Spot3 q;           // only its turn is used
        Vec off, drift;    // of the push and of the turning, as they lie in the headset
        std::vector<Dot> by; std::vector<double> big;   // per sensor
        std::vector<double> P;
    };

    static Vec Middle(const State& s, Vec arm) { return s.p - s.q.Turn(arm); }
    Spot3 Thing(const State& s) const { Spot3 o = s.q; o.at = Middle(s, arm); return o; }
    int Wide(const State& s) const { return 15 + 3 * (int)s.by.size(); }

    State Begin(double t, const Spot3& thing, size_t sensors, Vec drift, Vec off) const {
        State s;
        s.t = t; s.q = thing; s.q.at = {}; s.p = thing.Out(arm); s.drift = drift; s.off = off;
        s.by.resize(sensors); s.big.resize(sensors);
        const int n = Wide(s);
        s.P.assign(n * n, 0);
        for (int i = 0; i < n; ++i) { const double w = i < 3 ? 0.3 : i < 6 ? 1 : i < 9 ? 0.05 : i < 12 ? off_most : i < 15 ? 0.01 : (i - 15) % 3 < 2 ? shift : size; s.P[i * (n + 1)] = w * w; }
        return s;
    }
    // Its place is not known any more, all else still is.
    void Loosen(State& s, Vec middle) const {
        const int n = Wide(s);
        s.p = middle + s.q.Turn(arm); s.v = {};
        for (int i = 0; i < 6; ++i) for (int k = 0; k < n; ++k) s.P[i * n + k] = s.P[k * n + i] = 0;
        for (int i = 0; i < 6; ++i) s.P[i * (n + 1)] = i < 3 ? 0.09 : 1;
    }
    // unseen: seconds nobody saw it. sure: work out how unsure it gets, too.
    void Step(State& s, const Push& m, double t, double unseen, bool sure) const {
        const double dt = t - s.t;
        if (dt <= 0) return;
        const Vec turn = m.turn - s.drift, half = turn * (dt / 2), full = turn * dt;
        auto turned = [](const Spot3& q, Vec by) { const auto r = Around(by); Spot3 o; for (int i = 0; i < 3; ++i) o.row[i] = { q.row[i].x * r[0].x + q.row[i].y * r[1].x + q.row[i].z * r[2].x, q.row[i].x * r[0].y + q.row[i].y * r[1].y + q.row[i].z * r[2].y, q.row[i].x * r[0].z + q.row[i].y * r[1].z + q.row[i].z * r[2].z }; return o; };
        const Vec pull = turned(s.q, half).Turn(m.push - s.off), speed = pull - Vec{ 0, 9.80665, 0 };
        s.p = s.p + s.v * dt + speed * (dt * dt / 2);
        s.v = s.v + speed * dt;
        if (unseen > 0.3) s.v = s.v * std::exp(-dt / 0.2);   // better too slow than gone
        s.q = turned(s.q, full);
        s.t = t;
        if (!sure) return;
        const int n = Wide(s);
        // A wrong turn points the push the wrong way, that makes a wrong speed, and that a wrong place.
        const double X[3][3] = { { 0, pull.z, -pull.y }, { -pull.z, 0, pull.x }, { pull.y, -pull.x, 0 } };
        const double R[3][3] = { { s.q.row[0].x, s.q.row[0].y, s.q.row[0].z }, { s.q.row[1].x, s.q.row[1].y, s.q.row[1].z }, { s.q.row[2].x, s.q.row[2].y, s.q.row[2].z } };
        const double keep = 1 - dt / off_lasts, own = 1 - dt / own_lasts;
        for (int side = 0; side < 2; ++side) for (int j = 0; j < n; ++j) {
            auto at = [&](int i) -> double& { return side ? s.P[j * n + i] : s.P[i * n + j]; };
            for (int i = 0; i < 3; ++i) at(i) += dt * at(3 + i);
            for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) at(3 + i) += dt * (X[i][k] * at(6 + k) - R[i][k] * at(9 + k));
            for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) at(6 + i) -= dt * R[i][k] * at(12 + k);
            for (int i = 0; i < 3; ++i) at(9 + i) *= keep;
            for (int i = 15; i < n; ++i) at(i) *= own;
        }
        s.off = s.off * keep;
        for (size_t e = 0; e < s.by.size(); ++e) { s.by[e].x *= own; s.by[e].y *= own; s.big[e] *= own; }
        const double a = push_noise + push_share * Long(speed), b = turn_noise + turn_share * Long(turn);
        for (int i = 0; i < 3; ++i) {
            s.P[(3 + i) * (n + 1)] += (a * a + (m.wild ? 4 : 0)) * dt; s.P[(6 + i) * (n + 1)] += b * b * dt;
            s.P[(9 + i) * (n + 1)] += off_most * off_most * 2 * dt / off_lasts; s.P[(12 + i) * (n + 1)] += 1e-9 * dt;
        }
        for (int i = 15; i < n; ++i) { const double w = (i - 15) % 3 < 2 ? shift : size; s.P[i * (n + 1)] += w * w * 2 * dt / own_lasts; }
    }
    State Carried(State s, const std::deque<Push>& moves, double t, double seen, bool sure) const {
        for (const Push& m : moves) {
            if (m.t <= s.t) continue;
            Step(s, m, std::min(t, m.t), m.t - seen, sure);
            if (m.t >= t) break;
        }
        return s;
    }

    // The spots as they would be if this sensor were not off in its own way, and back.
    Dot Plain(const State& s, const Eye& e, int eye, Dot d) const {
        const Dot c = e.glass.See(e.stands.Into(Middle(s, arm)));
        return { c.x + (d.x - s.by[eye].x - c.x) / (1 + s.big[eye]), c.y + (d.y - s.by[eye].y - c.y) / (1 + s.big[eye]) };
    }
    Dot Raw(const State& s, const Eye& e, int eye, Dot d) const {
        const Dot c = e.glass.See(e.stands.Into(Middle(s, arm)));
        return { c.x + (d.x - c.x) * (1 + s.big[eye]) + s.by[eye].x, c.y + (d.y - c.y) * (1 + s.big[eye]) + s.by[eye].y };
    }
    double Pixels(const State& s, const Eye& e) const {   // how far off the whole pattern may be
        const int n = Wide(s);
        return e.glass.f * std::sqrt(s.P[0] + s.P[n + 1] + s.P[2 * (n + 1)]) / std::max(0.2, e.stands.Into(Middle(s, arm)).z);
    }

    // All lines of one flash at once. False if they do not fit: then nothing is changed.
    bool See(State& s, const std::vector<Eye>& eyes, const std::vector<Seen>& seen, double* miss) const {
        const int n = Wide(s);
        const State from = s;
        std::vector<int> has(eyes.size());
        for (const Seen& o : seen) ++has[o.eye];
        std::vector<double> dx(n), info, g;
        int good = 0;
        for (int round = 0; round < 4; ++round) {
            info.assign(n * n, 0); g.assign(n, 0);
            good = 0;
            double sum = 0;
            for (const Seen& o : seen) {
                const Eye& e = eyes[o.eye];
                const Vec lever = s.q.Turn(o.light - arm), y = e.stands.Into(s.p + lever);
                if (y.z < 0.05) return false;
                const Dot q = e.glass.See(y), c = e.glass.See(e.stands.Into(Middle(s, arm))), m = Raw(s, e, o.eye, q);
                const double ex = o.dot.x - m.x, ey = o.dot.y - m.y, off = std::hypot(ex, ey), soft = round ? 1.5 : 6;
                if (round == 3) { if (off < kWrong) { ++good; sum += off; } }
                double J[2][9]{};
                for (int k = 0; k < 6; ++k) {
                    const Vec axis{ k % 3 == 0 ? 1.0 : 0, k % 3 == 1 ? 1.0 : 0, k % 3 == 2 ? 1.0 : 0 };
                    const Dot z = e.glass.See(y + e.stands.Unturn(k < 3 ? axis : Across(axis, lever)) * 1e-6);
                    J[0][k] = (z.x - q.x) * 1e6; J[1][k] = (z.y - q.y) * 1e6;
                }
                J[0][6] = J[1][7] = 1; J[0][8] = q.x - c.x; J[1][8] = q.y - c.y;
                const int b = 15 + 3 * o.eye, at[9] = { 0, 1, 2, 6, 7, 8, b, b + 1, b + 2 };
                // The lights of one picture are all off in much the same way, so many of them do not count as if by chance.
                const double w = std::min(1.0, 8.0 / has[o.eye]) / (pixel * pixel) * (off < soft ? 1 : soft / off) * (round > 1 && off > kWrong ? 0 : 1);
                double rx = ex, ry = ey;
                for (int k = 0; k < 9; ++k) { rx += J[0][k] * dx[at[k]]; ry += J[1][k] * dx[at[k]]; }
                for (int k = 0; k < 9; ++k) { g[at[k]] += w * (J[0][k] * rx + J[1][k] * ry); for (int l = 0; l < 9; ++l) info[at[k] * n + at[l]] += w * (J[0][k] * J[0][l] + J[1][k] * J[1][l]); }
            }
            if (round == 3) { if (miss) *miss = good ? sum / good : 99; break; }
            std::vector<double> A = Mixed(info, from.P, n), r = g;
            if (!Even(A, n, r)) return false;
            for (int i = 0; i < n; ++i) { dx[i] = 0; for (int k = 0; k < n; ++k) dx[i] += from.P[i * n + k] * r[k]; }
            s = from;
            s.p = from.p + Vec{ dx[0], dx[1], dx[2] }; s.v = from.v + Vec{ dx[3], dx[4], dx[5] };
            s.q = Moved(from.q, std::array<double, 6>{ dx[6], dx[7], dx[8], 0, 0, 0 }.data());
            s.off = from.off + Vec{ dx[9], dx[10], dx[11] }; s.drift = from.drift + Vec{ dx[12], dx[13], dx[14] };
            for (size_t e = 0; e < s.by.size(); ++e) { s.by[e].x += dx[15 + 3 * e]; s.by[e].y += dx[16 + 3 * e]; s.big[e] += dx[17 + 3 * e]; }
        }
        if (good < 3 || good * 3 < (int)seen.size() * 2) { s = from; return false; }
        for (int k = 0; k < 9; ++k) if (std::fabs(dx[k]) > 6 * std::sqrt(from.P[k * (n + 1)]) + (k < 3 ? 0.03 : k < 6 ? 0.5 : 0.03)) { s = from; return false; }   // farther than it can have gone
        std::vector<double> A = Mixed(info, from.P, n), B = info;
        if (!Even(A, n, B, n)) { s = from; return false; }
        std::vector<double> C(n * n);
        for (int i = 0; i < n; ++i) for (int k = 0; k < n; ++k) { double d = 0; for (int l = 0; l < n; ++l) d += B[i * n + l] * from.P[l * n + k]; C[i * n + k] = d; }
        for (int i = 0; i < n; ++i) for (int k = 0; k < n; ++k) { double d = 0; for (int l = 0; l < n; ++l) d += from.P[i * n + l] * C[l * n + k]; s.P[i * n + k] = from.P[i * n + k] - d; }
        for (int i = 0; i < n; ++i) for (int k = 0; k < i; ++k) s.P[i * n + k] = s.P[k * n + i] = (s.P[i * n + k] + s.P[k * n + i]) / 2;
        return true;
    }

private:
    static std::vector<double> Mixed(const std::vector<double>& info, const std::vector<double>& P, int n) {
        std::vector<double> A(n * n);
        for (int i = 0; i < n; ++i) { for (int l = 0; l < n; ++l) if (const double v = info[i * n + l]) for (int k = 0; k < n; ++k) A[i * n + k] += v * P[l * n + k]; A[i * (n + 1)] += 1; }
        return A;
    }
};

}  // namespace Lines
