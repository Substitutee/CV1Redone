// base.h - runs lines.h live: takes every sensor's bright spots, waits a moment until all have sent the same flash, and
// gives one place for that flash. While the headset moves about it also works out better where the sensors stand.
// Between flashes the motion sensor carries it on (carry.h). It knows nothing of the rest of the driver.
#pragma once
#include "lines.h"
#include "carry.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

class Base {
public:
    struct Where { bool known = false; Lines::Vec at, going, turning; Lines::Spot3 q; double t = 0; };   // turning: as it lies in the headset
    Lines::Carry carry;   // arm is to be set
    ~Base() { Stop(); }
    bool on() const { return on_; }
    // lamps: all of the headset's. live: with threads of its own; without them everything is done inside Take, for tests.
    void Start(const std::vector<Lines::Eye>& eyes, const std::vector<Lines::Lamp>& lamps, bool live) {
        Stop();
        eyes_ = eyes; all_ = lamps; front_.clear();
        for (const auto& l : lamps) if (l.at.z > -0.1) front_.push_back(l);   // the strap bends: its lights are named, but nothing stands on them
        blinks_.assign(eyes.size(), {}); came_.assign(eyes.size(), -9); strange_.assign(eyes.size(), {}); sure_.assign(eyes.size(), -9); open_ = false; done_ = -9;
        moments_.clear(); told_.clear(); better_.clear(); stale_ = false; since_ = 0; next_ = 40; answer_ = {}; begun_ = false; slip_ = twist_ = {}; missed_ = 0; count_ = {}; quit_ = false; busy_ = ready_ = false;
        on_ = true; live_ = live;
        if (live) worker_ = std::thread(&Base::Work, this);
    }
    void Stop() {
        { std::lock_guard<std::mutex> l(lock_); quit_ = true; on_ = false; }
        more_.notify_all();
        if (worker_.joinable()) worker_.join();
        if (placer_.joinable()) placer_.join();
        pics_.clear();
        begun_ = false;   // or the next start would begin with an old place
    }
    // t: when it flashed, by the headset's clock.
    void Take(int eye, double t, std::vector<Lines::Bright> spots) {
        if (!on_) return;
        if (!live_) { One({ eye, t, std::move(spots) }); return; }
        { std::lock_guard<std::mutex> l(lock_); if (pics_.size() < 20) pics_.push_back({ eye, t, std::move(spots) }); }
        more_.notify_one();
    }
    // One was moved, or has only now told about its glass. The headset is not lost over it.
    void Stands(std::vector<Lines::Eye> eyes) { std::lock_guard<std::mutex> l(lock_); told_ = std::move(eyes); }
    // Where they stand, when it has just been worked out better.
    bool Better(std::vector<Lines::Eye>& eyes) { std::lock_guard<std::mutex> l(lock_); if (better_.empty()) return false; eyes = std::move(better_); better_.clear(); return true; }
    // What the motion sensor says, in the order it does. Also before Start.
    void Move(const Lines::Push& m) {
        std::lock_guard<std::mutex> l(lock_);
        if (!moves_.empty() && (m.t <= moves_.back().t || m.t - moves_.back().t > 0.3)) { if (m.t <= moves_.back().t && moves_.back().t - m.t < 0.1) return; moves_.clear(); begun_ = false; up_known_ = false; }
        const double dt = moves_.empty() ? 0 : m.t - moves_.back().t;
        // Which way is up, for the start: turned along, and slowly drawn to where the push points.
        const double g = Lines::Long(m.push);
        if (!up_known_) { if (g > 9 && g < 10.6) { up_ = m.push * (1 / g); up_known_ = true; } }
        else { up_ = up_ + Lines::Across(up_, m.turn) * dt; if (g > 9 && g < 10.6) up_ = up_ + (m.push * (1 / g) - up_) * (dt / 0.5); up_ = up_ * (1 / Lines::Long(up_)); }
        moves_.push_back(m);
        while (moves_.size() > 2 && moves_[1].t < m.t - 0.5) {
            if (begun_ && last_s_.t < moves_[1].t) last_s_ = carry.Carried(last_s_, moves_, moves_[1].t, seen_, true);   // unseen for long: what it did is not lost
            moves_.pop_front();
        }
        if (!begun_) return;
        carry.Step(now_, m, m.t, m.t - seen_, false);
        const double k = std::exp(-dt / kBlend); slip_ = slip_ * k; twist_ = twist_ * k;
    }
    Where Now() const {
        std::lock_guard<std::mutex> l(lock_);
        if (!begun_) return {};
        Where w{ true };
        w.q = Lines::Moved(now_.q, std::array<double, 6>{ twist_.x, twist_.y, twist_.z, 0, 0, 0 }.data());
        w.at = Lines::Carry::Middle(now_, carry.arm) + slip_;
        w.turning = moves_.back().turn - now_.drift;
        w.going = now_.v - now_.q.Turn(Lines::Across(w.turning, carry.arm));
        w.t = seen_;
        return w;
    }
    std::vector<std::string> News() { std::lock_guard<std::mutex> l(lock_); return std::move(news_); }

private:
    struct Pic { int eye; double t; std::vector<Lines::Bright> spots; };
    struct Count { int flashes = 0, placed = 0, both = 0; double took = 0, worst = 0; };

