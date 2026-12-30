#define STC_BUILD
#include <initguid.h>
#include "sensor.h"
#include "hid.h"
#include "imu.h"
#include "room.h"
#include "sight.h"
#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <limits>
#include <thread>

namespace {
constexpr double kFlash = 0.0192;    // seconds between two flashes
constexpr double kLate = 0.020;      // a picture arrives about this long after its flash
constexpr int kNeed = 24;            // shared flashes linking the sensors before the first fit
constexpr int kMinUsed = 20;         // keep the original minimum after rejecting outliers
constexpr int kPlaces = 30;          // clearly different places of the headset for a thorough one
constexpr int kEach = 8;             // flashes used of each place, once there are several
constexpr double kSame = 0.010, kSameTurn = 0.4;   // metres and degrees: two answers from different places this close are exact enough
constexpr double kIdle = 60;         // seconds without a new place: then it stays as it is
constexpr double kMissMost = 1.0;    // pixels: a worse fit is not saved

double Now() {
    static const double per = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / (double)f.QuadPart; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * per;
}

bool SteamVrRuns() {
    const HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\CV1RedoneDriver");
    if (h) CloseHandle(h);
    return h != nullptr;
}

// Each synced camera receives one picture per flash, but USB delivery delays differ.
// Only a verified headset can anchor the cycle. Carry timing, never a previous pose.
struct FlashClock {
    double anchor = 0;
    int step = -1, frames = 0;
    int Estimate(double received) const {
        const double elapsed = (received - anchor) / kFlash;
        if (step < 0 || std::fabs(elapsed) > 12) return -1;
        const int offset = (int)std::round(elapsed);
        if (std::fabs(elapsed - offset) > 0.3) return -1;
        return (step + offset + 20) % 10;
    }
    int Next(double received) {
        if (step < 0) return -1;
        ++frames;
        if (frames > 52 || std::fabs((received - anchor) / kFlash - frames) > 0.4) {
            step = -1;   // stale, dropped or duplicate picture: use local code votes again
            return -1;
        }
        return (step + frames) % 10;
    }
    void Confirm(double received, int current) {
        anchor = received;
        step = current;
        frames = 0;
    }
};

class RoomFinder {
public:
    explicit RoomFinder(std::wstring file) : file_(std::move(file)) { state_.state = ROOM_STARTING; state_.need = kNeed; state_.places_need = kPlaces; thread_ = std::thread([this] { Run(); Become(quit_ && !solved_ ? ROOM_OFF : result_); }); }
    ~RoomFinder() { quit_ = true; thread_.join(); }
    void Quit() { quit_ = true; std::lock_guard<std::mutex> l(lock_); if (state_.state == ROOM_STARTING || state_.state == ROOM_LOOKING) state_.state = ROOM_ENDING; }
    RoomState Read() { std::lock_guard<std::mutex> l(lock_); return state_; }

private:
    struct Eye {   // one sensor
        std::wstring path;
        std::string serial;
        std::atomic<double> last_picture{ -10 }, last_sight{ -10 };
        std::atomic<double> last_pattern{ -10 }, last_rear{ -10 }, last_phase{ -10 };
        std::string error;       // under lock_
        int shortages = 0;       // consecutive Windows resource failures, under lock_
        Lens lens;               // under lock_
        bool known = false;      // its lens, under lock_
        std::thread thread;
    };

    void Note(const std::string& text) { std::lock_guard<std::mutex> l(lock_); strncpy_s(state_.note, text.c_str(), _TRUNCATE); }
    void Become(int state) { std::lock_guard<std::mutex> l(lock_); state_.state = state; }
    void Wait(int ms) { for (; ms > 0 && !quit_; ms -= 20) Sleep(20); }

