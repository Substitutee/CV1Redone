// The steps are the ones Oculus uses (dots, fast match, slow match, check), written from scratch:
//   1. Find the bright dots in the picture and follow each one from picture to picture.
//   2. Headset: read each dot's blink code, which says exactly which light it is.
//      Touch: its lights do not blink a code, so try triangles of dots against triangles of its lights.
//   3. Three dots give a position. Keep the position that explains the most dots.
//   4. From then on look for the lights close to where they were (fast), and only start over when lost.
#define STC_BUILD
#include "sensortrackingcheck.h"
#include "sight.h"
#include <windows.h>
#include <array>
#include <cstring>
#include <random>

namespace {
constexpr int kW = 1280, kH = 960;
constexpr int kBright = 48;          // a dot's brightest part is at least this
constexpr double kFacing = 0.25;     // a light can be visible when it points this much towards the sensor,
constexpr double kFacingWell = 0.5;  // and should be from here on
#ifndef STC_SEARCH_MS
#define STC_SEARCH_MS 1500
#endif
constexpr int kSearchMs = STC_SEARCH_MS;   // the longest one slow search may take
#ifndef STC_GOOD
#define STC_GOOD 0.93
#endif
constexpr double kGoodEnough = STC_GOOD;   // stop searching from this score

struct Dot2 {
    P2 at; double glow = 0; float w = 0, h = 0;
    P2 refinement{}; // additional centroid precision for the second view
    P2 center() const { return { at.x + refinement.x, at.y + refinement.y }; }
    int id = 0;                      // stays the same while the dot is followed
    std::array<float, 10> past{};    // brightness in the last ten pictures
    int seen = 0;
    P2 speed;
    int blink = -1;                  // its blink code, turned so that bit 0 is step 0 (-1: not known)
    bool room = false;               // in a spot that is always lit: probably a lamp and not one of ours
};

int Bits(int v) { int n = 0; for (; v; v &= v - 1) ++n; return n; }
bool Differs(int blink, int code) { return blink >= 0 && code >= 0 && Bits(blink ^ code) > 2; }

// Middle, size and brightness of one dot: the pixels from floor up in this box and a little around it.
void Measure(const unsigned char* g, int x0, int y0, int x1, int y1, int floor, int around, std::vector<Dot2>& out) {
    double s = 0, sx = 0, sy = 0, bx = 0, by = 0;
    int n = 0, lx = kW, hx = 0, ly = kH, hy = 0;
    for (int y = std::max(0, y0 - around); y < std::min(kH, y1 + around); ++y)
        for (int x = std::max(0, x0 - around); x < std::min(kW, x1 + around); ++x) {
            const int v = g[y * kW + x];
            if (v < floor) continue;
            s += v; sx += (double)v * x; sy += (double)v * y; ++n;
            bx += x; by += y;
            lx = std::min(lx, x); hx = std::max(hx, x); ly = std::min(ly, y); hy = std::max(hy, y);
        }
    if (n < 3) return;
    Dot2 d;
    d.at = { sx / s, sy / s };
    // Subtract the threshold pedestal so edge pixels enter the centroid
    // continuously. Split or very bright blobs keep the original center.
    const double mass = s - n * floor;
    if (around && n >= 4 && mass > n * 18 && s < n * 235 && hx - lx < 8 && hy - ly < 8) {
        const P2 core{ (sx - bx * floor) / mass, (sy - by * floor) / mass };
        if (Dist(core, d.at) <= 0.25) d.refinement = { core.x - d.at.x, core.y - d.at.y };
    }
    // Brightness is always measured the same way, or a dot would seem to blink when only its size changes.
    for (int y = std::max(0, y0 - 4); y < std::min(kH, y1 + 4); ++y)
        for (int x = std::max(0, x0 - 4); x < std::min(kW, x1 + 4); ++x) { const int v = g[y * kW + x]; if (v >= 20) d.glow += v; }
    d.w = (float)(hx - lx + 1); d.h = (float)(hy - ly + 1);
    out.push_back(d);
}

// A large bright patch: one strong light, or several whose glow runs together. The bar is raised step by step, and
// wherever that breaks the patch into separate pieces, each piece is looked at on its own.
void Split(const unsigned char* g, int bx0, int by0, int bx1, int by1, std::vector<Dot2>& out) {
    static const int kLevel[] = { kBright, 64, 85, 113, 150, 190, 230 };
    constexpr int kLevels = 7;
    const int w = bx1 - bx0, h = by1 - by0;
    struct Piece { int x0, y0, x1, y1, n, peak; std::vector<int> at; };
    std::vector<char> seen(w * h);
    auto pieces = [&](const std::vector<int>& of, int level) {
        std::vector<Piece> r;
        for (int i : of) seen[i] = g[(by0 + i / w) * kW + bx0 + i % w] >= level;
        std::vector<int> stack;
        for (int i : of) {
            if (!seen[i]) continue;
            Piece p{ w, h, 0, 0, 0, 0, {} };
            stack.push_back(i); seen[i] = 0;
            while (!stack.empty()) {
                const int c = stack.back(), x = c % w, y = c / w; stack.pop_back();
                p.at.push_back(c); ++p.n; p.peak = std::max(p.peak, (int)g[(by0 + y) * kW + bx0 + x]);
                p.x0 = std::min(p.x0, x); p.x1 = std::max(p.x1, x + 1); p.y0 = std::min(p.y0, y); p.y1 = std::max(p.y1, y + 1);
                if (x > 0 && seen[c - 1]) { seen[c - 1] = 0; stack.push_back(c - 1); }
                if (x < w - 1 && seen[c + 1]) { seen[c + 1] = 0; stack.push_back(c + 1); }
                if (y > 0 && seen[c - w]) { seen[c - w] = 0; stack.push_back(c - w); }
                if (y < h - 1 && seen[c + w]) { seen[c + w] = 0; stack.push_back(c + w); }
            }
            r.push_back(std::move(p));
        }
        return r;
    };
    auto look = [&](auto& self, const Piece& p, int level) -> int {
        const size_t before = out.size();
        // Is there more than one light in here?
        for (int up = level + 1; up < kLevels; ++up) {
            auto parts = pieces(p.at, kLevel[up]);
            parts.erase(std::remove_if(parts.begin(), parts.end(), [&](const Piece& q) { return q.n < 4 || (q.n < 10 && q.peak < kLevel[up] * 1.15); }), parts.end());
            if (parts.size() < 2) continue;
            for (const Piece& q : parts) self(self, q, up);
            return (int)(out.size() - before);
        }
        // One light: its bright core, because the glow around it is lopsided near a wall or a hand.
        const int floor = std::max(kLevel[level], p.peak * 3 / 4);
        for (const Piece& q : pieces(p.at, floor)) {
            const int qw = q.x1 - q.x0, qh = q.y1 - q.y0;
            if (q.n < 4 || q.peak < p.peak * 9 / 10 || qw > 45 || qh > 45 || qw > 3 * qh + 2 || qh > 3 * qw + 2) continue;
            if (q.n < qw * qh * 0.5) continue;   // a lit edge or a reflection, not a round light
            Measure(g, bx0 + q.x0, by0 + q.y0, bx0 + q.x1, by0 + q.y1, floor, 0, out);
        }
        return (int)(out.size() - before);
    };
    Piece all{ 0, 0, w, h, 0, 0, {} };
    all.at.resize(w * h);
    for (int i = 0; i < w * h; ++i) all.at[i] = i;
    for (const Piece& p : pieces(all.at, kBright)) if (p.n >= 3) look(look, p, 0);
}

// Bright spots, joined from runs of bright pixels.
std::vector<Dot2> FindDots(const unsigned char* g) {
    struct Run { int x0, x1, y, group; };
    static thread_local std::vector<Run> runs;
    static thread_local std::vector<int> parent;
    runs.clear(); parent.clear();
    auto root = [&](int a) { while (parent[a] != a) a = parent[a] = parent[parent[a]]; return a; };
    size_t above = 0, here = 0;
    for (int y = 0; y < kH; ++y) {
        const unsigned char* row = g + y * kW;
        const size_t start = runs.size();
        for (int x = 0; x < kW;) {
            if ((x & 7) == 0 && x + 8 <= kW) {   // skip dark stretches eight pixels at a time
                unsigned long long v; std::memcpy(&v, row + x, 8);
                if (!((v | (v << 1) | (v << 2)) & 0x8080808080808080ull) ) { x += 8; continue; }
            }
            if (row[x] < kBright) { ++x; continue; }
            int e = x; while (e < kW && row[e] >= kBright) ++e;
            int group = -1;
            while (above < here && runs[above].x1 < x) ++above;
            for (size_t i = above; i < here && runs[i].x0 <= e; ++i) {
                const int r = root(runs[i].group);
                if (group < 0) group = r; else parent[r] = group;
            }
            if (group < 0) { group = (int)parent.size(); parent.push_back(group); }
            runs.push_back({ x, e, y, group });
            x = e;
        }
        above = start; here = runs.size();
        if (runs.size() > 20000) return {};   // the room is far too bright
    }
    struct Box { int x0 = kW, y0 = kH, x1 = 0, y1 = 0, n = 0; };
    std::vector<Box> box(parent.size());
    for (const Run& r : runs) {
        Box& b = box[root(r.group)];
        b.x0 = std::min(b.x0, r.x0); b.x1 = std::max(b.x1, r.x1); b.y0 = std::min(b.y0, r.y); b.y1 = std::max(b.y1, r.y + 1); b.n += r.x1 - r.x0;
    }
    std::vector<Dot2> dots;
    for (const Box& b : box) {
        const int w = b.x1 - b.x0, h = b.y1 - b.y0;
        if (b.n < 3 || w > 500 || h > 500) continue;
        if (w <= 8 && h <= 8) {
            if (w <= 3 * h + 2 && h <= 3 * w + 2) Measure(g, b.x0, b.y0, b.x1, b.y1, 20, 2, dots);
        } else {
            Split(g, b.x0, b.y0, b.x1, b.y1, dots);
        }
    }
    if (dots.size() > 250) {   // keep the brightest
        std::sort(dots.begin(), dots.end(), [](auto& a, auto& b) { return a.glow > b.glow; });
        dots.resize(250);
    }
    return dots;
}

constexpr double kCertain = 8;

struct Match { std::vector<Pair> pairs; std::vector<int> dots, lights; int expected = 0; double miss = 1e9; };

bool Sane(const Pose& p) { const double d = Len(p.t); return p.t.z > -0.2 && d > 0.12 && d < 6; }

// Which lights should be visible from here, and which dot sits where each one should be.
Match Explain(const Pose& pose, const Model& m, const std::vector<Dot2>& dots, const std::vector<char>& taken, const Lens& lens, double reach, P2 shift = {}, bool covered = false) {
    Match r;
    struct Near { double d; int light, dot; };
    std::vector<Near> close;
    std::vector<double> weight(m.size(), 1.0);
    for (int i = 0; i < (int)m.size(); ++i) {
        const V3 p = pose(m[i].pos);
        const double facing = -Dot(pose.Turn(m[i].facing), Unit(p));
        if (p.z < 0.02 || facing < kFacing) continue;
        // The headset's lights shine through a cover. Seen from the side their glow is off by a few pixels, and by
        // a different amount in every flash, so those count as found with more slack but hardly move the position.
        if (covered) weight[i] = std::pow(std::clamp((facing - 0.15) / 0.45, 0.05, 1.0), 4);
        P2 q = lens.Project(p);
        q.x += shift.x; q.y += shift.y;
        if (q.x < 4 || q.y < 4 || q.x > kW - 5 || q.y > kH - 5) continue;
        const size_t before = close.size();
        for (int j = 0; j < (int)dots.size(); ++j) {
            if (taken[j] || Differs(dots[j].blink, m[i].code)) continue;
            const double dx = dots[j].at.x - q.x, dy = dots[j].at.y - q.y;
            if (std::fabs(dx) < reach && std::fabs(dy) < reach && dx * dx + dy * dy < reach * reach) close.push_back({ dx * dx + dy * dy, i, j });
        }
        if (facing >= kFacingWell || close.size() > before) ++r.expected;
    }
    std::sort(close.begin(), close.end(), [](auto& a, auto& b) { return a.d < b.d; });
    std::vector<char> usedL(m.size()), usedD(dots.size());
    double e = 0, total = 0;
    for (const Near& n : close) {
        if (usedL[n.light] || usedD[n.dot]) continue;
        usedL[n.light] = usedD[n.dot] = 1;
        r.pairs.push_back({ m[n.light].pos, dots[n.dot].at, weight[n.light] });
        r.lights.push_back(n.light); r.dots.push_back(n.dot);
        e += weight[n.light] * n.d; total += weight[n.light];
    }
    if (!r.pairs.empty()) r.miss = std::sqrt(e / total);
    return r;
}

// Adjusts the position and the matching together. True if it holds up.
bool Settle(Pose& pose, Match& out, const Model& m, const std::vector<Dot2>& dots, const std::vector<char>& taken, const Lens& lens, double reach, P2 shift, int least, double share = 0.6, bool covered = false) {
    Match r = Explain(pose, m, dots, taken, lens, reach, shift, covered);
    for (int i = 0; i < 3; ++i) {
        if ((int)r.pairs.size() < 4) return false;
        Refine(pose, r.pairs, lens, i ? 4 : 10);
        if (!Sane(pose)) return false;
        r = Explain(pose, m, dots, taken, lens, covered ? 6.0 : i ? 2.5 : 4.0, {}, covered);
    }
    out = std::move(r);
    // Oculus' rule: three quarters of the share it hopes to see (here 80%). A few lights are always hidden.
    return (int)out.pairs.size() >= std::max(least, (int)std::ceil(share * out.expected)) && out.miss < 1.5;
}

double Sure(const Match& m) {
    if (!m.expected) return 0;
    const double seen = std::min(1.0, m.pairs.size() / (0.9 * m.expected));    // lights found of those that should show
    const double fit = std::exp(-(m.miss / 2.5) * (m.miss / 2.5));             // how exactly they line up
    const double enough = 1 - std::pow(0.5, (double)m.pairs.size() - 2);       // few dots can agree by chance
    return seen * fit * enough;
}

// How badly a match explains the picture: misses in units of the usual half pixel, plus lights that should show but don't.
double Cost(const Match& m) { return m.pairs.size() * std::min(9.0, m.miss * m.miss / 0.25) + 4.0 * (m.expected - (int)m.pairs.size()); }

struct Body {   // one thing to look for
    int kind = 0;
    Model model;
    bool locked = false;
    Pose pose;
    Match match;
    P2 middle, speed;
    Pose before;                // where it was one picture earlier
    bool steady = false;        // seen in both of the last two pictures
    std::vector<int> ids;       // the dots it was matched to
    int good = 0, lost = 0, poor = 0;   // poor: pictures in a row with a doubtful fit
    float sure = 0, instant = 0;   // smoothed, and in the last picture
    float box[4]{};     // what is drawn: left, top, right, bottom
    bool On() const { return locked && lost < 2; }   // in sight right now
    double odds = kCertain;   // Touch: how much better this side fits than the other one
};
}  // namespace

