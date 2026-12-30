#include <initguid.h>
#include "tracker.h"
#include "cv1.h"
#include "fusion.h"
#include "sensor.h"
#include "room.h"
#include "sight.h"
#include "tape.h"
#include "touch_body.h"
#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>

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
    struct Eye {   // one sensor
        int leans[kTrackedTouches] = {};              // for each controller: which other ways of leaning were tried
        int looks[kTrackedTouches] = {};              // for each controller: how often this sensor had to search. Its own count, or two sensors take turns and one never gets to look afresh
        std::string serial;
        Pose camera;                    // from it to the room
        double late = kLate;            // how long its pictures take, learned
        bool learned = false;
        std::vector<double> lates;      // to learn it from
        double picture = -10;           // when the last one came
        int used = 0, refused = 0, blind = 0;   // since the last line in the log
        double miss = 0;
        std::thread thread;
    };
    struct Flash { double t; int step; };
    struct Hand {   // one controller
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

    Tape tape;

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
            fusion.Move(time - 0.001 * (n - 1 - i), ImuCalibration::Apply(factory.push, Packed(s) * 1e-4 - factory.push_off),
                        ImuCalibration::Apply(factory.turn, Packed(s + 8) * 1e-4 - factory.turn_off));
        }
        if (pc - logged > 30) {   // how well it goes
            if (logged > 0) for (const auto& e : eyes) if (e->used + e->refused) {
                Say("cv1: sensor %s: %d pictures used, %d did not fit, off by %.2f pixels, %.0f ms late\n", e->serial.c_str(), e->used, e->refused, e->used ? e->miss / e->used : 0, e->late * 1e3);
                e->used = e->refused = 0; e->miss = 0;
            }
            for (int h = 0; h < kTrackedTouches; ++h) if (Hand& a = hands[h]; a.used + a.refused) {
                if (logged > 0) Say("cv1: %s controller: %d pictures used, %d did not fit, off by %.2f pixels, found %d times, stood still unseen %d times, %d of them after a hard flick\n", h % 2 ? "right" : "left", a.used, a.refused, a.used ? a.miss / a.used : 0, a.found, a.froze, a.hard);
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
        if (!fusion.on() || fusion.unseen() > 1.5 || !fusion.Guess(now - offset - e.late, lights_at)) return false;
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
            if (on <= 0 || on > 1000000) { Freeze(h); h.stiff = true; h.clocked = false; h.time = 0; h.recent.clear(); h.fusion.Stop(); h.placed = false; h.level = Turning(); h.level.hand = true; h.sure = 0; h.over = h.reeled = -1; }   // it started over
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
        if (h.fusion.on() && at - h.fusion.now() > 0.1) Freeze(h);   // a gap in its messages, where the filter stops
        h.fusion.Move(at, push, turn, over);
        if (!h.fusion.on()) h.placed = false;
        // A picture is some 20 to 45 ms old while all is well.
        else if (h.shown && !h.frozen && h.fusion.unseen() > (h.reeled > h.fusion.sees() ? kReeled : kUnseen)) { h.hard += h.over > h.fusion.sees() - 0.02; Freeze(h); }
    }

    static void Freeze(Hand& h) {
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
        h.frozen = true; ++h.froze;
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

    // Both controllers in the picture this sensor's StcSight looked at last, of the flash at t.
    void Hands(Eye& e, Stc* look, const Lens& lens, double t, double now) {
        std::vector<char> busy;
        std::vector<int> order;
        {
            std::lock_guard<std::mutex> l(lock);
            for (int i = 0; i < kTrackedTouches; ++i) if (hands[i].here) order.push_back(i);
            if (order.empty()) return;
            std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return hands[a].lost > hands[b].lost; });
        }
        busy = StcFree(look);
        bool in_it[kTrackedTouches] = { false, false };   // which of them were found in this picture
        for (const int which : order) {
            Hand& h = hands[which];
            HandGuess g, g2;
            Model lights_of, other_of;
            bool reeling = false;
            const Pose room = Inverse(e.camera);
            {
                std::lock_guard<std::mutex> l(lock);
                if (!h.here || !h.level.ready()) continue;
                lights_of = h.body.lights;
                g = GuessOf(h, room, t, now, e.looks[which] % 4 == 3);   // what it was taken for before may have been wrong
                if (h.fusion.on() && h.placed && h.fusion.unseen() < 0.1) g = GuessOf(h, room, t, now);
                reeling = h.reeled >= 0 && now - h.lost < kLeanFor;
                for (int i : order) if ((i % 2) != (which % 2) && !in_it[i]) {
                    const Hand& o = hands[i];
                    if (o.here && o.level.ready()) { other_of = o.body.lights; g2 = GuessOf(o, room, t, now); break; }
                }
            }
            HandSight s;
            const bool near_by = g.unseen < 1 && g.lights.t.z > 0.1 && StcHandNear(look, lights_of, g, busy, s);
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
            if (!near_by && !searched) continue;
            std::unique_lock<std::mutex> l(lock);
            if (!h.here || !h.level.ready()) continue;
            if (h.fusion.on() && h.placed && h.fusion.See(t, e.camera, lens, s.pairs)) {
                ++h.used; ++h.good; if (h.good >= kThaw) Thaw(h); h.miss += h.fusion.miss();
                h.lost = now; h.turned = 0; h.spot = h.fusion.Now().at;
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
                Begin(h, e, lens, t, s, now);
                h.lost = now; h.turned = 0;
            }
            for (int d : s.dots) busy[d] = 1;
            // The right lights fit within half a pixel. Always worse: then it is something else, the other controller perhaps.
            h.blur = h.good < 2 ? s.miss : h.blur + (s.miss - h.blur) * 0.06;
            if (h.good > 15 && h.blur > 0.85) { h.placed = false; h.good = 0; }
            in_it[which] = h.good >= kSure;
            if (h.good >= kSure) StcHandIs(look, s.dots);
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
        Freeze(h);   // until more pictures say so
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
        if (fusion.on() && fusion.refused() > kRefused) { Say("cv1: lost the headset, looking for it again\n"); fusion.Stop(); }
        if (!fusion.on()) {
            if (s.step < 0 || s.pairs.size() < 8 || s.miss > 0.9 || !level_known) return;
            const Pose room = e.camera * s.pose;
            const V3 up = Turned(Fusion::Back(level), { 0, 1, 0 });
            const V3 leaning = room.Turn({ -up.x, up.y, -up.z }), axis = Cross(leaning, { 0, 1, 0 });
            if (Between(leaning, V3{ 0, 1, 0 }) > kStray) return;
            // A little leaning is nearly invisible to a sensor, so that comes from gravity, and the place is what fits with it.
            const Quat q = Unit(Around(axis) * TurnOf(room));
            fusion.Begin(time, PlaceOf(e.camera, lens, s.pairs, q, room.t), q, drift);
            Say("cv1: sensor %s found the headset, %.2f m away\n", e.serial.c_str(), Len(s.pose.t));
            return;
        }
        if (fusion.See(t, e.camera, lens, s.pairs)) { ++e.used; e.miss += fusion.miss(); }
        else ++e.refused;
    }

    template <class Done> void Picture(Eye& e, Stc* look, const Lens& lens, const unsigned char* gray, double now, Done done) {
        Pose near_by;
        const bool expected = Expect(e, now, near_by);
        Sight s;
        const bool found = StcSight(look, gray, s, expected ? &near_by : nullptr);
        done();
        double t = 0;
        { std::lock_guard<std::mutex> l(lock); if (!(session & 1) || !FlashOf(e, s.step, now - offset, t)) return; }
        if (found && s.pairs.size() >= (s.step < 0 ? 6u : 4u) && s.miss < 1.5) See(e, lens, s, t);
        Hands(e, look, lens, t, now);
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
                    { std::lock_guard<std::mutex> l(lock); if (quit || session != mine) break; }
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
                    Picture(*e, look.get(), lens, gray, now, [&] { dev.Release(); });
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
    in_->Say("cv1: places of %d sensors, from %s\n", (int)in_->eyes.size(), known[0].when.c_str());
    for (auto& e : in_->eyes) e->thread = std::thread(&Inside::Watch, in_.get(), e.get());
}

void Tracker::Stop() {
    if (!in_->running) return;
    in_->quit = true;
    for (auto& e : in_->eyes) e->thread.join();
    std::lock_guard<std::mutex> l(in_->lock);
    in_->eyes.clear();
    in_->tape.Close();
    in_->fusion.Stop();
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
    in_->fusion.Stop();
    in_->flashes.clear();
    in_->flash_count = -1;
    in_->clocked = false;
    in_->time = 0;
    in_->session = in_->session + 1 | 1;
}

void Tracker::End() {
    std::lock_guard<std::mutex> l(in_->lock);
    in_->session = in_->session + 1 & ~1;
    in_->fusion.Stop();
}

void Tracker::Report(const uint8_t* report, const Turning& turning) { in_->Take(report, turning, Now()); }

Tracker::Where Tracker::now() const {
    std::lock_guard<std::mutex> l(in_->lock);
    Where w;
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
    h.level.hand = true;
    h.here = true;
}
void Tracker::HandGone(int hand) { std::lock_guard<std::mutex> l(in_->lock); in_->hands[hand] = Inside::Hand(); }
void Tracker::HandSays(int hand, const uint8_t* message) { in_->HandSays(in_->hands[hand], message, Now()); }

Tracker::Where Tracker::hand(int hand) const {
    std::lock_guard<std::mutex> l(in_->lock);
    const Inside::Hand& h = in_->hands[hand];
    Where w;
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
