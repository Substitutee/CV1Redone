// settle.h - keeps the places of the sensors right while playing. Calibrating says where they are to a few centimetres;
// every flash that two of them see at once says it better, and the controllers best, as they are held everywhere.
// A sensor that is off shifts a hand when another sensor takes over.
#pragma once
#include "room.h"
#include <atomic>
#include <deque>

class Settle {
public:
    static constexpr int kHeadset = 99;

    // One sight of the headset or of one controller. up: as its lights are laid out.
    void Saw(int what, int sensor, double t, const Pose& pose, const std::vector<Pair>& pairs, V3 up) {
        std::vector<Glimpse>& all = last_;
        for (const Glimpse& g : all) {
            if (g.what != what || g.seen.sensor == sensor || std::fabs(g.t - t) > 0.001) continue;
            if (std::fabs(t - taken_) < 0.05) break;   // the next one from the same spot says little more
            Kept k;
            k.moment.hand = what != kHeadset;
            k.moment.up = up;
            k.moment.seen = { g.seen, { sensor, pose, pairs } };
            Keep(std::move(k));
            taken_ = t;
            break;
        }
        for (Glimpse& g : all) if (g.what == what && g.seen.sensor == sensor) { g.t = t; g.seen = { sensor, pose, pairs }; return; }
        all.push_back({ what, t, { sensor, pose, pairs } });
    }
    bool Due() const { return fresh_ >= 20 && kept_.size() >= 40; }

    struct Task { std::vector<Moment> moments; std::vector<Lens> lenses; Layout now; int hands = 0; };
    // Everything needed to work it out without holding anybody up.
    Task Take(const std::vector<Lens>& lenses, const Layout& now) {
        fresh_ = 0;
        Task j{ {}, lenses, now };
        for (const Kept& k : kept_) { j.moments.push_back(k.moment); j.hands += k.moment.hand; }
        return j;
    }