struct Stc {
    bool calibrating = false;
    Lights lights;
    Lens lens;
    std::vector<Dot2> dots;   // of the last picture
    int nextId = 1;
    unsigned pictures = 0, searches = 0;
    unsigned hand_looks = 0;
    int checking = -1;   // the Touch (0 left, 1 right) whose side is still in doubt
    std::vector<Body> bodies{ Body{ STC_HEADSET }, Body{ STC_HEADSET }, Body{ STC_TOUCH_LEFT }, Body{ STC_TOUCH_RIGHT } };   // front, back strap, Touch
    std::minstd_rand random{ 1 };

    // The slow search for a Touch runs beside the pictures, on a copy of the dots.
    std::thread searcher;
    std::mutex lock;
    std::atomic<bool> quit{ false };
    struct Job { bool ready = false, lamps = false; Model model[2]; std::vector<Dot2> dots; Lens lens; } job;   // left, right; empty = not wanted
    struct Answer { bool ready = false; double score = 0, cost = 0; Pose pose; std::vector<int> ids, lights; } answer[2];
    bool answered = false;
    std::atomic<bool> searching{ false };

    explicit Stc(bool talk = true) : lights(talk) { searcher = std::thread(&Stc::Search, this); }
    ~Stc() { quit = true; searcher.join(); }