    void Run() {
        std::vector<std::unique_ptr<Eye>> eyes;
        for (const std::wstring& path : FindSensorPaths()) {
            auto e = std::make_unique<Eye>();
            e->path = path; e->serial = Serial(path);
            if (e->serial.empty()) { Note("Windows cannot tell the sensors apart. Plug them in again"); return; }
            if (eyes.size() < kRoomSensors) eyes.push_back(std::move(e));
        }
        if (eyes.empty()) { Note("No sensor plugged in"); return; }
        {
            std::lock_guard<std::mutex> l(lock_);
            state_.sensors = (int)eyes.size();
            for (size_t i = 0; i < eyes.size(); ++i) strncpy_s(state_.sensor[i].serial, eyes[i]->serial.c_str(), _TRUNCATE);
        }

        Lights lights;   // switches the headset's lights on, and off again at the end
        unsigned char id[5];
        Model model;
        for (const double from = Now(); !quit_;) {
            if (lights.Take(0, model)) headset_ = model;
            if (!headset_.empty() && lights.Radio(id)) break;
            if (SteamVrRuns()) Note("Close SteamVR first");
            else if (lights.recovery()) Note("Unplug the headset and plug it back in");
            else if (Now() - from > 3) Note("Plug in the headset");
            else Note("");
            Wait(50);
        }
        if (quit_) return;
        std::copy(id, id + 5, id_);
        Note("");
        zero_ = Now();
        if (quit_) return;
        Become(ROOM_LOOKING);
        std::thread level(&RoomFinder::Level, this);
        for (size_t i = 0; i < eyes.size(); ++i) eyes[i]->thread = std::thread(&RoomFinder::Watch, this, eyes[i].get(), (int)i);
        const double started = Now();
        size_t tried = 0;
        int most = 0, fitted = 0;   // places: so far, and in what is saved
        double grew = started, switched = started;
        size_t at_switch = 0;
        bool finished = false;
        while (!quit_ && !finished) {
            Wait(100);
            size_t kept = 0;
            const int have = Collect((int)eyes.size(), kept);
            const double now = Now();
            std::string note;
            if (SteamVrRuns()) note = "Close SteamVR first";
            else if (lights.recovery()) note = "Unplug the headset and plug it back in";
            else if (!lights.Radio(id)) note = "Plug in the headset";
            {
                std::lock_guard<std::mutex> l(lock_);
                state_.have = std::min(have, kNeed);
                for (size_t i = 0; i < eyes.size(); ++i) {
                    state_.sensor[i].on = now - eyes[i]->last_picture < 1;
                    state_.sensor[i].sees = now - eyes[i]->last_sight < 0.8;
                    if ((int)i != paused_ && note.empty() && now - std::max(started, eyes[i]->last_picture.load()) > 4 && !eyes[i]->error.empty() &&
                        !(paused_ >= 0 && eyes[i]->shortages && now - switched < 4)) note = eyes[i]->error;
                }
                // With three sensors, two streams may be all Windows can reserve. Tied() and SolveRoom()
                // can use A+B followed by B+C: each pair still has to see the very same flashes.
                if (eyes.size() == 3) {
                    if (paused_ < 0) {
                        for (int i = 0; i < 3; ++i) {
                            if (eyes[i]->shortages < 2 || !state_.sensor[(i + 1) % 3].on || !state_.sensor[(i + 2) % 3].on) continue;
                            if (kept < kNeed && now - started < 10) continue;
                            paused_ = (i + 1) % 3;
                            switched = now;
                            at_switch = kept;
                            break;
                        }
                    } else if ((now - switched >= 4 && kept >= at_switch + 2 * kNeed) || now - switched >= 10) {
                        paused_ = (paused_ + 1) % 3;
                        switched = now;
                        at_switch = kept;
                    }
                    if (paused_ >= 0 && note.empty()) note = "Calibrating in pairs (Windows 1450). " + eyes[paused_]->serial + " is waiting.";
                }
            }
            if (note.empty() && !have && now - started > 1.5) {
                for (const auto& eye : eyes) {
                    if (now - eye->last_picture >= 1 || now - eye->last_sight < 0.8) continue;
                    if (now - eye->last_rear < 0.8)
                        note = eye->serial + " sees the rear strap. Turn the front toward the sensor.";
                    else if (now - eye->last_pattern < 0.8)
                        note = eye->serial + (now - eye->last_phase < 0.8 ?
                            " sees blinking lights. Tilt the headset slightly." :
                            " sees lights but cannot sync the flashes.");
                    if (!note.empty()) break;
                }
            }
            if (note != std::string(Read().note)) Note(note);
            // First a quick answer, from wherever the headset is. Then better ones, as it gets to other places.
            const int places = std::min(kPlaces, Places(kept_, (int)eyes.size()));
            const bool reachedTarget = places == kPlaces && most < kPlaces;
            if (places > most) { most = places; grew = now; }
            // Test the full set as soon as it arrives, even at the end of a short sweep.
            const bool nextBatch = solved_ ? places >= std::min(kPlaces, fitted + 4) && kept >= tried + 20 : kept >= tried + 5;
            if (have >= kNeed && (reachedTarget || nextBatch)) {
                tried = kept;
                int from = 0;
                if (Work(eyes, from)) { if (!solved_) grew = Now(); solved_ = true; fitted = from; }
            }
            finished = solved_ && (result_ == ROOM_FAILED || eyes.size() == 1 || (fitted >= kPlaces && exact_) || now - grew > kIdle);
            std::lock_guard<std::mutex> l(lock_);
            state_.solved = solved_;
            state_.places = most;
        }
        stop_ = true;
        for (auto& e : eyes) e->thread.join();
        level.join();
    }