    void Work() {
        for (;;) {
            Pic p;
            bool got = false;
            {
                std::unique_lock<std::mutex> l(lock_);
                const auto some = [&] { return quit_ || !pics_.empty(); };
                if (open_) more_.wait_until(l, until_, some); else more_.wait(l, some);
                if (quit_) return;
                if (!pics_.empty()) { p = std::move(pics_.front()); pics_.pop_front(); got = true; }
            }
            if (got) One(std::move(p));
            else if (open_) Solve();   // the others do not see this flash
        }
    }
    void One(Pic p) {
        if (ready_) Placed();
        bool fresh = false;
        { std::lock_guard<std::mutex> l(lock_); if (told_.size() == eyes_.size()) { eyes_ = std::move(told_); fresh = true; moments_.clear(); for (auto& m : strange_) m.clear(); next_ = 40; stale_ = busy_; } told_.clear(); }
        if (fresh) Anew();
        if (p.t <= came_[p.eye] + 0.001) return;
        if (p.t <= done_ + 0.001) { came_[p.eye] = p.t; return; }   // too late for that flash, but it is there: the next one waits for it
        if (open_ && std::fabs(p.t - flash_.t) > 0.002) { if (p.t < flash_.t) return; Solve(); }
        if (!open_) {
            flash_ = {}; flash_.t = p.t; flash_.spots.resize(eyes_.size()); open_ = true;
            until_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(9);
        }
        came_[p.eye] = p.t;
        for (const auto& k : blinks_[p.eye].Look(p.t, p.spots, all_)) if (all_[k.light].at.z > -0.1) flash_.named.push_back({ p.eye, all_[k.light].at, k.at });
        flash_.spots[p.eye] = std::move(p.spots);
        bool all = true;
        for (double c : came_) all = all && (std::fabs(c - flash_.t) < 0.002 || flash_.t - c > 0.2);   // one that is gone is not waited for
        if (all) Solve();
    }
    void Solve() {
        open_ = false; done_ = flash_.t;
        const auto from = std::chrono::steady_clock::now();
        const double t = flash_.t;
        Lines::Carry::State at;
        bool going = false;
        double seen = 0;
        Lines::Vec up;
        bool up_known = false;
        std::deque<Lines::Push> moves;
        {
            std::lock_guard<std::mutex> l(lock_);
            if (moves_.empty() || t < moves_.front().t) return;
            going = begun_ && t > last_s_.t; at = last_s_; seen = seen_; moves = moves_; up = up_; up_known = up_known_;
            if (begun_ && !going) return;
        }
        bool good = false;
        std::vector<Lines::Seen> used;
        double miss = 0;
        ++count_.flashes;
        if (going) {
            at = carry.Carried(std::move(at), moves, t, seen, true);
            good = Follow(at, used, miss);
        }
        if (!good && (!going || ++missed_ > 5)) {
            // Nobody knows where it is: from the blinking, and if it was followed a moment ago, from how it is turned.
            Lines::Fixed f;
            const Lines::Spot3 hint = going ? carry.Thing(at) : Lines::Spot3{};
            if (up_known && Lines::Fix(eyes_, front_, flash_, going && t - seen < 1 ? &hint : nullptr, f)) {
                int saw = 0;
                for (int n : f.lights) saw += n >= 4;
                bool same = false;
                if (going) { double k = 0; for (int i = 0; i < 3; ++i) k += Lines::In(f.thing.row[i], at.q.row[i]); same = k > 1 + 2 * std::cos(saw > 1 ? 0.15 : 0.6); }
                if (same) carry.Loosen(at, f.thing.at);
                else {
                    // Leaning is what one sensor sees worst and the motion sensor knows best.
                    const Lines::Vec high = f.thing.Turn(up), axis = Lines::Across(high, { 0, 1, 0 });
                    const double s = Lines::Long(axis), a = std::atan2(s, high.y);
                    if (a > 0.5) { Took(from); return; }
                    const Lines::Vec by = axis * (s > 1e-9 ? a / s : 0);
                    const Lines::Spot3 thing = Lines::Moved(f.thing, std::array<double, 6>{ by.x, by.y, by.z, 0, 0, 0 }.data());
                    const Lines::Carry::State old = at;
                    at = carry.Begin(t, thing, eyes_.size(), going ? old.drift : Lines::Vec{}, going ? old.off : Lines::Vec{});
                }
                good = carry.See(at, eyes_, f.seen, &miss);
                used = f.seen;
                for (size_t e = 0; good && e < eyes_.size(); ++e) if (f.lights[e] >= 4) sure_[e] = t;
            }
        }
        if (good) {
            missed_ = 0;
            std::vector<int> lights(eyes_.size());
            for (const auto& o : used) ++lights[o.eye];
            int saw = 0, well = 0;
            for (int n : lights) { saw += n > 0; well += n >= 6; }
            ++count_.placed; count_.both += saw > 1;
            {
                std::lock_guard<std::mutex> l(lock_);
                const bool was = begun_;
                const Lines::Spot3 before = carry.Thing(now_);
                seen_ = t; last_s_ = at; begun_ = true;
                now_ = carry.Carried(at, moves_, 1e18, seen_, false);
                if (was) {   // what is shown comes to where it is softly
                    const Lines::Spot3 is = carry.Thing(now_);
                    slip_ = slip_ + (before.at - is.at);
                    Lines::Vec w;
                    for (int i = 0; i < 3; ++i) { const Lines::Vec e{ i == 0 ? 1.0 : 0, i == 1 ? 1.0 : 0, i == 2 ? 1.0 : 0 }; w = w + Lines::Across(is.Turn(e), before.Turn(e)) * 0.5; }
                    twist_ = twist_ + w;
                    if (Lines::Long(slip_) > 0.25 || Lines::Long(twist_) > 0.35) slip_ = twist_ = {};
                } else slip_ = twist_ = {};
            }
            Lines::Fixed f;
            f.seen = used; f.lights = lights; f.thing = carry.Thing(at);
            if (well > 1) { f.off = Lines::Place(eyes_, f.seen, f.thing, false); if (f.off >= 0 && f.off < 0.8) Keep(f); }
            if (saw == 1 && well == 1) Strange(f); else if (well > 1) for (auto& m : strange_) m.clear();
        }
        Took(from);
        if (count_.flashes >= 1560) {   // every half minute
            char s[200];
            std::snprintf(s, sizeof s, "cv1: 3.0 headset: %d flashes, %d placed, %d by several sensors together, %.1f ms each, %.0f at most\n", count_.flashes, count_.placed, count_.both, count_.took / count_.flashes, count_.worst);
            Tell(s); count_ = {};
        }
    }
    void Took(std::chrono::steady_clock::time_point from) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        count_.took += ms; count_.worst = std::max(count_.worst, ms);
    }
    // Every light is expected where the headset should be by now, so even a few are enough.
    bool Follow(Lines::Carry::State& at, std::vector<Lines::Seen>& used, double& miss) {
        for (int e = 0; e < (int)eyes_.size(); ++e) {
            if (flash_.spots[e].empty()) continue;
            std::vector<Lines::Bright> spots = flash_.spots[e];
            for (auto& b : spots) { const Lines::Dot d = carry.Plain(at, eyes_[e], e, { b.x, b.y }); b.x = d.x; b.y = d.y; }
            const double off = 3 * carry.Pixels(at, eyes_[e]);
            std::vector<Lines::Seen> mine;
            Lines::Name(eyes_, carry.Thing(at), front_, e, spots, 4, off > 2 ? std::min(off + 3, 40.0) : 0, mine);
            int yes = 0, no = 0;
            for (auto& o : mine) {
                o.dot = carry.Raw(at, eyes_[e], e, o.dot);
                for (const auto& a : flash_.named) if (a.eye == e && std::hypot(a.dot.x - o.dot.x, a.dot.y - o.dot.y) < 0.01) ++(Lines::Long(a.light - o.light) < 1e-6 ? yes : no);
            }
            if (no > 1 && yes <= 2 * no) continue;   // the blinking has the last word
            // A few spots always fit somewhere. They count only while this sensor was surely on it a moment ago.
            if (mine.size() >= 8 || (yes >= 3 && !no)) sure_[e] = flash_.t;
            else if (flash_.t - sure_[e] > 0.3) continue;
            used.insert(used.end(), mine.begin(), mine.end());
        }
        if (used.size() < 3) return false;
        if (carry.See(at, eyes_, used, &miss)) return true;
        // One of them may be wrong altogether: then the one with the most lights, by itself.
        std::vector<int> has(eyes_.size());
        for (const auto& o : used) ++has[o.eye];
        const int most = (int)(std::max_element(has.begin(), has.end()) - has.begin());
        if (has[most] == (int)used.size() || has[most] < 4) return false;
        used.erase(std::remove_if(used.begin(), used.end(), [&](const Lines::Seen& o) { return o.eye != most; }), used.end());
        return carry.See(at, eyes_, used, &miss);
    }
    // The sensors were put elsewhere: what was known of how each is off is about the old places.
    void Anew() {
        std::lock_guard<std::mutex> l(lock_);
        if (!begun_) return;
        for (auto* s : { &last_s_, &now_ }) {
            const int n = carry.Wide(*s);
            for (size_t e = 0; e < s->by.size(); ++e) { s->by[e] = {}; s->big[e] = 0; }
            for (int i = 15; i < n; ++i) { for (int k = 0; k < n; ++k) s->P[i * n + k] = s->P[k * n + i] = 0; const double w = (i - 15) % 3 < 2 ? carry.shift : carry.size; s->P[i * (n + 1)] = w * w; }
            for (int i = 0; i < 3; ++i) s->P[i * (n + 1)] += 0.03 * 0.03;
        }
    }
    void Tell(const char* s) { std::lock_guard<std::mutex> l(lock_); news_.push_back(s); }

    // ---- Where the sensors stand ----
    void Keep(const Lines::Fixed& f) {   // only moments that differ tell something new
        if (!moments_.empty()) {
            const Lines::Spot3& o = moments_.back().thing;
            double same = 0;
            for (int i = 0; i < 3; ++i) same += Lines::In(o.row[i], f.thing.row[i]);
            if (Lines::Long(o.at - f.thing.at) < 0.03 && same > 1 + 2 * std::cos(0.1)) return;
        }
        moments_.push_back({ flash_.t, f.seen, f.thing });
        if (moments_.size() > 200) moments_.erase(moments_.begin());
        if (busy_ || (int)moments_.size() < std::min(next_, 200)) { ++since_; return; }
        if (next_ > 200 && ++since_ < 200) return;
        since_ = 0; next_ *= 2; busy_ = true;
        if (placer_.joinable()) placer_.join();
        auto work = [this, eyes = eyes_, moments = moments_]() mutable {
            const double was = Lines::Stand(eyes, moments, 0), is = Lines::Stand(eyes, moments, 40, &quit_);
            answer_ = { std::move(eyes), was, is, (int)moments.size(), -1 };
            ready_ = true;
        };
        if (live_) placer_ = std::thread(std::move(work)); else { work(); Placed(); }
    }
    // A sensor that reads the headset's blinking well, but whose lines never meet the others': it was moved. Where it must stand
    // then follows from the same moments.
    void Strange(const Lines::Fixed& f) {
        for (int e = 0; e < (int)eyes_.size(); ++e) {
            if (f.lights[e]) continue;
            Lines::Moment m{ flash_.t, f.seen, f.thing };
            int n = 0;
            for (const auto& o : flash_.named) if (o.eye == e) { m.seen.push_back(o); ++n; }
            auto& kept = strange_[e];
            if (n < 6 || (!kept.empty() && m.t - kept.back().t < 0.1)) continue;
            kept.push_back(std::move(m));
            if (kept.size() > 60) kept.erase(kept.begin());
            if (busy_ || kept.size() < 20 || kept.size() % 10) continue;
            busy_ = true;
            if (placer_.joinable()) placer_.join();
            auto work = [this, e, eyes = eyes_, moments = kept]() mutable {
                // Each moment says where it would stand. What most of the others agree with is the start.
                const auto off = [&](const Lines::Spot3& at) {
                    std::vector<Lines::Eye> t = eyes; t[e].stands = at;
                    double sum = 0;
                    for (const auto& m : moments) for (const auto& o : m.seen) if (o.eye == e) sum += std::min(20.0, Lines::Off(t[e], m.thing, o));
                    return sum;
                };
                const double was = off(eyes[e].stands);
                double best = was;
                Lines::Spot3 at = eyes[e].stands;
                for (const auto& m : moments) {
                    if (quit_) return;
                    std::vector<Lines::Seen> own;
                    for (const auto& o : m.seen) if (o.eye == e) own.push_back(o);
                    Lines::Spot3 thing = m.thing;
                    if (Lines::Place(eyes, own, thing, true) < 0) continue;
                    Lines::Spot3 to;   // as it is to where it sees the headset, so it is to where the headset was
                    for (int i = 0; i < 3; ++i) {
                        const Lines::Vec axis{ i == 0 ? 1.0 : 0, i == 1 ? 1.0 : 0, i == 2 ? 1.0 : 0 };
                        to.row[i] = eyes[e].stands.Unturn(thing.Turn(m.thing.Unturn(axis)));
                    }
                    to.at = m.thing.Out(thing.Into(eyes[e].stands.at));
                    const double now = off(to);
                    if (now < best) { best = now; at = to; }
                }
                // A few lights are always misread, so what counts is how many fall into place.
                const auto fits = [&] { int all = 0, good = 0; for (const auto& m : moments) for (const auto& o : m.seen) if (o.eye == e) { ++all; good += Lines::Off(eyes[e], m.thing, o) < Lines::kWrong; } return (double)good / std::max(1, all); };
                const double before = fits();
                eyes[e].stands = at;
                const double rest = best < was ? Lines::Stand(eyes, moments, 40, &quit_) : 99;
                answer_ = { std::move(eyes), 99, rest, (int)moments.size(), e };
                eyes = answer_.eyes;
                if (before > 1 / 3.0 || fits() < 2 / 3.0) answer_.is = 99;
                ready_ = true;
            };
            if (live_) placer_ = std::thread(std::move(work)); else { work(); Placed(); }
            return;
        }
    }
    void Placed() {
        ready_ = false; busy_ = false;
        std::vector<Lines::Eye>& to = answer_.eyes;
        if (stale_) { stale_ = false; return; }   // one was moved meanwhile
        if (to.size() != eyes_.size() || answer_.is > answer_.was * 0.98 || (answer_.moved < 0 && answer_.is > 1.2)) return;
        if (answer_.moved >= 0) {
            // The sum holds the first one still, so all are turned back to where one that was not moved stands.
            const int e = answer_.moved, keep = e ? 0 : 1;
            const Lines::Spot3 a = to[keep].stands, b = eyes_[keep].stands;
            Lines::Eye moved = eyes_[e];
            for (int i = 0; i < 3; ++i) {
                const Lines::Vec axis{ i == 0 ? 1.0 : 0, i == 1 ? 1.0 : 0, i == 2 ? 1.0 : 0 };
                moved.stands.row[i] = to[e].stands.Unturn(a.Turn(b.Unturn(axis)));
            }
            moved.stands.at = b.Out(a.Into(to[e].stands.at));
            char s[200];
            std::snprintf(s, sizeof s, "cv1: 3.0: sensor %d was moved by %.1f cm, %.2f pixels off now, from %d moments\n", e, Lines::Long(moved.stands.at - eyes_[e].stands.at) * 100, answer_.is, answer_.from);
            eyes_[e] = moved;
            Anew();
            moments_.clear(); next_ = 40; since_ = 0;
            for (auto& m : strange_) m.clear();
            { std::lock_guard<std::mutex> l(lock_); better_ = eyes_; }
            Tell(s);
            return;
        }
        // The sum only knows how they stand to each other. In the room their middle stays where it was.
        double distant = 0;
        Lines::Vec mean;
        for (size_t i = 0; i < to.size(); ++i) { const Lines::Vec d = eyes_[i].stands.at - to[i].stands.at; mean = mean + d * (1.0 / to.size()); distant = std::max(distant, Lines::Long(d)); }
        if (distant > 0.3) return;
        for (auto& e : to) e.stands.at = e.stands.at + mean;
        char s[200];
        std::snprintf(s, sizeof s, "cv1: 3.0 moved the sensors by up to %.1f cm against each other: %.2f pixels off before, %.2f now, from %d moments\n", distant * 100, answer_.was, answer_.is, answer_.from);
        eyes_ = std::move(to);
        Anew();
        { std::lock_guard<std::mutex> l(lock_); better_ = eyes_; }
        Tell(s);
    }

    std::atomic<bool> on_{ false }, quit_{ false }, busy_{ false }, ready_{ false };
    bool live_ = false, open_ = false, stale_ = false;
    std::vector<Lines::Eye> told_, better_;
    mutable std::mutex lock_;
    std::condition_variable more_;
    std::deque<Pic> pics_;
    std::thread worker_, placer_;
    std::chrono::steady_clock::time_point until_;
    std::vector<Lines::Eye> eyes_;
    std::vector<Lines::Lamp> all_, front_;
    std::vector<Lines::Blinks> blinks_;
    std::vector<double> came_;
    Lines::Flash flash_;
    double done_ = -9;
    static constexpr double kBlend = 0.05;   // seconds over which a correction comes in
    std::deque<Lines::Push> moves_;          // the last half second
    Lines::Carry::State last_s_, now_;       // at the newest flash, and carried on to the newest motion
    bool begun_ = false, up_known_ = false;
    Lines::Vec up_, slip_, twist_;
    double seen_ = -9;
    int missed_ = 0;
    std::vector<double> sure_;               // per sensor: when its lights were last confirmed
    std::vector<Lines::Moment> moments_;
    std::vector<std::vector<Lines::Moment>> strange_;   // per sensor
    int next_ = 40, since_ = 0;
    struct Answer { std::vector<Lines::Eye> eyes; double was = 0, is = 0; int from = 0, moved = -1; } answer_;
    Count count_;
    std::vector<std::string> news_;
};