    void Follow(std::vector<Dot2> now) {
        struct Near { double d; int a, b; };
        std::vector<Near> close;
        for (int i = 0; i < (int)dots.size(); ++i) {
            P2 speed = dots[i].speed;
            if (dots[i].seen < 2) {   // a new dot moves like its neighbours
                double sum = 0; P2 s;
                for (const Dot2& o : dots) {
                    const double d = Dist(o.at, dots[i].at);
                    if (o.seen < 2 || d > 80) continue;
                    const double w = 1 / (d + 5);
                    s.x += o.speed.x * w; s.y += o.speed.y * w; sum += w;
                }
                if (sum > 0) speed = { s.x / sum, s.y / sum };
            }
            const P2 guess{ dots[i].at.x + speed.x, dots[i].at.y + speed.y };
            for (int j = 0; j < (int)now.size(); ++j) {
                const double d = Dist(guess, now[j].at);
                if (d < 35) close.push_back({ d, i, j });
            }
        }
        std::sort(close.begin(), close.end(), [](auto& a, auto& b) { return a.d < b.d; });
        std::vector<char> ua(dots.size()), ub(now.size());
        for (const Near& n : close) {
            if (ua[n.a] || ub[n.b]) continue;
            ua[n.a] = ub[n.b] = 1;
            Dot2& d = now[n.b]; const Dot2& o = dots[n.a];
            d.id = o.id; d.seen = std::min(o.seen + 1, 1000);
            d.speed = { d.at.x - o.at.x, d.at.y - o.at.y };
            std::copy(o.past.begin() + 1, o.past.end(), d.past.begin());
            d.past[9] = (float)d.glow;
        }
        for (Dot2& d : now) if (!d.id) { d.id = nextId++; d.seen = 1; d.past[9] = (float)d.glow; }
        dots = std::move(now);
    }

    // Spots that stay lit in the same place are remembered, so lamps and light strings are not taken for a Touch.
    std::vector<float> heat = std::vector<float>(kW / 4 * (kH / 4));
    void Room() {
        const bool start = clock < 60;   // what is lit from the start is a lamp right away, anything later only after a while
        for (float& h : heat) h *= 0.998f;
        for (Dot2& d : dots) {
            const int x = std::min(kW / 4 - 1, (int)d.at.x / 4), y = std::min(kH / 4 - 1, (int)d.at.y / 4);
            bool known = false;
            for (const Body& b : bodies) if (b.locked && b.instant > 0.85f && std::count(b.ids.begin(), b.ids.end(), d.id)) known = true;
            float most = 0;
            for (int i = std::max(0, y - 1); i <= std::min(kH / 4 - 1, y + 1); ++i)
                for (int j = std::max(0, x - 1); j <= std::min(kW / 4 - 1, x + 1); ++j) most = std::max(most, heat[i * (kW / 4) + j]);
            float& h = heat[y * (kW / 4) + x];
            h = known ? 0.0f : std::min(400.0f, h + (start ? 10.0f : 1.0f));
            d.room = !known && most > 250;
        }
    }

    // All headset lights share one ten-step clock that moves on by one step per picture. Every readable code votes
    // for where the clock is; flickering lamps vote at random and even out.
    float votes[10]{};
    unsigned clock = 0;
    int calibrationStep = -1;
    int Step() const {   // -1 while unclear
        if (calibrating && calibrationStep >= 0) return calibrationStep;
        int best = 0; float second = 0;
        for (int i = 1; i < 10; ++i) if (votes[i] > votes[best]) best = i;
        for (int i = 0; i < 10; ++i) if (i != best) second = std::max(second, votes[i]);
        // Calibration can lock earlier, but the winning phase must still be unambiguous.
        return votes[best] > (calibrating ? 8 : 12) && votes[best] > 1.5f * second ? (int)((best + clock) % 10) : -1;
    }
    static int Turned(int code, int step) { return (code >> (10 - step) | code << step) & 1023; }
    void Clock(const std::vector<int>& codes) {
        ++clock;
        for (float& v : votes) v *= 0.93f;
        for (size_t i = 0; i < dots.size(); ++i) {
            if (codes[i] < 0) continue;
            for (int step = 0; step < 10; ++step) {
                const int c = Turned(codes[i], step);
                for (int k = 0; k < 2; ++k) for (const Light& l : bodies[k].model) if (l.code == c) { votes[(step + 100000 - clock % 10) % 10] += dots[i].room ? 0.2f : 1.0f; }
            }
        }
        const int step = Step();
        for (size_t i = 0; i < dots.size(); ++i) dots[i].blink = step >= 0 && codes[i] >= 0 ? Turned(codes[i], step) : -1;
    }

    // The last ten flashes of a dot as bits, or -1 if it is not blinking a code.
    static int Code(const Dot2& d) {
        if (d.seen < 10) return -1;
        const auto [lo, hi] = std::minmax_element(d.past.begin(), d.past.end());
        if (*hi < *lo * 1.22f) return -1;
        const float mid = std::sqrt(*lo * *hi);
        int c = 0;
        for (int i = 0; i < 10; ++i) if (d.past[i] > mid) c |= 1 << i;
        // A real code has two clear levels; a lamp or noise is anything in between.
        double mean[2]{}, off = 0; int n[2]{};
        for (int i = 0; i < 10; ++i) { const int b = c >> i & 1; mean[b] += std::log(d.past[i]); ++n[b]; }
        for (int b = 0; b < 2; ++b) mean[b] /= n[b];
        for (int i = 0; i < 10; ++i) off += std::fabs(std::log(d.past[i]) - mean[c >> i & 1]) / 10;
        return off < 0.25 * (mean[1] - mean[0]) ? c : -1;
    }

    // How many of the matched dots blink the right code, less those that do not.
    int Agree(const Body& b, const Match& m) const {
        int n = 0;
        for (size_t i = 0; i < m.dots.size(); ++i) {
            const int blink = dots[m.dots[i]].blink;
            if (blink >= 0) n += Bits(blink ^ b.model[m.lights[i]].code) <= 1 ? 1 : -1;
        }
        return n;
    }

    // Finds the headset from the codes alone, wherever it is.
    bool FindHeadset(Body& b, const std::vector<char>& taken, Match& out) {
        std::vector<Pair> known;
        for (size_t i = 0; i < dots.size(); ++i) {
            if (dots[i].blink < 0 || taken[i]) continue;
            for (const Light& l : b.model) if (l.code == dots[i].blink) known.push_back({ l.pos, dots[i].at });
        }
        const int n = (int)known.size();
        if (n < 3) return false;
        struct Try { Pose pose; double score; };
        std::vector<Try> best;
        for (int tries = 0; tries < 60; ++tries) {
            const int i = random() % n, j = random() % n, k = random() % n;
            if (i == j || j == k || i == k) continue;
            const V3 p[3] = { known[i].light, known[j].light, known[k].light };
            const V3 r[3] = { lens.Ray(known[i].dot), lens.Ray(known[j].dot), lens.Ray(known[k].dot) };
            Pose s[4];
            for (int c = ThreePoint(p, r, s); c-- > 0;) {
                if (!Sane(s[c])) continue;
                double score = 0;
                for (const Pair& q : known) { const double d = Dist(lens.Project(s[c](q.light)), q.dot); if (d < 6) score += 1 - d / 12; }
                best.push_back({ s[c], score });
            }
        }
        std::sort(best.begin(), best.end(), [](auto& a, auto& b) { return a.score > b.score; });
        double top = 0;
        for (size_t i = 0; i < best.size() && i < 6; ++i) {
            Pose p = best[i].pose; Match m;
            if (!Settle(p, m, b.model, dots, taken, lens, 7, {}, 4, 0.4, true) || Agree(b, m) < 3) continue;
            const double s = Sure(m);
            if (s > top) { top = s; b.pose = p; out = std::move(m); }
        }
        return top > 0.3;
    }