    // Which way is up for the headset, all the time.
    void Level() {
        while (!quit_ && !stop_) {
            Handle ask(OpenHeadset(L"mi_00", GENERIC_READ | GENERIC_WRITE, 0)), reports(OpenHeadset(L"mi_00", GENERIC_READ, FILE_FLAG_OVERLAPPED));
            Turning turning;
            BYTE big[69] = { 3 };
            if (ask.ok() && reports.ok() && HidD_GetFeature(ask.h, big, sizeof(big))) {
                turning.factory.Read(big);
                FullRate(ask.h);
                HidD_SetNumInputBuffers(reports.h, 256);
                Reader in(reports.h);
                bool fine = in.Ask();
                while (fine && !quit_ && !stop_) {
                    if (WaitForSingleObject(in.event.h, 100) != WAIT_OBJECT_0) continue;
                    DWORD got = 0;
                    fine = in.Take(got);
                    if (fine && got >= 48 && in.report[0] == 0x0B) {
                        turning.Take(in.report);
                        const Quat q = turning.now();
                        const V3 up = Turned({ q.w, -q.x, -q.y, -q.z }, { 0, 1, 0 });
                        std::lock_guard<std::mutex> l(lock_);
                        // The motion sensor's x and z point the other way than those of the lights.
                        if (turning.ready()) ups_.push_back({ Now(), { -up.x, up.y, -up.z } });
                        while (ups_.size() > 1000) ups_.pop_front();
                    }
                    fine = fine && in.Ask();
                }
            }
            for (int i = 0; i < 25 && !quit_ && !stop_; ++i) Sleep(20);
        }
    }

    // Pictures of one sensor, until it is over. If it is busy or drops out, again and again.
    // Use a recent verified flash from another camera to bootstrap decoding.
    // Compare capture timestamps, not thread order. A hint never supplies a pose.
    FlashClock reference_;
    int SharedStep(double received) {
        std::lock_guard<std::mutex> l(lock_);
        return reference_.Estimate(received);
    }

    void Watch(Eye* e, int number) {
        while (!quit_ && !stop_) {
            // Wait for the outgoing camera to close its USB stream before opening the next one.
            const int paused = paused_;
            if (paused == number) { released_ = number; Sleep(50); continue; }
            if (paused != released_) { Sleep(50); continue; }
            try {
                Device dev(e->path);
                struct Stopper { Device& d; ~Stopper() { d.Stop(); } } stopper{ dev };
                dev.Start();
                std::unique_ptr<Stc, decltype(&StcClose)> look(StcWith(headset_, true), &StcClose);
                StcLens(look.get(), dev.LensData().data());
                { std::lock_guard<std::mutex> l(lock_); e->lens = StcLensOf(look.get()); e->known = true; }
                dev.Synced(id_);
                FlashClock flashes;
                double last = Now();
                while (!quit_ && !stop_ && paused_ != number) {
                    // Keep consecutive flashes for the ten-frame LED codes, even if
                    // another USB transfer completed while processing the last one.
                    const BYTE* gray = dev.Next(100, false, true);
                    const double now = Now();
                    if (!gray) {
                        if (now - last > 3) throw SensorError("The sensor hears no flashes from the headset", CV1_NO_PICTURE, 0);
                        continue;
                    }
                    e->last_picture = last = now;
                    { std::lock_guard<std::mutex> l(lock_); e->error.clear(); e->shortages = 0; }
                    const double received = dev.came();
                    Sight s;
                    int hint = flashes.Next(received);
                    if (hint < 0) hint = SharedStep(received);
                    const bool found = StcSight(look.get(), gray, s, nullptr, hint);
                    if (found && s.phaseConfirmed) flashes.Confirm(received, s.step);
                    dev.Release();
                    if (s.dots >= 4) e->last_pattern = now;
                    if (s.rear) e->last_rear = now;
                    if (s.step >= 0) e->last_phase = now;
                    if (!found) continue;
                    e->last_sight = now;
                    if (s.step >= 0 && s.pairs.size() >= 5 && s.miss < 1.5) Add(number, received, std::move(s));
                }
                try { dev.Free(); } catch (const SensorError&) {}
            } catch (const SensorError& x) {
                std::lock_guard<std::mutex> l(lock_);
                e->shortages = x.code == ERROR_NO_SYSTEM_RESOURCES ? e->shortages + 1 : 0;
                e->error = e->serial + ": " + x.what();
            }
            for (int i = 0; i < 50 && !quit_ && !stop_ && paused_ != number; ++i) Sleep(20);
        }
    }

