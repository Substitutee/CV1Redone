// room.h - where the sensors are: saving it, and working it out from a headset that several of them see at once.
//
// A sensor's place is a Pose from its camera (x right, y down, z the way it looks) to the room
// (x right, y up, z back, in metres). As Meta does it, gravity says how the room is levelled, and flashes that two
// sensors saw together say where they are from each other.
#pragma once
#include "pose.h"
#include <windows.h>
#include <fstream>
#include <map>
#include <numeric>
#include <sstream>
#include <string>

inline V3 Column(const Pose& p, int i) { return i == 0 ? V3{ p.r[0].x, p.r[1].x, p.r[2].x } : i == 1 ? V3{ p.r[0].y, p.r[1].y, p.r[2].y } : V3{ p.r[0].z, p.r[1].z, p.r[2].z }; }
inline Pose Inverse(const Pose& p) {
    Pose o;
    for (int i = 0; i < 3; ++i) o.r[i] = Column(p, i);
    o.t = o.Turn(p.t) * -1;
    return o;
}
// First b, then a.
inline Pose operator*(const Pose& a, const Pose& b) {
    Pose o;
    const V3 x = a.Turn(Column(b, 0)), y = a.Turn(Column(b, 1)), z = a.Turn(Column(b, 2));
    o.r[0] = { x.x, y.x, z.x }; o.r[1] = { x.y, y.y, z.y }; o.r[2] = { x.z, y.z, z.z };
    o.t = a(b.t);
    return o;
}
// The angle between two directions, and between two ways of being turned. In degrees.
inline double Between(V3 a, V3 b) { return std::atan2(Len(Cross(a, b)), Dot(a, b)) * 57.29577951308232; }
inline double Between(const Pose& a, const Pose& b) {
    double s = 0;   // 2 sin(angle / 2) squared, which stays exact for small angles
    for (int i = 0; i < 3; ++i) { const V3 d = a.r[i] - b.r[i]; s += Dot(d, d); }
    return 2 * std::asin(std::min(1.0, std::sqrt(s / 8))) * 57.29577951308232;
}

// ---- Saving ----

struct Placed { std::string serial; Pose pose; };
// when: "2026-12-28 13:05". places: in how many the headset was held for it, 0 if not known. The more, the more exact.
// level: the same for which way is up, which goes on adding up as long as the sensors stay where they are.
struct Layout { std::string when; std::vector<Placed> sensors; int places = 0, level = 0; };

// All layouts, the one in use first. Damaged lines are left out: a wrong place is worse than none.
inline std::vector<Layout> LoadLayouts(const std::wstring& path) {
    std::vector<Layout> all;
    std::ifstream f(path.c_str());
    for (std::string line; std::getline(f, line);) {
        std::istringstream in(line);
        std::string word;
        in >> word;
        if (word == "layout") { std::getline(in >> std::ws, word); all.push_back({ word, {} }); continue; }
        if (word == "places" && !all.empty()) { in >> all.back().places >> all.back().level; continue; }
        if (word != "sensor" || all.empty()) continue;
        Placed s;
        Pose& p = s.pose;
        in >> s.serial >> p.t.x >> p.t.y >> p.t.z;
        for (V3& r : p.r) in >> r.x >> r.y >> r.z;
        if (!in || !(Len(p.t) < 50)) continue;
        bool square = Dot(Cross(p.r[0], p.r[1]), p.r[2]) > 0.99;
        for (int i = 0; i < 3; ++i) square = square && std::fabs(Len(p.r[i]) - 1) < 1e-3 && std::fabs(Dot(p.r[i], p.r[(i + 1) % 3])) < 1e-3;
        if (square) all.back().sensors.push_back(s);
    }
    all.erase(std::remove_if(all.begin(), all.end(), [](const Layout& l) { return l.sensors.empty(); }), all.end());
    return all;
}