    // Slow search: triangles of neighbouring dots against triangles of neighbouring lights.
    void Search() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::minstd_rand rnd(7);
        while (!quit) {
            Job j;
            { std::lock_guard<std::mutex> l(lock); if (job.ready) { j = std::move(job); job.ready = false; } }
            if (!j.ready) { Sleep(10); continue; }
            Answer both[2];
            std::minstd_rand other(rnd());
            std::thread left;
            if (!j.model[0].empty()) left = std::thread([&] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); both[0] = SearchOne(j, j.model[0], other); });
            if (!j.model[1].empty()) both[1] = SearchOne(j, j.model[1], rnd);
            if (left.joinable()) left.join();
            std::lock_guard<std::mutex> l(lock);
            answer[0] = std::move(both[0]); answer[1] = std::move(both[1]);
            answered = true;
        }
    }

    Answer SearchOne(const Job& j, const Model& model, std::minstd_rand& rnd) {
        Answer a;
        const int nd = (int)j.dots.size(), nl = (int)model.size();
        const std::vector<char> none(nd);
        std::vector<V3> rays(nd);
        for (int i = 0; i < nd; ++i) rays[i] = j.lens.Ray(j.dots[i].at);
        auto nearest = [](int n, int self, int keep, auto dist) {
            std::vector<std::pair<double, int>> v;
            for (int i = 0; i < n; ++i) if (i != self) v.push_back({ dist(i), i });
            const int k = std::min(keep, (int)v.size());
            std::partial_sort(v.begin(), v.begin() + k, v.end());
            std::vector<int> o; for (int i = 0; i < k; ++i) o.push_back(v[i].second);
            return o;
        };
        struct Tri { int a, b, c; };
        std::vector<Tri> tris;
        for (int i = 0; i < nl; ++i) {
            const auto nb = nearest(nl, i, 7, [&](int k) { return Dot(model[i].facing, model[k].facing) < 0.2 ? 9.0 : Len(model[i].pos - model[k].pos); });
            for (int b : nb) for (int c : nb)
                if (b != c && Dot(model[i].facing, model[b].facing) > 0.2 && Dot(model[i].facing, model[c].facing) > 0.2 && Dot(model[b].facing, model[c].facing) > 0) tris.push_back({ i, b, c });
        }
        std::vector<int> order(nd);
        for (int i = 0; i < nd; ++i) order[i] = i;
        std::vector<double> turn(nd);   // brighter dots tend to come first: lamps far away are dim
        for (int i = 0; i < nd; ++i) turn[i] = j.dots[i].glow * (0.2 + 0.8 * (rnd() % 1000) / 1000.0);
        std::sort(order.begin(), order.end(), [&](int a, int b) { return turn[a] > turn[b]; });
        double best = 0;
        const ULONGLONG until = GetTickCount64() + kSearchMs;
        for (int o = 0; o < nd && !quit && best < kGoodEnough && GetTickCount64() < until; ++o) {
            const int i = order[o];
            const auto nb = nearest(nd, i, 5, [&](int k) { return Dist(j.dots[i].at, j.dots[k].at); });
            for (size_t x = 0; x < nb.size() && !quit; ++x) for (size_t y = x + 1; y < nb.size(); ++y) {
                const V3 r[3] = { rays[i], rays[nb[x]], rays[nb[y]] };
                if (Dist(j.dots[i].at, j.dots[nb[y]].at) > 350) continue;
                for (const Tri& t : tris) {
                    const V3 p[3] = { model[t.a].pos, model[t.b].pos, model[t.c].pos };
                    Pose s[4];
                    for (int n = ThreePoint(p, r, s); n-- > 0;) {
                        if (!Sane(s[n]) || Len(s[n].t) > 3.5) continue;
                        bool faces = true;   // the three lights must point at the sensor
                        for (int q : { t.a, t.b, t.c }) if (Dot(s[n].Turn(model[q].facing), s[n](model[q].pos)) > 0) { faces = false; break; }
                        if (!faces) continue;
                        // Cheap check first: does any other light land on a dot?
                        int hits = 0, shown = 0;
                        for (int q = 0; q < nl && shown - hits < 5; ++q) {
                            if (q == t.a || q == t.b || q == t.c) continue;
                            const V3 at = s[n](model[q].pos);
                            if (Dot(s[n].Turn(model[q].facing), Unit(at)) > -0.4) continue;
                            ++shown;
                            const P2 u = j.lens.Project(at);
                            for (int e : nb) if (std::fabs(j.dots[e].at.x - u.x) < 6 && std::fabs(j.dots[e].at.y - u.y) < 6) { ++hits; break; }
                        }
                        if (hits < 1) continue;
                        Pose pose = s[n]; Match m;
                        if (!Settle(pose, m, model, j.dots, none, j.lens, 6, {}, 6) || m.miss > 0.8) continue;
                        if (m.pairs.size() < (j.lamps ? 0.85 : 0.7) * m.expected || (j.lamps && (m.miss > 0.6 || (m.pairs.size() < 7 && (m.miss > 0.35 || (int)m.pairs.size() < m.expected))))) continue;
                        const double v = Sure(m);
                        if (v <= best) continue;
                        best = v; a.cost = Cost(m); a.pose = pose; a.ids.clear();
                        for (int d : m.dots) a.ids.push_back(j.dots[d].id);
                        a.lights = m.lights;
                    }
                }
            }
        }
        a.score = best; a.ready = best > 0;
        return a;
    }

    // The box around the whole thing, from its known shape and position. The dots themselves would make it jump,
    // because every flash shows some of them better than others.
    void Outline(Body& b) const {
        float now[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
        for (const Light& l : b.model) {
            const V3 p = b.pose(l.pos);
            if (p.z < 0.02 || (b.kind == STC_HEADSET && Dot(b.pose.Turn(l.facing), Unit(p)) > -0.1)) continue;
            const P2 q = lens.Project(p);
            now[0] = std::min(now[0], (float)q.x); now[1] = std::min(now[1], (float)q.y);
            now[2] = std::max(now[2], (float)q.x); now[3] = std::max(now[3], (float)q.y);
        }
        for (int i = 0; i < 4; ++i) {
            now[i] = std::clamp(now[i], 0.0f, (float)(i & 1 ? kH : kW));
            const float step = now[i] - b.box[i];
            // Calm when it is still, immediate when it moves.
            b.box[i] = b.locked ? b.box[i] + step * std::clamp(std::fabs(step) / 6.0f, 0.15f, 1.0f) : now[i];
        }
    }

    // Fast: look near the last place. Several guesses of where it went, and the one that fits best counts.
    bool Track(Body& b, Match& r, std::vector<char> taken, int least, double share) {
        // The dots of the other Touch stay its own, also while it is out of sight for a moment.
        if (b.kind != STC_HEADSET) {
            const Body& other = bodies[b.kind == STC_TOUCH_LEFT ? 3 : 2];
            if (other.locked && other.lost < 10) for (size_t d = 0; d < dots.size(); ++d) if (std::count(other.ids.begin(), other.ids.end(), dots[d].id)) taken[d] = 1;
        }
        const bool head = b.kind == STC_HEADSET;
        const Pose last = b.pose;
        double best = 0;
        auto attempt = [&](Pose p, double reach, P2 shift) {
            Match m;
            if (best > 0.93 || !Settle(p, m, b.model, dots, taken, lens, reach, shift, least, share, head)) return;
            if (head && Agree(b, m) < 0) return;
            double s = Sure(m);
            int lamps = 0;
            for (int d : m.dots) lamps += dots[d].room;
            if (!head && (s < 0.45 || (lamps * 2 > (int)m.dots.size() && s < 0.85))) return;
            if (s > best) { best = s; b.pose = p; r = std::move(m); }
        };
        // 1. The same dots as before, wherever they went.
        std::vector<Pair> same;
        for (size_t i = 0; i < b.ids.size(); ++i)
            for (size_t d = 0; d < dots.size(); ++d)
                if (dots[d].id == b.ids[i] && !taken[d]) same.push_back({ b.model[b.match.lights[i]].pos, dots[d].at });
        if (same.size() >= 4) { Pose p = last; Refine(p, same, lens, 10); if (Sane(p)) attempt(p, 6, {}); }
        // 2. Moving and turning on as it did.
        if (b.steady) {
            const V3 col[3] = { { b.before.r[0].x, b.before.r[1].x, b.before.r[2].x }, { b.before.r[0].y, b.before.r[1].y, b.before.r[2].y }, { b.before.r[0].z, b.before.r[1].z, b.before.r[2].z } };
            Pose p;
            V3 turn[3];   // last * before^-1
            for (int i = 0; i < 3; ++i) turn[i] = { last.r[i].x * col[0].x + last.r[i].y * col[1].x + last.r[i].z * col[2].x, last.r[i].x * col[0].y + last.r[i].y * col[1].y + last.r[i].z * col[2].y, last.r[i].x * col[0].z + last.r[i].y * col[1].z + last.r[i].z * col[2].z };
            for (int i = 0; i < 3; ++i) p.r[i] = last.r[0] * turn[i].x + last.r[1] * turn[i].y + last.r[2] * turn[i].z;
            p.t = last.t * 2 - b.before.t;
            attempt(p, 10, {});
        }
        attempt(last, 12, b.speed);
        attempt(last, 12, {});
        // 4. Lost: the same thing turned the same way, but anywhere near. Put each of its lights on each dot in turn.
        if (best == 0 && b.lost > 0) {
            struct Spot { double score; Pose pose; };
            std::vector<Spot> spots;
            std::vector<int> free;
            const P2 was = lens.Project(last.t);
            const double reach = 120 + 25 * b.lost;
            for (size_t d = 0; d < dots.size(); ++d) if (!taken[d] && !dots[d].room && Dist(dots[d].at, was) < reach) free.push_back((int)d);
            if (free.size() > 40) free.clear();
            // As it was, and turned a little each way: more and more the longer it is gone.
            for (int way = 0; way < 7; ++way) {
                Pose from = last;
                if (way) {
                    const double a = ((way & 1) ? 1 : -1) * (0.2 + 0.2 * (b.lost % 4)), c = std::cos(a), s = std::sin(a);
                    const int u = ((way - 1) / 2 + 1) % 3, v = ((way - 1) / 2 + 2) % 3;
                    from.r[u] = last.r[u] * c - last.r[v] * s; from.r[v] = last.r[u] * s + last.r[v] * c;
                }
                std::vector<int> shown;
                for (int i = 0; i < (int)b.model.size(); ++i) {
                    const V3 at = from(b.model[i].pos);
                    if (at.z > 0.02 && -Dot(from.Turn(b.model[i].facing), Unit(at)) > 0.45) shown.push_back(i);
                }
                for (int i : shown) for (int d : free) {
                    if (Differs(dots[d].blink, b.model[i].code)) continue;
                    Pose p = from;
                    p.t = p.t + lens.Ray(dots[d].at) * Len(from(b.model[i].pos)) - from(b.model[i].pos);
                    double score = 0;
                    for (size_t n = 0; n < shown.size(); ++n) {
                        if (n == 5 && score < 1.2) break;
                        const P2 q = lens.Project(p(b.model[shown[n]].pos));
                        double close = 100;
                        for (int e : free) { const double dx = dots[e].at.x - q.x, dy = dots[e].at.y - q.y; close = std::min(close, dx * dx + dy * dy); }
                        score += 1 - close / 100;
                    }
                    if (score > 0.45 * shown.size()) spots.push_back({ score / shown.size(), p });
                }
            }
            std::sort(spots.begin(), spots.end(), [](auto& a, auto& b) { return a.score > b.score; });
            for (size_t i = 0; i < spots.size() && i < 12; ++i) {
                attempt(spots[i].pose, 12, {});
                if (best > 0) b.odds = std::min(b.odds, 4.0);   // have left and right compared again
                if (best > 0 && (best < 0.85 || r.miss > 0.6 || (int)r.pairs.size() < (r.miss < 0.35 ? 6 : 7) || (head && Agree(b, r) < 2))) { best = 0; b.pose = last; }
            }
        }
        b.before = last;
        return best > 0;
    }

    int Look(const unsigned char* gray, StcFound* found) {
        Model m;
        if (lights.Take(0, m)) {
            bodies[0].model.clear(); bodies[1].model.clear();
            for (const Light& l : m) bodies[l.pos.z < -0.1 ? 1 : 0].model.push_back(l);   // the strap bends, so it counts as its own thing
        }
        for (int k = 1; k < 3; ++k) if (lights.Take(k, m)) { bodies[1 + k].model = m; bodies[1 + k].locked = false; }

        Follow(FindDots(gray));
        std::vector<char> taken(dots.size());
        std::vector<int> codes(dots.size());
        for (size_t i = 0; i < dots.size(); ++i) codes[i] = Code(dots[i]);
        // During calibration the headset is deliberately held still. Do not discount
        // its blinking LEDs as stationary room lights. The code and pose checks still apply.
        if (!calibrating) Room();
        Clock(codes);

        Answer got[2];
        TakeAnswers(got);
        for (int n = 0; n < (int)bodies.size(); ++n) {
            Body& b = bodies[n];
            if (b.model.empty()) continue;
            const int least = b.kind == STC_HEADSET ? 4 : 5;
            const double share = b.kind == STC_HEADSET ? 0.4 : 0.6;   // the blink codes leave little room for a mix-up
            bool ok = false;
            Match r;
            if (b.locked) ok = Track(b, r, taken, least, share);
            if (!ok && b.kind == STC_HEADSET) ok = FindHeadset(b, taken, r);
            if (!ok && b.kind != STC_HEADSET && got[n - 2].ready) ok = FromSearch(n, got[n - 2], r, taken, least);
            if (ok && b.kind != STC_HEADSET) {   // a true fit is good to a third of a pixel; one that stays worse is a mix-up
                b.poor = r.miss > 0.8 ? b.poor + 1 : 0;
                if (b.poor > 8) { ok = false; b.poor = 0; b.lost = 100; }
            }
            if (ok && b.kind != STC_HEADSET) {   // two of them cannot be in the same place: the better fit stays
                Body& other = bodies[5 - n];
                if (other.locked && !other.lost && Len(other.pose.t - b.pose.t) < 0.06) {
                    if (Sure(r) <= other.instant) { ok = false; b.lost = 100; }
                    else { other.locked = false; other.good = 0; other.sure = other.instant = 0; for (int d : other.match.dots) if (n == 3 && d < (int)taken.size()) taken[d] = 0; }
                }
            }
            if (ok) {
                P2 mid;
                for (int d : r.dots) { taken[d] = 1; mid.x += dots[d].at.x / r.dots.size(); mid.y += dots[d].at.y / r.dots.size(); }
                b.speed = b.locked && !b.lost ? P2{ mid.x - b.middle.x, mid.y - b.middle.y } : P2{};
                b.steady = b.locked && !b.lost;
                b.middle = mid; b.match = std::move(r);
                b.ids.clear();
                for (int d : b.match.dots) b.ids.push_back(dots[d].id);
                Outline(b);
                b.locked = true; b.lost = 0; ++b.good;
                const float s = (float)(Sure(b.match) / (1 + std::exp(-b.odds)));
                b.sure = b.good == 1 || b.sure < 0.4f ? s : b.sure + (s - b.sure) * 0.2f;
                b.instant = (float)Sure(b.match);
            } else if (b.locked) {
                b.sure *= 0.9f; b.instant = 0; b.steady = false;
                if (++b.lost > 40) { b.locked = false; b.good = 0; b.sure = 0; }
            }
        }
        AskSearch(taken);

        int count = 0;
        for (int kind = 0; kind < STC_KINDS; ++kind) {
            const Body* best = nullptr;
            for (const Body& b : bodies) if (b.kind == kind && b.locked && b.lost <= 5 && b.good >= 3 && (!best || b.sure > best->sure + 0.15f)) best = &b;
            if (!best) continue;
            StcFound f{ kind, best->sure, best->box[0], best->box[1], best->box[2], best->box[3], (int)best->match.pairs.size(), (float)Len(best->pose.t) };
            found[count++] = f;
        }
        return count;
    }

    // Left and right rings are nearly mirror images, so one can pass for the other. When both claim the same dots
    // the better fit gets the name. While that is a close call both are compared again and again: the doubt shows
    // in the percentage, and the name changes if the other side turns out to fit better.
    void TakeAnswers(Answer got[2]) {
        {
            std::lock_guard<std::mutex> l(lock);
            if (!answered) return;
            got[0] = std::move(answer[0]); got[1] = std::move(answer[1]);
            answered = false; searching = false;
        }
        int shared = 0;
        for (int id : got[0].ids) shared += (int)std::count(got[1].ids.begin(), got[1].ids.end(), id);
        for (int side = 0; side < 2; ++side) {
            Body &b = bodies[2 + side], &other = bodies[3 - side];
            if (!b.On()) continue;
            Answer &mine = got[side], &rival = got[1 - side];
            if (side == checking) {
                if (shared >= 2) b.odds += 0.25 * (rival.cost - mine.cost);
                else if (mine.ready && !rival.ready) b.odds += 1;
                else if (rival.ready && !mine.ready) b.odds -= 1;
                else if (mine.ready) b.odds += 0.5;
                b.odds = std::min(b.odds, kCertain);
                if (b.odds < -1.5 && rival.ready) {   // it was the other one
                    other.odds = -b.odds;
                    b.locked = false; b.good = 0; b.sure = 0;
                    if (other.locked) { other.locked = false; other.good = 0; other.sure = 0; rival.ready = false; }   // both mixed up
                } else if (shared >= 2) rival.ready = false;
            }
            mine.ready = false;
            return;
        }
        if (shared >= 2) {
            const int win = got[0].cost < got[1].cost ? 0 : 1;
            bodies[2 + win].odds = std::min(kCertain, 0.25 * (got[1 - win].cost - got[win].cost));
            got[1 - win].ready = false;
        } else for (int side = 0; side < 2; ++side) if (got[side].ready) bodies[2 + side].odds = kCertain;
    }

    // Uses the searcher's answer: the dots it matched may have moved a little since.
    bool FromSearch(int body, Answer& a, Match& r, const std::vector<char>& taken, int least) {
        std::vector<Pair> pairs;
        for (size_t i = 0; i < a.ids.size(); ++i)
            for (size_t d = 0; d < dots.size(); ++d)
                if (dots[d].id == a.ids[i] && !taken[d]) pairs.push_back({ bodies[body].model[a.lights[i]].pos, dots[d].at });
        if (pairs.size() < 5) return false;
        Refine(a.pose, pairs, lens, 20);
        if (!Settle(a.pose, r, bodies[body].model, dots, taken, lens, 6, {}, least)) return false;
        if (Sure(r) < 0.7) return false;
        bodies[body].pose = a.pose;
        return true;
    }

    void AskSearch(const std::vector<char>& taken) {
        if (searching || clock < 45 || ++pictures % 3) return;   // the lamps have to be known first
        Body &l = bodies[2], &r = bodies[3];
        if (l.On() && r.On() && l.odds >= kCertain && r.odds >= kCertain) return;
        checking = -1;   // the one with the most doubt
        for (int i = 0; i < 2; ++i) {
            const Body& b = bodies[2 + i];
            if (b.On() && !bodies[3 - i].model.empty() && b.odds < kCertain && (checking < 0 || b.odds < bodies[2 + checking].odds)) checking = i;
        }
        std::vector<char> skip = taken;
        if (checking >= 0) for (int d : bodies[2 + checking].match.dots) if (d < (int)skip.size()) skip[d] = 0;
        Job next;
        for (int i = 0; i < 2; ++i) if (!bodies[2 + i].On() || checking >= 0) next.model[i] = bodies[2 + i].model;
        if (next.model[0].empty() && next.model[1].empty()) return;
        // Mostly only dots that are not lamps. Now and then all of them, for a Touch lying still, but then it has to fit very well.
        next.lamps = ++searches % 3 == 0;
        for (size_t d = 0; d < dots.size(); ++d) {
            bool head = false;
            for (int k = 0; k < 2; ++k) for (const Light& light : bodies[k].model) head |= dots[d].blink >= 0 && light.code == dots[d].blink;
            if (!skip[d] && !(head && !dots[d].room) && dots[d].seen > 2 && (next.lamps || !dots[d].room)) next.dots.push_back(dots[d]);
        }
        if (next.dots.size() < 5) return;
        std::lock_guard<std::mutex> guard(lock);
        next.lens = lens; next.ready = true;
        job = std::move(next);
        searching = true;
    }
};