    // The code identifies the step. The timestamp identifies the ten-flash cycle.
    void Add(int sensor, double now, Sight s) {
        std::lock_guard<std::mutex> l(lock_);
        if (s.phaseConfirmed && now > reference_.anchor) reference_.Confirm(now, s.step);
        if (phase_ < 0) { phase_ = s.step; zero_ = now; }
        const double flash = (now - zero_) / kFlash + phase_;
        const long long number = s.step + 10 * std::llround((flash - s.step) / 10);
        if (number <= closedThrough_) return;   // a delayed repeat cannot count twice
        V3 up;
        double near_by = 0.01;
        for (const auto& u : ups_) if (std::fabs(u.first - (now - kLate)) < near_by) { near_by = std::fabs(u.first - (now - kLate)); up = u.second; }
        if (near_by >= 0.01) return;
        // The headset can look much the same leaning another way. Then up is not where it usually is for this sensor.
        // Every place has the same say in what is usual: lying somewhere for long, it can look wrong all the time.
        std::vector<Vote>& votes = votes_[sensor];
        const V3 here = s.pose.Turn(up);
        auto vote = std::find_if(votes.begin(), votes.end(), [&](const Vote& v) { return SamePlace(v.pose, s.pose); });
        if (vote == votes.end()) vote = votes.insert(vote, { s.pose, 0 });
        if (vote->count < 30) { ++vote->count; ups_seen_[sensor].push_back(here); }
        if (ups_seen_[sensor].size() < 15) return;
        const bool wrong = Between(Middle(ups_seen_[sensor]), here) > 4;
        Moment& m = open_[number];
        if (m.seen.empty()) m.up = up;
        if (std::none_of(m.seen.begin(), m.seen.end(), [&](const Seen& e) { return e.sensor == sensor; })) m.seen.push_back({ sensor, s.pose, std::move(s.pairs), wrong });
    }

    // Only the collector owns kept_. Never block camera and IMU input while pruning it.
    void Keep(Moment m) {
        if (std::all_of(m.seen.begin(), m.seen.end(), [](const Seen& e) { return e.wrong; })) return;
        std::sort(m.seen.begin(), m.seen.end(), [](const Seen& a, const Seen& b) { return a.sensor < b.sensor; });
        // Cache the same pairwise counts used to evict the oldest of the most crowded views.
        // Only pairs involving the incoming or outgoing flash can change.
        int count = 1;
        for (size_t i = 0; i < kept_.size(); ++i) if (SamePlace(kept_[i], m)) {
            ++crowd_[i];
            ++count;
        }
        kept_.push_back(std::move(m));
        crowd_.push_back(count);
        ++added_;
        if (kept_.size() <= 400) return;
        const size_t from = std::max_element(crowd_.begin(), crowd_.end()) - crowd_.begin();
        for (size_t i = 0; i < kept_.size(); ++i)
            if (SamePlace(kept_[from], kept_[i])) --crowd_[i];
        kept_.erase(kept_.begin() + from);
        crowd_.erase(crowd_.begin() + from);
    }

    int Collect(int sensors, size_t& kept) {
        std::vector<Moment> ready;
        {
            std::lock_guard<std::mutex> l(lock_);
            const long long newest = open_.empty() ? 0 : open_.rbegin()->first;
            while (!open_.empty()) {
                auto first = open_.begin();
                // Incomplete flashes still get ten intervals for slower sensors to catch up.
                if ((int)first->second.seen.size() < sensors && first->first >= newest - 10) break;
                if (sensors == 1 || first->second.seen.size() >= 2)
                    ready.push_back(std::move(first->second));
                closedThrough_ = first->first;
                open_.erase(first);
            }
        }
        for (auto& m : ready) Keep(std::move(m));
        kept = added_;
        std::vector<std::vector<int>> links(sensors, std::vector<int>(sensors));
        for (const Moment& m : kept_) for (const Seen& a : m.seen) for (const Seen& b : m.seen) if (a.sensor != b.sensor) ++links[a.sensor][b.sensor];
        return sensors == 1 ? (int)kept_.size() : Tied(links);
    }