// Puts this one first and keeps the older ones after it. instead: this one takes the place of the first.
inline bool SaveLayout(const std::wstring& path, const Layout& now, bool instead = false) {
    constexpr size_t kKept = 20;
    std::vector<Layout> all = LoadLayouts(path);
    if (instead && !all.empty()) all.erase(all.begin());
    all.insert(all.begin(), now);
    if (all.size() > kKept) all.resize(kKept);
    const std::wstring fresh = path + L".new";   // so nobody reads half a file
    {
        std::ofstream f(fresh.c_str());
        f.precision(10);
        for (const Layout& l : all) {
            f << "layout " << l.when << "\nplaces " << l.places << " " << l.level << "\n";
            for (const Placed& s : l.sensors) {
                f << "sensor " << s.serial << "  " << s.pose.t.x << " " << s.pose.t.y << " " << s.pose.t.z;
                for (const V3& r : s.pose.r) f << "  " << r.x << " " << r.y << " " << r.z;
                f << "\n";
            }
        }
        f.close();
        if (!f) return false;
    }
    return MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

// ---- Working it out ----

// pose: from the headset to that camera. wrong: it leans a way it cannot. The lights are the right ones then, but the
// front is nearly flat, and from afar a flat thing looks much the same leaning towards you or away.
struct Seen { int sensor = 0; Pose pose; std::vector<Pair> pairs; bool wrong = false; };
struct Moment { V3 up; std::vector<Seen> seen; bool hand = false; };                      // one flash. up: as the headset's lights are laid out

struct Solved {
    bool ok = false;
    double miss = 0;             // typical, in pixels
    int used = 0;                // flashes
    std::vector<Pose> cameras;   // from the first sensor's camera to each one
    V3 up, middle;               // for the first sensor's camera: which way is up, and about where the headset was
    std::vector<Moment> from;    // the flashes it is from, with the wrong ways of leaning put right
};

// How many flashes tie the sensors together, at the weakest link. links: how many every two of them shared.
inline int Tied(const std::vector<std::vector<int>>& links, std::vector<std::pair<int, int>>* order = nullptr) {
    const int n = (int)links.size();
    std::vector<char> in(n);
    in[0] = 1;
    int least = 1 << 30;
    for (int k = 1; k < n; ++k) {   // always the strongest link to one that is not tied in yet
        int from = -1, to = -1;
        for (int a = 0; a < n; ++a) for (int b = 0; b < n; ++b)
            if (in[a] && !in[b] && (from < 0 || links[a][b] > links[from][to])) { from = a; to = b; }
        least = std::min(least, links[from][to]);
        in[to] = 1;
        if (order) order->push_back({ from, to });
    }
    return least;
}

// ---- Different places ----
// Every flash from one spot is off the same way, however many there are. Only other places of the headset even that out.

inline bool SamePlace(const Pose& a, const Pose& b) { return Len(a.t - b.t) < 0.10 && Between(a, b) < 15; }
// By a sensor that has it right in both. If there is none, better not count it as another one.
inline bool SamePlace(const Moment& a, const Moment& b) {
    bool common = false;
    for (const Seen& x : a.seen) for (const Seen& y : b.seen) if (x.sensor == y.sensor) {
        common = true;
        if (!x.wrong && !y.wrong) return SamePlace(x.pose, y.pose);
    }
    return common;
}

// In how many places the headset was, for the sensors that share the fewest.
inline int Places(const std::vector<Moment>& moments, int sensors) {
    std::vector<std::vector<std::vector<const Moment*>>> at(sensors, std::vector<std::vector<const Moment*>>(sensors));
    for (const Moment& m : moments) for (const Seen& a : m.seen) for (const Seen& b : m.seen) {
        if ((sensors > 1 && a.sensor >= b.sensor) || (a.wrong && b.wrong)) continue;
        std::vector<const Moment*>& v = at[a.sensor][b.sensor];
        if (std::none_of(v.begin(), v.end(), [&](const Moment* o) { return SamePlace(*o, m); })) v.push_back(&m);
    }
    if (sensors == 1) return (int)at[0][0].size();
    std::vector<std::vector<int>> links(sensors, std::vector<int>(sensors));
    for (int a = 0; a < sensors; ++a) for (int b = a + 1; b < sensors; ++b) links[a][b] = links[b][a] = (int)at[a][b].size();
    return Tied(links);
}

// No more than so many flashes of each place, so the one it was held in longest does not outweigh the rest.
inline std::vector<Moment> Spread(const std::vector<Moment>& moments, int most) {
    std::vector<Moment> out;
    std::vector<std::pair<const Moment*, int>> places;
    for (const Moment& m : moments) {
        auto p = std::find_if(places.begin(), places.end(), [&](const auto& q) { return SamePlace(*q.first, m); });
        if (p == places.end()) p = places.insert(p, { &m, 0 });
        if (p->second++ < most) out.push_back(m);
    }
    return out;
}

inline V3 Middle(std::vector<V3> v) {   // the median, which wild ones do not pull along
    V3 o;
    double V3::* const part[] = { &V3::x, &V3::y, &V3::z };
    for (auto p : part) {
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end(), [p](const V3& a, const V3& b) { return a.*p < b.*p; });
        o.*p = v[v.size() / 2].*p;
    }
    return o;
}

