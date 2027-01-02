#include "touch.h"
#include "native_bridge.h"
#include "receiver.h"
#include "battery.h"
#include "hid.h"
#include "pair.h"
#include "paired.h"
#include "power.h"
#include "touch_body.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>

namespace {
double Clock() {   // ms, finer than GetTickCount64
    LARGE_INTEGER now, second;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&second);
    return now.QuadPart * 1000.0 / second.QuadPart;
}

// While SteamVR runs it decides when a controller is turned off, after 5 minutes unless set otherwise. So they do not fall
// asleep after their usual minute. An hour, in case SteamVR is set to never do it.
constexpr DWORD kRest = 3600;
// Match long_press_expiry in controller.h. Releasing earlier leaves recentering to SteamVR.
constexpr ULONGLONG kHeldOff = 3000;   // ms

// What the factory measured, kept in a file once it was read: that takes some seconds. The file is named after the Touch's own
// checksum of it, and "Show tracking" uses the same ones.
struct FactoryText {
    std::wstring file;
    std::string text;
    int size = 0, failed = 0;
    ULONGLONG wait = 0;
    bool done = false;

    // One step, a single question to the Touch. True when scale was filled in.
    template <class Ask> bool Step(ULONGLONG now, TouchScale& scale, Ask ask) {
        if (done || now < wait) return false;
        char part[20]{};
        if (file.empty()) {
            if (!ask(0x1BF0, 16, part)) return Fail(now);
            const std::wstring settings = SettingsPath();
            const std::wstring steamvr = settings.substr(0, settings.find_last_of(L'\\'));
            std::wstring name = steamvr.substr(0, steamvr.find_last_of(L'\\') + 1) + L"touch-";
            for (int i = 0; i < 16; ++i) { name += L"0123456789abcdef"[(BYTE)part[i] >> 4]; name += L"0123456789abcdef"[part[i] & 15]; }
            file = name + L".json";
            std::ifstream f(file.c_str(), std::ios::binary);
            text.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (scale.Read(text)) { scale.ends = file.substr(0, file.size() - 5) + L"-stick.txt"; return done = true; }
            text.clear();
            return false;
        }
        if (!size) {
            if (!ask(0, 20, part) || part[0] != 1 || part[1] != 0) return Fail(now);
            size = (BYTE)part[2] | (BYTE)part[3] << 8;
            text.assign(part + 4, 16);
            return false;
        }
        const int have = (int)text.size(), want = std::min(20, size - have);
        if (want > 0) {
            if (!ask(have + 4, want, part)) return Fail(now);
            text.append(part, want);
            failed = 0;
        }
        if ((int)text.size() < size) return false;
        text.resize(size);
        if (!scale.Read(text)) { size = 0; text.clear(); return Fail(now); }
        const std::wstring fresh = file + L".new";   // so nobody reads half a file
        bool good = false;
        { std::ofstream f(fresh.c_str(), std::ios::binary); f << text; f.flush(); good = f.good(); }
        if (good) MoveFileExW(fresh.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
        scale.ends = file.substr(0, file.size() - 5) + L"-stick.txt";
        return done = true;
    }
    // The same from the file alone, for when the Touch cannot be asked.
    bool Known(const std::wstring& name, TouchScale& scale) {
        if (done || name.empty()) return false;
        std::ifstream f(name.c_str(), std::ios::binary);
        const std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!scale.Read(all)) return false;
        file = name; text = all;
        scale.ends = file.substr(0, file.size() - 5) + L"-stick.txt";
        return done = true;
    }
private:
    bool Fail(ULONGLONG now) { wait = now + (++failed > 20 ? 10000 : 200); return false; }
};
// Which Touch was last used in each hand, and its factory file. Meta's tracking has the headset's radio to itself, so a
// controller that is switched on then cannot be asked who it is.
struct LastTouch {
    std::string serial[2], file[2];
    static std::wstring Folder() { const std::wstring s = SettingsPath(); return s.substr(0, s.find_last_of(L'\\') + 1); }
    void Load() {
        PairedList paired;   // what the app knows
        paired.Load(Folder() + L"controllers.txt");
        for (int t = 0; t < 2; ++t) { const auto all = paired.Get(t); if (!all.empty() && all[0] != "?") serial[t] = all[0]; }
        std::ifstream f((Folder() + L"last-touch.txt").c_str());
        for (int t = 0; t < 2; ++t) { std::string s, n; if (!(f >> s >> n)) break; if (s != "-") { serial[t] = s; file[t] = n == "-" ? "" : n; } }
    }
    std::wstring Path(int t) const {
        if (file[t].empty()) return {};
        const std::wstring own = Folder(), up = own.substr(0, own.size() - 1);
        return up.substr(0, up.find_last_of(L'\\') + 1) + std::wstring(file[t].begin(), file[t].end());
    }
    void Keep(int t, const std::string& is, const std::wstring& path) {
        const std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
        std::string plain;
        for (wchar_t c : name) plain += (char)c;   // only ever touch-<hex>.json
        if (serial[t] == is && file[t] == plain) return;
        serial[t] = is; file[t] = plain;
        const std::wstring to = Folder() + L"last-touch.txt", fresh = to + L".new";
        bool good = false;
        {
            std::ofstream f(fresh.c_str());
            for (int i = 0; i < 2; ++i) f << (serial[i].empty() ? "-" : serial[i]) << ' ' << (file[i].empty() ? "-" : file[i]) << '\n';
            f.flush(); good = f.good();
        }
        if (good) MoveFileExW(fresh.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
};
}  // namespace

void TouchLink::Start() {
    if (quit_) return;
    quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    deaf_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    shake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    StartReceiver(this);
    hear_ = std::thread(&TouchLink::Hear, this);
    talk_ = std::thread(&TouchLink::Talk, this);
}

void TouchLink::Stop(bool turn_off) {
    if (!quit_) return;
    StopReceiver();
    all_off_ = turn_off;
    SetEvent(quit_);
    talk_.join();
    SetEvent(deaf_);
    hear_.join();
    CloseHandle(quit_);
    CloseHandle(deaf_);
    CloseHandle(shake_);
    quit_ = deaf_ = shake_ = nullptr;
}

void TouchLink::Vibrate(int touch, float seconds, float frequency, float strength) {
    if (touch >= 2) return;
    { const std::lock_guard<std::mutex> hold(lock_); vibration_[touch].Shake(seconds, frequency, strength); }
    if (shake_) SetEvent(shake_);
}

void TouchLink::Hear() { do Listen(); while (WaitForSingleObject(deaf_, 300) != WAIT_OBJECT_0); }
void TouchLink::Talk() { do Speak(); while (WaitForSingleObject(quit_, 300) != WAIT_OBJECT_0); }

// Until the headset is gone or it is time to stop.
bool TouchLink::Listen() {
    if (!headset_.connected()) return false;
    Handle radio(OpenHeadset(L"mi_01", GENERIC_READ, FILE_FLAG_OVERLAPPED));
    if (!radio.ok()) return false;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    HidD_SetNumInputBuffers(radio.h, 256);
    TouchReader reader[2];
    TouchInput told[2];
    ULONGLONG heard[2]{}, menu[2]{};
    unsigned clock[2]{}, moves[2]{};
    using Message = std::array<BYTE, 28>;
    std::deque<Message> before[2][2];   // [place in the report][touch]
    auto tell = [&](int t) {
        if (reader[t].now == told[t]) return;
        told[t] = reader[t].now;
        { const std::lock_guard<std::mutex> hold(lock_); input_[t] = told[t]; }
        if (on_input) on_input(t);
    };
    struct LetGo { decltype(tell)& say; TouchReader* r; ~LetGo() { for (int t = 0; t < 2; ++t) { r[t].Release(); say(t); } } } let_go{ tell, reader };
    Reader air(radio.h);
    if (!air.Ask()) return false;
    const HANDLE events[] = { deaf_, air.event.h };
    for (;;) {
        const DWORD which = WaitForMultipleObjects(2, events, FALSE, 100);
        if (which == WAIT_OBJECT_0) return true;
        const ULONGLONG now = GetTickCount64();
        if (which == WAIT_OBJECT_0 + 1) {
            DWORD got = 0;
            if (!air.Take(got)) return false;   // unplugged
            BYTE report[64];
            std::memcpy(report, air.report, sizeof(report));
            if (!air.Ask()) return false;
            if (got >= 61 && report[0] == 0x0C) for (int place = 0; place < 2; ++place) {
                Message m;
                std::memcpy(m.data(), report + 5 + 28 * place, m.size());
                if (m[0] != 2 && m[0] != 3) continue;   // 1 is the remote
                const int t = m[0] - 2;
                // The headset repeats a controller's last words after it went away, so only new ones count.
                std::deque<Message>& old = before[place][t];
                if (std::find(old.begin(), old.end(), m) != old.end()) continue;
                old.push_back(m);
                if (old.size() > 4) old.pop_front();
                if (old.size() < 3) continue;
                heard[t] = now;
                unsigned when;
                std::memcpy(&when, m.data() + 1, 4);
                const int later = (int)(when - clock[t]);   // microseconds
                if (when && later <= 0 && later > -200000) continue;   // older than what is known
                // A reboot starts the controller clock over. A normal 32-bit wrap still has a small positive delta.
                const bool restarted = when && when < clock[t] && (later < 0 || later > 1000000);
                clock[t] = when;
                { const std::lock_guard<std::mutex> hold(lock_); words_[t].push_back({ now, restarted }); reader[t].Use(scale_[t]); }
                if(!NativeCV1::owns) headset_.tracker().HandSays(t, m.data());
                if (++moves[t] % 2 == 0 && on_move) on_move(t);
                reader[t].Take(m.data());
                // Count the release report too, in case the button came up between power checks.
                if (reader[t].now.menu && !told[t].menu) menu[t] = now;
                else if (told[t].menu && menu[t] && now - menu[t] >= kHeldOff) {
                    held_off_[t] = true;
                    menu[t] = 0;
                }
                if (reader[t].ends.fresh) reader[t].ends.Save(reader[t].scale.ends);
                if (reader[t].moving) { const std::lock_guard<std::mutex> hold(lock_); now_[t].moved = now; }
                tell(t);
            }
        }
        if (!headset_.connected()) return false;
        for (int t = 0; t < 2; ++t) if (heard[t] && now - heard[t] > 400) { heard[t] = 0; reader[t].Release(); tell(t); }   // out of reach: nothing stays pressed
    }
}

bool TouchLink::Speak() {
    if (!headset_.connected()) return false;
    Handle radio(OpenHeadset(L"mi_01", GENERIC_READ | GENERIC_WRITE, 0));
    if (!radio.ok()) return false;
    TouchPower power[2];
    TouchBattery battery[2];
    FactoryText factory[2];
    std::string serial[2];
    bool named[2]{};      // asked since it last woke up
    bool guessed[2]{};    // not asked: the one that was used last
    LastTouch before;
    before.Load();
    bool let_go[2]{};     // held long enough: off as far as SteamVR is concerned, though it waits to be let go
    ULONGLONG asked[2]{}, last[2]{}, ending = 0;
    { const std::lock_guard<std::mutex> hold(lock_); for (auto& w : words_) w.clear(); }
    for (int t = 0; t < 2; ++t) { power[t].rest = kRest; turn_off_[t] = held_off_[t] = false; }
    struct Gone { TouchLink& me; ~Gone() { for (int t = 0; t < 2; ++t) { { const std::lock_guard<std::mutex> hold(me.lock_); me.now_[t] = {}; me.scale_[t] = {}; } me.headset_.tracker().HandGone(t); me.headset_.TellTouch(t, CV1_TOUCH_OFF, 0, ""); } } } gone{ *this };
    // Never two at a time to the headset; its other part does not wait for this one (see headset.cpp).
    auto alone = [&](auto say) { const std::lock_guard<std::mutex> hold(headset_.sending()); if(NativeCV1::owns)return decltype(say()){}; return say(); };
    const HANDLE events[] = { quit_, shake_ };
    for (;;) {
        if (!headset_.connected()) return false;
        if (!ending && WaitForMultipleObjects(2, events, FALSE, 10) == WAIT_OBJECT_0) {
            ending = GetTickCount64();
            for (int t = 0; t < 2; ++t) {
                if (all_off_) power[t].TurnOff(ending);
                else if (power[t].State() == CV1_TOUCH_AWAKE) alone([&] { return TouchTell(radio.h, t, TouchPower::kSleepAfter, 60, false); });   // as it was
            }
        }
        if (ending) {
            if (!all_off_ || (!power[0].Busy() && !power[1].Busy()) || GetTickCount64() - ending > 2500) return true;
            Sleep(10);
        }
        for (int t = 0; t < 2; ++t) {
            std::vector<Word> words;
            { const std::lock_guard<std::mutex> hold(lock_); words.swap(words_[t]); }
            for (const Word& w : words) {
                // A quick wake can beat the 1.5 s silence check. Do not send the old shutdown to the new session.
                if (w.restarted && power[t].State() == CV1_TOUCH_ENDING) {
                    power[t] = {};
                    power[t].rest = kRest;
                    named[t] = false;
                }
                power[t].Heard(last[t] = w.at);
            }
            ULONGLONG now = GetTickCount64();
            if (turn_off_[t].exchange(false) || headset_.AskedOff(t)) power[t].TurnOff(now);
            {   // held for long enough it turns off, as other controllers do. SteamVR recenters before that, see MenuButtons
                const std::lock_guard<std::mutex> hold(lock_);
                power[t].pressed = input_[t].menu;
                if (held_off_[t].exchange(false) && power[t].State() == CV1_TOUCH_AWAKE) {
                    vibration_[t].Shake(0.2f, 160, 1);   // now it can be let go
                    power[t].TurnOff(now);
                    let_go[t] = true;
                }
            }
            power[t].Step(now, [&](BYTE what, DWORD value, bool patient) { return alone([&] { return TouchTell(radio.h, t, what, value, patient); }); });
            const int state = power[t].State();
            const bool awake = state == CV1_TOUCH_AWAKE, letting_go = state == CV1_TOUCH_ENDING && power[t].pressed;
            if (awake || letting_go) {
                TouchVibration::Message shake;
                bool due = false;
                { const std::lock_guard<std::mutex> hold(lock_); due = vibration_[t].Next(Clock(), volume, shake); }
                if (due && !alone([&] { return TouchVibrate(radio.h, t, shake.frequency, shake.strength); })) { const std::lock_guard<std::mutex> hold(lock_); vibration_[t].Lost(); }
            }
            if (state == CV1_TOUCH_OFF) { if (!serial[t].empty()) headset_.tracker().HandGone(t); serial[t].clear(); battery[t] = {}; factory[t] = {}; asked[t] = 0; named[t] = guessed[t] = false; }   // it may be another one next time
            else if (!ending) {
                now = GetTickCount64();
                if (state == CV1_TOUCH_ASLEEP || (guessed[t] && !NativeCV1::owns)) named[t] = false;
                if (awake && !named[t] && now - asked[t] >= 300) {
                    asked[t] = now;
                    std::string is = alone([&] { return TouchSerial(radio.h, t); });
                    if (!is.empty()) guessed[t] = false;
                    else if (NativeCV1::owns && serial[t].empty()) { is = before.serial[t]; guessed[t] = !is.empty(); }
                    named[t] = !is.empty();
                    if (named[t] && is != serial[t]) { headset_.tracker().HandGone(t); serial[t] = is; battery[t] = {}; factory[t] = {}; }
                }
                if (battery[t].Due(now, awake, state == CV1_TOUCH_ASLEEP, last[t])) battery[t].Said(now, alone([&] { return TouchVoltage(radio.h, t, !awake); }), awake);
                TouchScale scale;
                const bool same = NativeCV1::owns && serial[t] == before.serial[t];
                if (awake && !serial[t].empty() && ((same && factory[t].Known(before.Path(t), scale)) || factory[t].Step(now, scale, [&](int at, int count, char* out) { return alone([&] { return TouchMemory(radio.h, t, at, count, out); }); }))) {
                    if (!guessed[t]) before.Keep(t, serial[t], factory[t].file);
                    if (TouchBody body; body.Read(factory[t].text)) headset_.tracker().HandHere(t, body);
                    const std::lock_guard<std::mutex> hold(lock_);
                    scale_[t] = scale;
                }
            }
            {
                const std::lock_guard<std::mutex> hold(lock_);
                if (state != CV1_TOUCH_ENDING) let_go[t] = false;
                now_[t].state = let_go[t] ? CV1_TOUCH_OFF : state; now_[t].mv = battery[t].mv; now_[t].serial = serial[t];
                if (state == CV1_TOUCH_OFF) scale_[t] = {};
                if (!awake && !letting_go) vibration_[t].Forget();
            }
            headset_.TellTouch(t, state, battery[t].mv, serial[t]);
        }
    }
}
#include "receiver.inl"