STC_API Stc* StcOpen() { return new Stc; }
STC_API void StcClose(Stc* t) { delete t; }
STC_API bool StcRadio(Stc* t, unsigned char id[5]) { return t->lights.Radio(id); }
STC_API bool StcRecovery(Stc* t) { return t->lights.recovery(); }
STC_API void StcLens(Stc* t, const unsigned char* c) {
    float v[10];
    std::memcpy(v, c + 0x30, sizeof(v));
    if (!(v[0] > 300 && v[0] < 2000 && v[1] > 400 && v[1] < 900 && v[2] > 250 && v[2] < 700)) return;   // not calibration
    t->lens.f = v[0]; t->lens.cx = v[1]; t->lens.cy = v[2];
    for (int i = 0; i < 4; ++i) t->lens.k[i] = v[6 + i];
}
STC_API int StcLook(Stc* t, const unsigned char* gray, StcFound found[STC_KINDS]) { return t->Look(gray, found); }

// ---- For room.cpp: several sensors at once ----
Stc* StcWith(const Model& headset, bool calibrating) { Stc* t = new Stc(false); t->calibrating = calibrating; t->lights.Give(0, headset); return t; }
bool StcSight(Stc* t, const unsigned char* gray, Sight& out, const Pose* near_by, int calibrationStep) {
    t->calibrationStep = calibrationStep;
    out.phaseConfirmed = false;
    if (Body& h = t->bodies[0]; near_by && (!h.locked || h.lost)) {   // out of sight: look where it should be by now
        h.pose = h.before = *near_by;
        h.steady = false;
        if (!h.locked) { h.locked = true; h.lost = 1; }
    }
    StcFound found[STC_KINDS];
    t->Look(gray, found);
    const Body& b = t->bodies[0];
    out.step = t->Step();
    if (t->calibrating) {
        out.dots = (int)t->dots.size();
        out.rear = t->bodies[1].locked && !t->bodies[1].lost;
    }
    if (!b.locked || b.lost || (out.step < 0 && !near_by && !t->calibrating)) return false;
    if (t->calibrating && out.step >= 0 && b.match.pairs.size() >= 5 && b.match.miss < 1.5)
        out.phaseConfirmed = t->Agree(b, b.match) >= 3;
    out.pose = b.pose; out.pairs = b.match.pairs; out.miss = b.match.miss;
    return true;
}
Lens StcLensOf(const Stc* t) { return t->lens; }