inline Solved SolveRoom(std::vector<Moment> moments, const std::vector<Lens>& lenses) {
    Solved out;
    const int n = (int)lenses.size();
    // From one side the headset can look much the same leaning two ways. Up has to stay up, so that shows which is wrong.
    std::vector<V3> usual(n);
    for (int s = 0; s < n; ++s) {
        std::vector<V3> ups;
        for (const Moment& m : moments) for (const Seen& e : m.seen) if (e.sensor == s) ups.push_back(e.pose.Turn(m.up));
        if (ups.empty()) return out;
        usual[s] = Unit(Middle(ups));
    }
    for (Moment& m : moments) for (Seen& e : m.seen) e.wrong = Between(e.pose.Turn(m.up), usual[e.sensor]) > 4;
    const std::vector<Moment> all = moments;
    for (Moment& m : moments) m.seen.erase(std::remove_if(m.seen.begin(), m.seen.end(), [](const Seen& e) { return e.wrong; }), m.seen.end());
    const size_t least = n > 1 ? 2 : 1;
    auto drop = [&] { moments.erase(std::remove_if(moments.begin(), moments.end(), [&](const Moment& m) { return m.seen.size() < least; }), moments.end()); };
    drop();

    // A first idea of where each one is: of all the flashes two of them shared, the one most others agree with.
    std::vector<std::vector<int>> links(n, std::vector<int>(n));
    std::vector<std::vector<std::vector<Pose>>> ideas(n, std::vector<std::vector<Pose>>(n));
    for (const Moment& m : moments) for (const Seen& a : m.seen) for (const Seen& b : m.seen) if (a.sensor != b.sensor) {
        ++links[a.sensor][b.sensor];
        ideas[a.sensor][b.sensor].push_back(b.pose * Inverse(a.pose));
    }
    std::vector<std::pair<int, int>> order;
    if (moments.size() < 5 || (n > 1 && Tied(links, &order) < 5)) return out;
    out.cameras.assign(n, Pose{});
    for (auto [a, b] : order) {
        const std::vector<Pose>& v = ideas[a][b];
        double best = 1e9;
        Pose pick;
        for (const Pose& p : v) {
            std::vector<double> off;
            for (const Pose& q : v) off.push_back(Len(p.t - q.t) + Between(p, q) * 0.03);
            std::nth_element(off.begin(), off.begin() + off.size() / 2, off.end());
            if (off[off.size() / 2] < best) { best = off[off.size() / 2]; pick = p; }
        }
        out.cameras[b] = pick * out.cameras[a];
    }
    std::vector<Pose> heads;   // from the headset to the first sensor's camera, for every flash
    auto guess = [&](const Moment& m) { return Inverse(out.cameras[m.seen[0].sensor]) * m.seen[0].pose; };
    for (const Moment& m : moments) heads.push_back(guess(m));

    // Then all places at once, sensors and headset, until every light lands on its dot in every picture.
    const int size = 6 * (n - 1);
    auto light = [](double d) { const double a = std::sqrt(d); return a <= 1.5 ? d : 1.5 * (2 * a - 1.5); };   // a wild dot counts less
    auto cost = [&](const std::vector<Pose>& cams, const Pose& head, const Moment& m) {
        double e = 0;
        for (const Seen& s : m.seen) for (const Pair& p : s.pairs) { const double d = Dist(lenses[s.sensor].Project(cams[s.sensor](head(p.light))), p.dot); e += p.weight * light(d * d); }
        return e;
    };
    auto total = [&](const std::vector<Pose>& cams, const std::vector<Pose>& at) { double e = 0; for (size_t i = 0; i < moments.size(); ++i) e += cost(cams, at[i], moments[i]); return e; };
    auto adjust = [&] {
        double err = total(out.cameras, heads), damp = 1e-3;
        for (int round = 0; round < 40; ++round) {
            struct Block { double A[6][6]{}, g[6]{}; std::vector<double> B; };
            std::vector<Block> blocks(moments.size());
            std::vector<double> C(size * size), c(size);
            constexpr double eps = 1e-6;
            for (size_t i = 0; i < moments.size(); ++i) {
                Block& b = blocks[i];
                b.B.assign(6 * std::max(1, size), 0);
                Pose moved[6];
                for (int k = 0; k < 6; ++k) { double d[6]{}; d[k] = eps; moved[k] = Nudged(heads[i], d); }
                for (const Seen& s : moments[i].seen) {
                    const Pose& cam = out.cameras[s.sensor];
                    Pose shifted[6];
                    if (s.sensor) for (int k = 0; k < 6; ++k) { double d[6]{}; d[k] = eps; shifted[k] = Nudged(cam, d); }
                    const int at = 6 * (s.sensor - 1);
                    for (const Pair& p : s.pairs) {
                        const Lens& lens = lenses[s.sensor];
                        const V3 x = heads[i](p.light);
                        const P2 q = lens.Project(cam(x)), r{ p.dot.x - q.x, p.dot.y - q.y };
                        const double a = std::hypot(r.x, r.y), w = p.weight * (a <= 1.5 ? 1 : 1.5 / a);
                        double h[6][2], e[6][2]{};
                        for (int k = 0; k < 6; ++k) { const P2 u = lens.Project(cam(moved[k](p.light))); h[k][0] = (u.x - q.x) / eps; h[k][1] = (u.y - q.y) / eps; }
                        if (s.sensor) for (int k = 0; k < 6; ++k) { const P2 u = lens.Project(shifted[k](x)); e[k][0] = (u.x - q.x) / eps; e[k][1] = (u.y - q.y) / eps; }
                        for (int k = 0; k < 6; ++k) {
                            b.g[k] += w * (h[k][0] * r.x + h[k][1] * r.y);
                            for (int l = 0; l < 6; ++l) b.A[k][l] += w * (h[k][0] * h[l][0] + h[k][1] * h[l][1]);
                            if (!s.sensor) continue;
                            c[at + k] += w * (e[k][0] * r.x + e[k][1] * r.y);
                            for (int l = 0; l < 6; ++l) {
                                C[(at + k) * size + at + l] += w * (e[k][0] * e[l][0] + e[k][1] * e[l][1]);
                                b.B[k * size + at + l] += w * (h[k][0] * e[l][0] + h[k][1] * e[l][1]);
                            }
                        }
                    }
                }
            }
            bool better = false, done = false;
            for (int tries = 0; tries < 8 && !better; ++tries) {
                // The headset's places are solved out of the way first, which leaves only the sensors: a few numbers.
                std::vector<double> S = C, v = c;
                for (int k = 0; k < size; ++k) S[k * size + k] *= 1 + damp;
                std::vector<std::vector<double>> solved(moments.size());   // A^-1 (g, B)
                bool good = true;
                for (size_t i = 0; i < moments.size() && good; ++i) {
                    const Block& b = blocks[i];
                    std::vector<double> A(36), rhs(6 * (size + 1));
                    for (int k = 0; k < 6; ++k) {
                        for (int l = 0; l < 6; ++l) A[k * 6 + l] = b.A[k][l] * (k == l ? 1 + damp : 1);
                        rhs[k * (size + 1)] = b.g[k];
                        for (int l = 0; l < size; ++l) rhs[k * (size + 1) + 1 + l] = b.B[k * size + l];
                    }
                    good = Eliminate(A, 6, rhs, size + 1);
                    for (int a = 0; a < size; ++a) for (int k = 0; k < 6; ++k) {
                        const double w = b.B[k * size + a];
                        if (w == 0) continue;
                        v[a] -= w * rhs[k * (size + 1)];
                        for (int l = 0; l < size; ++l) S[a * size + l] -= w * rhs[k * (size + 1) + 1 + l];
                    }
                    solved[i] = std::move(rhs);
                }
                good = good && (!size || Eliminate(S, size, v, 1));
                if (good) {
                    std::vector<Pose> cams = out.cameras, at = heads;
                    for (int s = 1; s < n; ++s) cams[s] = Nudged(cams[s], &v[6 * (s - 1)]);
                    for (size_t i = 0; i < moments.size(); ++i) {
                        double d[6];
                        for (int k = 0; k < 6; ++k) { d[k] = solved[i][k * (size + 1)]; for (int l = 0; l < size; ++l) d[k] -= solved[i][k * (size + 1) + 1 + l] * v[l]; }
                        at[i] = Nudged(at[i], d);
                    }
                    const double e = total(cams, at);
                    if (e < err) { better = true; done = err - e < 1e-7 * err; err = e; out.cameras = std::move(cams); heads = std::move(at); }
                }
                damp = better ? damp * 0.2 : damp * 10;
            }
            if (!better || done) break;
        }
    };
    adjust();
    // Now that it is known about where the sensors are, one that has it right tells another how the headset really leans.
    moments.clear(); heads.clear();
    for (Moment m : all) {
        const auto right = std::find_if(m.seen.begin(), m.seen.end(), [](const Seen& e) { return !e.wrong; });
        if (right == m.seen.end()) continue;
        const Pose head = Inverse(out.cameras[right->sensor]) * right->pose;
        for (Seen& e : m.seen) if (e.wrong) {
            const Pose near_by = out.cameras[e.sensor] * head;
            Pose at = near_by;
            if (Refine(at, e.pairs, lenses[e.sensor], 12) > 1 || Between(at.Turn(m.up), usual[e.sensor]) > 4 || Len(at.t - near_by.t) > 0.15 || Between(at, near_by) > 6) continue;
            e.pose = at;
            e.wrong = false;
        }
        m.seen.erase(std::remove_if(m.seen.begin(), m.seen.end(), [](const Seen& e) { return e.wrong; }), m.seen.end());
        if (m.seen.size() < least) continue;
        heads.push_back(head);
        moments.push_back(std::move(m));
    }
    adjust();   // what one sensor says about the headset is rough: only after this it shows what really does not fit
    // Without the flashes that do not fit, once more.
    for (size_t i = moments.size(); i-- > 0;) {
        double e = 0; size_t k = 0;
        for (const Seen& s : moments[i].seen) for (const Pair& p : s.pairs) { const double d = Dist(lenses[s.sensor].Project(out.cameras[s.sensor](heads[i](p.light))), p.dot); e += p.weight * d * d; ++k; }
        if (std::sqrt(e / std::max<size_t>(1, k)) > 2) { moments.erase(moments.begin() + i); heads.erase(heads.begin() + i); }
    }
    for (auto& l : links) std::fill(l.begin(), l.end(), 0);
    for (const Moment& m : moments) for (const Seen& a : m.seen) for (const Seen& b : m.seen) if (a.sensor != b.sensor) ++links[a.sensor][b.sensor];
    if (moments.size() < 5 || (n > 1 && Tied(links) < 5)) return out;
    adjust();

    double e = 0; size_t k = 0;
    std::vector<V3> ups, places;
    for (size_t i = 0; i < moments.size(); ++i) {
        for (const Seen& s : moments[i].seen) for (const Pair& p : s.pairs) { const double d = Dist(lenses[s.sensor].Project(out.cameras[s.sensor](heads[i](p.light))), p.dot); e += p.weight * d * d; ++k; }
        ups.push_back(heads[i].Turn(moments[i].up));
        places.push_back(heads[i].t);
    }
    out.miss = std::sqrt(e / std::max<size_t>(1, k));
    out.used = (int)moments.size();
    out.up = Unit(Middle(ups));
    out.middle = Middle(places);
    out.from = std::move(moments);
    out.ok = true;
    return out;
}