    // Works it out from what there is and saves it. False if that is not good enough yet.
    bool Work(const std::vector<std::unique_ptr<Eye>>& eyes, int& places) {
        auto moments = solved_ ? Spread(kept_, kEach) : kept_;
        std::vector<Lens> lenses;
        std::vector<std::string> serials;
        {
            std::lock_guard<std::mutex> l(lock_);
            for (const auto& e : eyes) { if (!e->known) return false; lenses.push_back(e->lens); serials.push_back(e->serial); }
        }
        const Solved s = SolveRoom(std::move(moments), lenses);
        if (!s.ok || s.miss > kMissMost || s.used < kMinUsed) return false;   // go on collecting
        places = std::min(kPlaces, Places(s.from, (int)lenses.size()));
        if (!solved_) {   // the first answer only has to be a fair one
            const Twice chance = SolveTwice(s.from, lenses, false);
            if (!chance.ok || chance.metres > 0.02 || chance.degrees > 0.7) return false;
        }
        const Twice twice = SolveTwice(s.from, lenses, true);
        exact_ = twice.ok && twice.metres <= kSame && twice.degrees <= kSameTurn;
        if (!solved_) before_ = LoadLayouts(file_);   // lined up with what was there before this run, not with its own first answer
        Fitted f = FitRoom(s, serials, before_.empty() ? nullptr : &before_[0], places);
        SYSTEMTIME t;
        GetLocalTime(&t);
        char when[32];
        std::snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        f.layout.when = when;
        // If nothing seems to have moved, one made from more places is the better one, and stays.
        const bool sameSetup = !written_ && f.kept && f.moved.empty() && f.layout.sensors.size() == before_[0].sensors.size();
        const bool older = sameSetup && (std::min(kPlaces, before_[0].places) > places ||
            (before_[0].places >= kPlaces && !exact_));
        const bool saved = older || SaveLayout(file_, f.layout, written_);
        written_ = written_ || (saved && !older);
        std::lock_guard<std::mutex> l(lock_);
        result_ = saved ? ROOM_SAVED : ROOM_FAILED;
        if (!saved || paused_ < 0) strncpy_s(state_.note, saved ? "" : "The sensor positions could not be saved", _TRUNCATE);
        state_.miss = s.miss;
        state_.kept = f.kept;
        state_.older = older;
        state_.exact = places >= kPlaces && exact_;
        state_.within = places > 1 && twice.ok ? (float)twice.metres : 0;
        state_.apart = 0;
        for (const Pose& a : s.cameras) for (const Pose& b : s.cameras) state_.apart = std::max(state_.apart, (float)Len(Inverse(a).t - Inverse(b).t));
        return true;
    }

    const std::wstring file_;
    std::mutex lock_;   // shared readings, pending flashes, and published status
    RoomState state_{};
    std::deque<std::pair<double, V3>> ups_;
    std::map<long long, Moment> open_;   // by number of the flash; other sensors may still add to them
    long long closedThrough_ = (std::numeric_limits<long long>::min)();
    std::vector<Moment> kept_;
    std::vector<int> crowd_;
    struct Vote { Pose pose; int count; };
    std::vector<Vote> votes_[kRoomSensors];      // places each sensor saw the headset in, and how often they counted
    std::vector<V3> ups_seen_[kRoomSensors];     // where up was then
    int result_ = ROOM_FAILED;            // what it comes to, told once every sensor is let go
    size_t added_ = 0;
    std::vector<Layout> before_;         // what was saved before this run
    std::atomic<bool> solved_{ false };  // there is an answer
    bool exact_ = false;                 // two answers from different places came to the same
    bool written_ = false;               // and it is in the file
    int phase_ = -1;
    double zero_ = 0;
    Model headset_;                      // set before the threads start
    unsigned char id_[5]{};
    std::atomic<int> paused_{ -1 }, released_{ -1 };   // only while calibrating in pairs
    std::atomic<bool> quit_{ false }, stop_{ false };
    std::thread thread_;
};

std::unique_ptr<RoomFinder> g_room;
}  // namespace

STC_API void StcRoomStart(const wchar_t* file) { g_room.reset(); g_room = std::make_unique<RoomFinder>(file); }
STC_API void StcRoomStop(bool wait) { if (wait) g_room.reset(); else if (g_room) g_room->Quit(); }
STC_API void StcRoomRead(RoomState* s) { if (g_room) *s = g_room->Read(); else *s = {}; }