// ---- Controllers, for tracker.cpp ----
// What is left of the last picture's dots without the headset's.
std::vector<P2> StcCenters(const Stc* t) {
    std::vector<P2> dots;
    dots.reserve(t->dots.size());
    for (const auto& dot : t->dots) dots.push_back(dot.center());
    return dots;
}

std::vector<char> StcFree(Stc* t) {
    std::vector<char> taken(t->dots.size());
    for (int k = 0; k < 2; ++k) {
        const Body& b = t->bodies[k];
        if (b.locked && !b.lost) for (int d : b.match.dots) if (d < (int)taken.size()) taken[d] = 1;
        for (size_t d = 0; d < taken.size(); ++d) for (const Light& l : b.model) if (t->dots[d].blink >= 0 && l.code == t->dots[d].blink) taken[d] = 1;
    }
    return taken;
}

// These dots are a controller: never lamps, also when it lies still for long or did so from the start.
void StcHandIs(Stc* t, const std::vector<int>& dots) {
    for (int d : dots) if (d < (int)t->dots.size()) {
        const int x = std::min(kW / 4 - 1, (int)t->dots[d].at.x / 4), y = std::min(kH / 4 - 1, (int)t->dots[d].at.y / 4);
        for (int i = std::max(0, y - 1); i <= std::min(kH / 4 - 1, y + 1); ++i)
            for (int j = std::max(0, x - 1); j <= std::min(kW / 4 - 1, x + 1); ++j) t->heat[i * (kW / 4) + j] = 0;
        t->dots[d].room = false;
    }
}