// Works it out twice, each time from other places, and says how far apart the two answers are. That is the only honest
// way to tell how exact it is: a small miss in the pictures says little. Or, by_place false, from every other
// flash, which shows how much is chance but not what is off the same way every time.
struct Twice { bool ok = false; double metres = 0, degrees = 0; };
inline Twice SolveTwice(const std::vector<Moment>& moments, const std::vector<Lens>& lenses, bool by_place) {
    Twice out;
    if (lenses.size() < 2) { out.ok = true; return out; }
    std::vector<const Moment*> places;
    std::vector<size_t> number;
    for (const Moment& m : moments) {
        const auto p = std::find_if(places.begin(), places.end(), [&](const Moment* o) { return SamePlace(*o, m); });
        number.push_back(p - places.begin());
        if (p == places.end()) places.push_back(&m);
    }
    std::vector<Moment> half[2];
    for (size_t i = 0; i < moments.size(); ++i) half[(by_place ? number[i] : i) & 1].push_back(moments[i]);
    const Solved a = SolveRoom(std::move(half[0]), lenses), b = SolveRoom(std::move(half[1]), lenses);
    if (!a.ok || !b.ok) return out;
    out.ok = true;
    for (size_t i = 1; i < lenses.size(); ++i) {
        const Pose x = Inverse(a.cameras[i]), y = Inverse(b.cameras[i]);
        out.metres = std::max(out.metres, Len(x.t - y.t));
        out.degrees = std::max(out.degrees, Between(x, y));
    }
    return out;
}