    struct Answer { bool ok = false, from_base = false; Layout layout; double before = 0, after = 0, metres = 0, degrees = 0; int places = 0; };
    static Answer Work(Task j) {
        Answer out;
        // Only sensors that share enough places with each other.
        const int all = (int)j.lenses.size();
        std::vector<int> use;
        {
            std::vector<std::vector<int>> shared(all, std::vector<int>(all));
            for (int a = 0; a < all; ++a) for (int b = a + 1; b < all; ++b) {
                std::vector<const Moment*> at;
                for (const Moment& m : j.moments) if (Has(m, a) && Has(m, b) && std::none_of(at.begin(), at.end(), [&](const Moment* o) { return SamePlace(*o, m); })) at.push_back(&m);
                shared[a][b] = shared[b][a] = (int)at.size();
            }
            int most = 0;
            for (int a = 0; a < all; ++a) for (int b = a + 1; b < all; ++b) if (shared[a][b] > most) { most = shared[a][b]; use = { a, b }; }
            if (most < kPlaces) return out;
            for (bool more = true; more;) {
                more = false;
                for (int s = 0; s < all && !more; ++s) if (std::find(use.begin(), use.end(), s) == use.end())
                    for (int u : use) if (shared[s][u] >= kPlaces) { use.push_back(s); more = true; break; }
            }
            std::sort(use.begin(), use.end());
            out.places = most;
        }
        std::vector<Lens> lenses;
        std::vector<Pose> was;       // room to camera
        std::vector<std::string> serials;
        for (int s : use) { lenses.push_back(j.lenses[s]); was.push_back(Inverse(j.now.sensors[s].pose)); serials.push_back(j.now.sensors[s].serial); }
        std::vector<Moment> moments;
        for (Moment& m : j.moments) {
            std::vector<Seen> keep;
            for (Seen& e : m.seen) if (const auto p = std::find(use.begin(), use.end(), e.sensor); p != use.end()) { e.sensor = (int)(p - use.begin()); keep.push_back(e); }
            if (keep.size() > 1) { m.seen = std::move(keep); moments.push_back(std::move(m)); }
        }
        // Each half is worked out alone and has to explain the other half, from other places, better than what is in use.
        std::vector<const Moment*> places;
        std::vector<Moment> half[2];
        for (const Moment& m : moments) {
            auto p = std::find_if(places.begin(), places.end(), [&](const Moment* o) { return SamePlace(*o, m); });
            if (p == places.end()) p = places.insert(p, &m);
            half[(p - places.begin()) & 1].push_back(m);
        }
        const Solved one[2] = { SolveRoom(half[0], lenses), SolveRoom(half[1], lenses) };
        if (!one[0].ok || !one[1].ok) return out;
        for (size_t i = 1; i < lenses.size(); ++i) {
            const Pose x = Inverse(one[0].cameras[i]), y = Inverse(one[1].cameras[i]);
            out.metres = std::max(out.metres, Len(x.t - y.t));
            out.degrees = std::max(out.degrees, Between(x, y));
        }
        std::vector<double> before, after;
        int better = 0;
        for (int h = 0; h < 2; ++h) for (const Moment& m : half[h]) {
            // The headset's own lights never fit as well as a controller's, so they would hide a small difference.
            if (j.hands >= 20 && !m.hand) continue;
            before.push_back(Miss(m, was, lenses)); after.push_back(Miss(m, one[1 - h].cameras, lenses));
            better += after.back() < before.back();
        }
        const size_t n = before.size();
        out.before = Typical(before); out.after = Typical(after);
        // With the headset alone it is no better than calibrating, unless a sensor was moved.
        if (out.before < kMoved && j.hands < 20) return out;
        if (out.after > 0.8) return out;

        Solved s = SolveRoom(moments, lenses);
        if (!s.ok) return out;
        // Clearly better in the pictures, or as good there and much farther away than the two halves are from each other.
        // From a small part of the room the pictures fit wrong places just as well, so that takes many places.
        double metres = 0, degrees = 0;
        for (size_t i = 1; i < lenses.size(); ++i) {
            const Pose x = was[0] * Inverse(was[i]), y = Inverse(s.cameras[i]);
            metres = std::max(metres, Len(x.t - y.t));
            degrees = std::max(degrees, Between(x, y));
        }
        // Two halves that do not agree are no good, unless what is in use is much farther off than that.
        if ((out.metres > 0.03 || out.degrees > 1) && !(out.before > kMoved && out.metres < 0.08 && out.degrees < 2.5 && out.after < 0.25 * out.before)) return out;
        const bool clear = out.after < 0.9 * out.before && better > 0.6 * n;
        if (!clear && (out.places < kManyPlaces || out.after > out.before || (metres < 3 * out.metres && degrees < 3 * out.degrees))) return out;
        // Those that are still the same way from each other did not move, and hold the room where it is. Then up is known
        // from them too, far better than from gravity in a hand that moves.
        const Fitted rough = FitRoom(s, serials, &j.now, 0);
        std::vector<size_t> stayed;
        if (rough.kept) for (size_t i = 0; i < serials.size(); ++i) if (std::find(rough.moved.begin(), rough.moved.end(), serials[i]) == rough.moved.end()) stayed.push_back(i);
        out.layout = j.now;
        auto put = [&](size_t i, const Pose& p) { for (Placed& o : out.layout.sensors) if (o.serial == serials[i]) o.pose = p; };
        auto room = [&](size_t i) { return Inverse(was[i]) * s.cameras[i]; };   // from the first camera, if this sensor did not move
        if (stayed.size() > 1) {
            V3 up;
            for (size_t i : stayed) up = up + Inverse(s.cameras[i]).Turn(was[i].Turn({ 0, 1, 0 }));
            s.up = Unit(up);
            const Fitted fine = FitRoom(s, serials, &j.now, 0);
            if (!fine.kept) return out;
            for (size_t i = 0; i < serials.size(); ++i) for (const Placed& p : fine.layout.sensors) if (p.serial == serials[i]) put(i, p.pose);
        } else {
            Pose r;
            if (stayed.size() == 1) r = room(stayed[0]);
            else if (metres < 0.10 && degrees < 5 && serials.size() == 2) {   // a little off, no telling which: both take half
                const Pose a = room(0), b = room(1);
                r.r[0] = Unit(a.r[0] + b.r[0]);
                const V3 y = a.r[1] + b.r[1];
                r.r[1] = Unit(y - r.r[0] * Dot(y, r.r[0]));
                r.r[2] = Cross(r.r[0], r.r[1]);
                const V3 first = (Inverse(was[0]).t + Inverse(was[1]).t) * 0.5, now = (Inverse(s.cameras[0]).t + Inverse(s.cameras[1]).t) * 0.5;
                r.t = first - r.Turn(now);
            } else {   // one was moved without tilting it. Gravity says least against the one that stayed.
                size_t best = 0;
                for (size_t i = 1; i < serials.size(); ++i) if (Between(room(i).Turn(s.up), V3{ 0, 1, 0 }) < Between(room(best).Turn(s.up), V3{ 0, 1, 0 })) best = i;
                r = room(best);
            }
            for (size_t i = 0; i < serials.size(); ++i) put(i, r * Inverse(s.cameras[i]));
        }
        out.ok = true;
        return out;
    }
    // Typical miss, in pixels, of one flash if the sensors are there: the thing itself is put where it fits all of them best.
    static double Miss(const Moment& m, const std::vector<Pose>& cameras, const std::vector<Lens>& lenses) {
        double least = 1e9;
        for (const Seen& from : m.seen) {
            Pose at = Inverse(cameras[from.sensor]) * from.pose;
            for (int round = 0;; ++round) {
                std::vector<double> A(36), b(6);
                double sum = 0; int n = 0;
                for (const Seen& e : m.seen) {
                    const Pose& cam = cameras[e.sensor];
                    Pose moved[6];
                    for (int k = 0; k < 6; ++k) { double d[6]{}; d[k] = 1e-6; moved[k] = cam * Nudged(at, d); }
                    const Pose here = cam * at;
                    for (const Pair& p : e.pairs) {
                        const P2 q = lenses[e.sensor].Project(here(p.light));
                        const double x = p.dot.x - q.x, y = p.dot.y - q.y, off = std::hypot(x, y), w = off > 1.5 ? 1.5 / off : 1;
                        sum += off * off; ++n;
                        double j[2][6];
                        for (int k = 0; k < 6; ++k) { const P2 u = lenses[e.sensor].Project(moved[k](p.light)); j[0][k] = (u.x - q.x) * 1e6; j[1][k] = (u.y - q.y) * 1e6; }
                        for (int k = 0; k < 6; ++k) { b[k] += w * (j[0][k] * x + j[1][k] * y); for (int l = 0; l < 6; ++l) A[k * 6 + l] += w * (j[0][k] * j[0][l] + j[1][k] * j[1][l]); }
                    }
                }
                least = std::min(least, std::sqrt(sum / std::max(1, n)));
                if (round == 8 || !Eliminate(A, 6, b, 1)) break;
                at = Nudged(at, b.data());
            }
        }
        return least;
    }
    void Forget() { kept_.clear(); last_.clear(); fresh_ = 0; taken_ = -1; }

private:
    static constexpr int kPlaces = 12, kManyPlaces = 40;
    static constexpr double kMoved = 3;      // pixels: more than calibrating ever leaves
    static constexpr size_t kMost = 160, kEach = 4;
    struct Glimpse { int what; double t; Seen seen; };
    struct Kept { Moment moment; };
    std::vector<Glimpse> last_;
    std::deque<Kept> kept_;   // the oldest first
    int fresh_ = 0;
    double taken_ = -1;

    static bool Has(const Moment& m, int s) { return std::any_of(m.seen.begin(), m.seen.end(), [s](const Seen& e) { return e.sensor == s; }); }
    static double Typical(std::vector<double> v) { std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); return v[v.size() / 2]; }
    void Keep(Kept k) {
        size_t same = 0, oldest = kept_.size();
        for (size_t i = 0; i < kept_.size(); ++i) if (kept_[i].moment.hand == k.moment.hand && SamePlace(kept_[i].moment, k.moment)) { if (!same++) oldest = i; }
        if (same >= kEach) kept_.erase(kept_.begin() + oldest);
        kept_.push_back(std::move(k));
        if (kept_.size() > kMost) kept_.pop_front();
        ++fresh_;
    }
};