namespace {
void Fill(HandSight& out, const Pose& pose, Match&& m) { out.pose = pose; out.pairs = std::move(m.pairs); out.dots = std::move(m.dots); out.miss = m.miss; out.expected = m.expected; }

// Moves it, turned as it is, until the lights are on their dots.
void Shift(Pose& pose, const std::vector<Pair>& pairs, const Lens& lens) {
    for (int round = 0; round < 4; ++round) {
        std::vector<double> A(9), b(3);
        for (const Pair& p : pairs) {
            const V3 y = pose(p.light);
            if (y.z < 0.05) continue;
            const P2 now = lens.Project(y);
            const double ex = p.dot.x - now.x, ey = p.dot.y - now.y, eps = 1e-6, w = 1 / (1 + (ex * ex + ey * ey) / 9);
            double jx[3], jy[3];
            for (int k = 0; k < 3; ++k) { const P2 s = lens.Project(y + V3{ k == 0 ? eps : 0, k == 1 ? eps : 0, k == 2 ? eps : 0 }); jx[k] = (s.x - now.x) / eps; jy[k] = (s.y - now.y) / eps; }
            for (int k = 0; k < 3; ++k) { b[k] += w * (jx[k] * ex + jy[k] * ey); for (int m = 0; m < 3; ++m) A[k * 3 + m] += w * (jx[k] * jx[m] + jy[k] * jy[m]); }
        }
        for (int k = 0; k < 3; ++k) A[k * 4] += k == 2 ? 100 : 1;   // how far away is the hardest to tell, so it moves only for a reason
        if (!Eliminate(A, 3, b, 1)) return;
        pose.t = pose.t + V3{ b[0], b[1], b[2] };
    }
}
// "Up" as the controller has it.
V3 Vertical(const HandGuess& g, V3 up) {
    const V3* r = g.lights.r;
    return { r[0].x * up.x + r[1].x * up.y + r[2].x * up.z, r[0].y * up.x + r[1].y * up.y + r[2].y * up.z, r[0].z * up.x + r[1].z * up.y + r[2].z * up.z };
}
}  // namespace

bool StcHandNear(Stc* t, const Model& hand, const HandGuess& g, const std::vector<char>& taken, HandSight& out, bool confirm) {
    const double px = g.stray * t->lens.f / std::max(0.2, g.lights.t.z);   // the same on the picture
    const bool lost = px > 8;
    // Just seen: the motion sensor knows within a millimetre or two where it went.
    auto settle = [&](Pose p, double reach, Match& m) {
        m = Explain(p, hand, t->dots, taken, t->lens, reach);
        for (int i = 0; i < 2; ++i) {
            if (m.pairs.size() < 3) return false;
            Shift(p, m.pairs, t->lens);
            m = Explain(p, hand, t->dots, taken, t->lens, i ? 3 : 4);
        }
        if (m.pairs.size() < 3 || m.miss > (m.pairs.size() >= 8 ? 1.4 : 1.0)) return false;
        out.pose = p;
        return true;
    };
    Match best;
    Pose at;
    double top = -1e9;
    auto score = [&](const Match& m, const Pose& p) { return (double)m.pairs.size() - 0.5 * std::max(0, m.expected - (int)m.pairs.size()) - m.miss - Len(p.t - g.lights.t) / (0.01 + g.stray); };
    auto attempt = [&](const Pose& p, double reach) {
        Match m;
        if (!settle(p, reach, m)) return;
        if (const double s = score(m, out.pose); s > top) { top = s; best = std::move(m); at = out.pose; }
    };
    attempt(g.lights, 4);
    if (px > 4 || best.pairs.size() * 2 < (size_t)best.expected) attempt(g.lights, 8);
    if (lost && best.pairs.size() < 0.8 * best.expected + 1) {
        // Each light on each dot near it: that shows where else it could be.
        const double reach = std::min(150.0, 6 + 1.5 * px);
        std::vector<int> free;
        for (int d = 0; d < (int)t->dots.size(); ++d) if (!taken[d] && !t->dots[d].room) free.push_back(d);
        struct Spot { int hits; Pose p; };
        std::vector<Spot> spots;
        std::vector<V3> shown;
        for (const Light& l : hand) { const V3 y = g.lights(l.pos); if (y.z > 0.05 && -Dot(g.lights.Turn(l.facing), Unit(y)) > 0.45) shown.push_back(y); }
        if (free.size() <= 60) for (const V3& y : shown) for (int d : free) {
            const P2 q = t->lens.Project(y);
            if (Dist(q, t->dots[d].at) > reach) continue;
            Pose p = g.lights;
            const V3 move = t->lens.Ray(t->dots[d].at) * Len(y) - y;
            p.t = p.t + move;
            int hits = 0;
            for (const V3& o : shown) { const P2 u = t->lens.Project(o + move); for (int e : free) if (Dist(u, t->dots[e].at) < 4) { ++hits; break; } }
            if (hits >= 4) spots.push_back({ hits, p });
        }
        std::sort(spots.begin(), spots.end(), [](auto& a, auto& b) { return a.hits > b.hits; });
        for (size_t i = 0; i < spots.size() && i < 8; ++i) attempt(spots[i].p, 6);
    }
    if (best.pairs.size() < (lost ? 5u : 3u) || best.pairs.size() < (lost ? 0.75 : 0.6) * best.expected) {
        // An edge-on ring can have fewer than five visible lights. Confirm only
        // directly at the IMU prediction, without fitting a new pose to three dots.
        if (!confirm || !lost || g.afresh || g.unseen >= 0.08) return false;
        Match direct = Explain(g.lights, hand, t->dots, taken, t->lens, 1.8);
        if (direct.expected < 3 || direct.expected > 4 || direct.pairs.size() != direct.expected ||
            direct.miss >= 1.0) return false;
        for (int d : direct.dots) if (t->dots[d].room) return false;
        Fill(out, g.lights, std::move(direct));
        return true;
    }
    Fill(out, at, std::move(best));
    return true;
}