// ---- Putting it in the room ----

struct Fitted { Layout layout; bool kept = false; std::vector<std::string> moved; };   // kept: the room stays where it was

// If the sensors were placed before, the room stays lined up with those that have not moved since. Those are the most
// that still are the same way from each other: that is far more exact than what gravity says, which differs a degree
// or so every time. With just one left, gravity has to tell whether it was tilted. If there is no telling which one
// moved, the room starts anew.
inline Fitted FitRoom(const Solved& s, const std::vector<std::string>& serials, const Layout* before, int places = 0) {
    Fitted out;
    // Level, the first sensor in front, the middle of where the headset was as the middle.
    const V3 to = s.middle * -1;
    V3 back = to * -1 + s.up * Dot(to, s.up);
    if (Len(back) < 0.05) back = V3{ 0, 0, -1 } - s.up * -s.up.z;   // it was right below: the way the sensor looks
    back = Unit(back);
    Pose room;   // from the first camera
    room.r[0] = Cross(s.up, back); room.r[1] = s.up; room.r[2] = back;
    room.t = room.Turn(s.middle) * -1;
    for (size_t i = 0; i < s.cameras.size(); ++i) out.layout.sensors.push_back({ serials[i], room * Inverse(s.cameras[i]) });
    out.layout.places = out.layout.level = places;
    if (!before) return out;

    struct Match { Pose now, was; std::string serial; };
    std::vector<Match> both;
    for (const Placed& p : out.layout.sensors) for (const Placed& o : before->sensors) if (p.serial == o.serial) both.push_back({ p.pose, o.pose, p.serial });
    size_t most = 0;
    bool sure = false;
    std::vector<char> stayed;
    for (const Match& a : both) {
        std::vector<char> same;
        for (const Match& b : both) {
            const Pose now = Inverse(a.now) * b.now, was = Inverse(a.was) * b.was;
            same.push_back(Len(now.t - was.t) < 0.05 && Between(now, was) < 2.5);
        }
        const size_t n = std::count(same.begin(), same.end(), 1);
        if (n == 1 && Between(a.now.r[1], a.was.r[1]) > 3) continue;   // tilted
        if (n > most) { most = n; sure = true; stayed = same; }
        else if (n == most && same != stayed) sure = false;   // two answers that are just as good
    }
    if (!most || !sure) return out;
    out.kept = true;
    // Gravity is a degree or so off every time, another way each time. So with sensors that have not moved, up is the
    // middle of what it was before and what it is now. Old ones count for so much at most: a room can change slowly.
    if (most > 1 || both.size() == 1) {
        const double old = std::clamp(before->level ? before->level : before->places, 1, 60), fresh = std::max(1, places);
        V3 up;
        for (size_t i = 0; i < both.size(); ++i) if (stayed[i]) up = up + both[i].now.Turn(Inverse(both[i].was).Turn({ 0, 1, 0 }));   // the old up, in the new room
        up = Unit(Unit(up) * old + V3{ 0, 1, 0 } * fresh);
        const V3 axis = Cross(up, { 0, 1, 0 });
        const double s1 = Len(axis), angle = std::atan2(s1, up.y);
        double d[6]{};
        if (s1 > 1e-9) { d[0] = axis.x * angle / s1; d[1] = axis.y * angle / s1; d[2] = axis.z * angle / s1; }
        const Pose right = Nudged(Pose{}, d);
        for (Placed& p : out.layout.sensors) p.pose = right * p.pose;
        for (Match& m : both) m.now = right * m.now;
        out.layout.level = (int)(old + fresh);
    }
    // Turned about up and shifted, until those that stayed are where they were, as near as they get.
    V3 now, was;
    double across = 0, along = 0;
    for (size_t i = 0; i < both.size(); ++i) {
        if (!stayed[i]) { out.moved.push_back(both[i].serial); continue; }
        now = now + both[i].now.t * (1.0 / most); was = was + both[i].was.t * (1.0 / most);
        for (int k = 0; k < 3; ++k) {
            const V3 x = Column(both[i].now, k), y = Column(both[i].was, k);
            across += y.x * x.z - y.z * x.x; along += y.x * x.x + y.z * x.z;
        }
    }
    for (size_t i = 0; i < both.size(); ++i) if (stayed[i]) {   // sensors far apart say it better than how each one is turned
        const V3 x = both[i].now.t - now, y = both[i].was.t - was;
        across += 4 * (y.x * x.z - y.z * x.x); along += 4 * (y.x * x.x + y.z * x.z);
    }
    const double turn = std::atan2(across, along), c = std::cos(turn), z = std::sin(turn);
    Pose line;
    line.r[0] = { c, 0, z }; line.r[2] = { -z, 0, c };
    line.t = was - line.Turn(now);
    for (Placed& p : out.layout.sensors) p.pose = line * p.pose;
    // One that is unplugged right now is still where it was.
    for (const Placed& o : before->sensors) if (std::none_of(serials.begin(), serials.end(), [&](auto& n) { return n == o.serial; })) out.layout.sensors.push_back(o);
    return out;
}