// With "up" known, two lights on two dots leave at most two places. So every pair of neighbouring dots is tried with every
// pair of neighbouring lights, and what the other lights say decides.
bool StcHandSearch(Stc* t, const Model& hand, const HandGuess& g, const std::vector<char>& taken, double seconds, HandSight& out) {
    LARGE_INTEGER begin, now, second;
    QueryPerformanceCounter(&begin);
    QueryPerformanceFrequency(&second);
    std::vector<int> free;
    // Mostly without the lamps. Every third time with them, as a controller that was there from the start looks like one; but
    // then it has to fit very well.
    const bool lamps = ++t->hand_looks % 3 == 0;
    for (int d = 0; d < (int)t->dots.size(); ++d) if (!taken[d] && (lamps || !t->dots[d].room)) free.push_back(d);
    if (free.size() < 5) return false;
    std::vector<V3> ray(free.size());
    for (size_t i = 0; i < free.size(); ++i) ray[i] = t->lens.Ray(t->dots[free[i]].at);
    const V3 up = Unit(g.up);
    struct Two { int a, b; V3 from; double rise, flat; };   // two lights, from one to the other: along up, and across
    std::vector<Two> two;
    for (int a = 0; a < (int)hand.size(); ++a) for (int b = 0; b < (int)hand.size(); ++b) {
        if (a == b || Len(hand[a].pos - hand[b].pos) > 0.05 || Dot(hand[a].facing, hand[b].facing) < 0.3) continue;
        const V3 w = g.lights.Turn(hand[b].pos - hand[a].pos);
        const double rise = Dot(w, up);
        two.push_back({ a, b, w - up * rise, rise, Len(w - up * rise) });
    }
    double top = 0, rival = 0;
    Match best;
    Pose at;
    // Each dot with its four nearest neighbours, once, in any order.
    std::vector<std::pair<int, int>> seeds;
    for (int i = 0; i < (int)free.size(); ++i) {
        std::pair<double, int> near4[4];
        int have = 0;
        for (int k = 0; k < (int)free.size(); ++k) {
            if (k == i) continue;
            const double d = Dist(t->dots[free[i]].at, t->dots[free[k]].at);
            if (d > 120 || (have == 4 && d >= near4[3].first)) continue;
            int s = have < 4 ? have++ : 3;
            for (; s > 0 && near4[s - 1].first > d; --s) near4[s] = near4[s - 1];
            near4[s] = { d, k };
        }
        if (have >= 4) for (int s = 0; s < have; ++s) seeds.push_back({ i, near4[s].second });
    }
    std::shuffle(seeds.begin(), seeds.end(), t->random);
    // There is not always time for all of them, in a room with many lights. So first where it was a moment ago.
    if (g.gone > 0 && g.spot.z > 0.2) {
        const P2 spot = t->lens.Project(g.spot);
        const double reach = 20 + g.gone * t->lens.f / g.spot.z;
        std::stable_partition(seeds.begin(), seeds.end(), [&](const std::pair<int, int>& s) { return Dist(t->dots[free[s.first]].at, spot) < reach; });
    }
    for (int tries = 0; tries < (int)seeds.size(); ++tries) {
        if (tries % 4 == 0) { QueryPerformanceCounter(&now); if ((double)(now.QuadPart - begin.QuadPart) / second.QuadPart > seconds) break; }
        const auto [i, j] = seeds[tries];
        const V3 r1 = ray[i], r2 = ray[j];
        const double u1 = Dot(r1, up), u2 = Dot(r2, up), n = u1 * u1 + u2 * u2;
        const V3 h1 = r1 - up * u1, h2 = r2 - up * u2;
        for (const Two& w : two) {
            if (w.flat < 0.004 || n < 1e-6) continue;
            // s2 u2 - s1 u1 = rise, |s2 h2 - s1 h1| = flat
            const double b1 = -u1 * w.rise / n, b2 = u2 * w.rise / n;
            const V3 c = h2 * b2 - h1 * b1, d = h2 * u1 - h1 * u2;
            const double A = Dot(d, d), B = 2 * Dot(c, d), C = Dot(c, c) - w.flat * w.flat, D = B * B - 4 * A * C;
            if (A < 1e-9 || D < 0) continue;
            for (int side = 0; side < 2; ++side) {
                const double k = (-B + (side ? -1 : 1) * std::sqrt(D)) / (2 * A), s1 = b1 + k * u2, s2 = b2 + k * u1;
                if (s1 < 0.15 || s1 > 4 || s2 < 0.15) continue;
                const V3 v = c + d * k;
                const double turn = std::atan2(Dot(Cross(w.from, v), up), Dot(w.from, v));
                if (std::fabs(turn) > g.around) continue;
                const double step[6] = { up.x * turn, up.y * turn, up.z * turn, 0, 0, 0 };
                Pose p = g.lights;
                p.t = {};
                p = Nudged(p, step);
                p.t = r1 * s1 - p.Turn(hand[w.a].pos);
                if (Dot(p.Turn(hand[w.a].facing), r1) > -0.2 || Dot(p.Turn(hand[w.b].facing), r2) > -0.2) continue;
                int hits = 0, shown = 0;
                const double reach = std::clamp(3 + g.lean * 0.05 * t->lens.f / s1, 6.0, 14.0);   // "up" being off moves the lights
                for (int q = 0; q < (int)hand.size() && shown - hits < 4; ++q) {
                    if (q == w.a || q == w.b) continue;
                    const V3 y = p(hand[q].pos);
                    if (Dot(p.Turn(hand[q].facing), Unit(y)) > -0.45) continue;
                    ++shown;
                    const P2 at2 = t->lens.Project(y);
                    for (int e : free) if (std::fabs(t->dots[e].at.x - at2.x) < reach && std::fabs(t->dots[e].at.y - at2.y) < reach) { ++hits; break; }
                }
                if (hits < 3) continue;
                Match m;
                if (!Settle(p, m, hand, t->dots, taken, t->lens, reach, {}, 6, 0.65) || m.miss > 0.8) continue;
                if (m.miss > (m.pairs.size() <= 6 ? 0.35 : m.pairs.size() == 7 ? 0.5 : 0.7)) continue;   // few lights fit by chance sooner
                if ((lamps || g.afresh) && (m.pairs.size() < 8 || m.miss > 0.6 || m.pairs.size() < 0.8 * m.expected)) continue;
                // It has to stand as gravity says.
                if (Dot(p.Turn(Vertical(g, up)), up) < std::cos(g.lean)) continue;
                const double s = Sure(m);
                if (s > top + 1e-6) {
                    if (Len(p.t - at.t) > 0.01 || Dot(p.r[0], at.r[0]) < 0.98) rival = top;
                    top = s; best = std::move(m); at = p;
                } else if (s > rival && (Len(p.t - at.t) > 0.01 || Dot(p.r[0], at.r[0]) < 0.98)) rival = s;
            }
        }
        if (top > 0.93) break;
    }
    if (top < 0.75 || rival > top - 0.08) return false;
    Fill(out, at, std::move(best));
    return true;
}

// A second view can still measure range when it cannot solve an entire pose.
// Slide the known ring along the first sensor's bearing. Only unmatched dots
// vote, and each light and dot can vote at most once for any given distance.
bool StcHandRange(Stc* t, const Model& hand, const Pose& pose, V3 axis,
                  const std::vector<char>& taken, double& delta, std::optional<double>* strong) {
    if (strong) strong->reset();
    if (pose.t.z < 0.3 || Len(Cross(axis, Unit(pose.t))) < 0.35 || taken.size() != t->dots.size() || taken.size() < 3) return false;
    constexpr int radius = 36;
    constexpr double step = 0.002;
    struct Arc { V3 point; std::vector<int> dots; };
    std::vector<Arc> arcs;
    for (const auto& light : hand) {
        const V3 p = pose(light.pos);
        if (p.z < 0.2 || -Dot(pose.Turn(light.facing), Unit(p)) < 0.15) continue;
        const P2 a = t->lens.Project(p - axis * (radius * step));
        const P2 b = t->lens.Project(p + axis * (radius * step));
        Arc arc{p, {}};
        for (int i = 0; i < (int)taken.size(); ++i) {
            if (taken[i] || t->dots[i].room) continue;
            const P2 d = t->dots[i].at;
            if (d.x < std::min(a.x,b.x) - 3 || d.x > std::max(a.x,b.x) + 3 ||
                d.y < std::min(a.y,b.y) - 3 || d.y > std::max(a.y,b.y) + 3) continue;
            arc.dots.push_back(i);
        }
        if (!arc.dots.empty()) arcs.push_back(std::move(arc));
    }
    if (arcs.size() < 3) return false;
    struct Fit { double score = 0; int count = 0; };
    Fit fits[2 * radius + 1];
    std::vector<int> used(taken.size(), -1);
    int best = 0;
    for (int k = 0; k <= 2 * radius; ++k) {
        const V3 shift = axis * ((k - radius) * step);
        Fit& fit = fits[k];
        for (const Arc& arc : arcs) {
            const P2 u = t->lens.Project(arc.point + shift);
            int match = -1;
            double dist = 4;
            for (int i : arc.dots) {
                if (used[i] == k) continue;
                const P2 q = strong ? t->dots[i].center() : t->dots[i].at;
                const double dx = q.x - u.x, dy = q.y - u.y, d = dx * dx + dy * dy;
                if (d < dist) { dist = d; match = i; }
            }
            if (match < 0) continue;
            used[match] = k;
            fit.score += 1 / (1 + dist);
            ++fit.count;
        }
        if (fit.score > fits[best].score) best = k;
    }
    // When a partial view has several plausible peaks, prefer the one
    // supported by more distinct LEDs for the slower, multi-flash test.
    if (strong) {
        int most = 0;
        auto support = [](const Fit& f) { return f.score + 0.35 * f.count; };
        for (int i = 1; i <= 2 * radius; ++i)
            if (support(fits[i]) > support(fits[most])) most = i;
        if (most > 0 && most < 2 * radius && fits[most].count >= 5 && fits[most].score >= 1.5) {
            double rival = 0;
            for (int i = 0; i <= 2 * radius; ++i)
                if (std::abs(i - most) > 5) rival = std::max(rival, support(fits[i]));
            if (rival < support(fits[most]) * 0.88) {
                // Interpolate the peak only when the same number of LEDs
                // supports all three depth samples.
                const Fit& l = fits[most - 1];
                const Fit& r = fits[most + 1];
                const double curve = 2 * fits[most].score - l.score - r.score;
                double fraction = 0;
                if (l.count == fits[most].count && r.count == l.count && curve > 0.01)
                    fraction = std::clamp((r.score - l.score) / (2 * curve), -0.5, 0.5);
                *strong = (most - radius + fraction) * step;
            }
        }
    }
    if (best == 0 || best == 2 * radius || fits[best].count < 3 || fits[best].score < 1.25) return false;
    for (int k = 0; k <= 2 * radius; ++k)
        if (std::abs(k - best) > 6 && fits[k].score > 0.80 * fits[best].score) return false;
    delta = (best - radius) * step;
    return true;
}
