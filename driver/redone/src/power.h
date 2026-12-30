// power.h - whether a Touch is awake, and turning it off. A Touch that nobody uses falls asleep after a minute: it then
// only says something every 0.75 s. After a week of that it goes off, until a button is pressed. Turning it off is asking
// for that at once: its firmware then does the same as after the week, 0.1 s later. Its settings start afresh with it.
#pragma once
#include "cv1.h"
#include <windows.h>
#include <deque>

struct TouchPower {
    // Sends a Touch something; false if it did not confirm it. patient: keep trying for 0.4 s, for one that is asleep.
    // kPower: 0 off, 1 asleep, 2 awake, 3 restart. The others are seconds and minutes.
    enum Word : BYTE { kPower = 0x17, kSleepAfter = 0x18, kOffAfter = 0x19 };

    DWORD rest = 60;   // seconds unused until it falls asleep
    bool pressed = false;   // its button is still down: turned off now, it would come straight back on. So that waits
    int State() const { return state; }
    bool Busy() const { return wanted && !sent; }   // it still has to be told to turn off

    void Heard(ULONGLONG now) { last = now; words.push_back(now); }   // something new, not a repeat
    void TurnOff(ULONGLONG now) { if (!wanted && (state == CV1_TOUCH_AWAKE || state == CV1_TOUCH_ASLEEP)) { wanted = now; sent = 0; state = CV1_TOUCH_ENDING; } }

    template <class Tell> void Step(ULONGLONG now, Tell tell) {
        while (!words.empty() && now - words.front() > 1000) words.pop_front();
        if (!last || now - last > (sent ? 1500u : 4000u)) { const DWORD keep = rest; *this = {}; rest = keep; return; }
        if (!since) since = now;
        const bool awake = words.size() > 50, asleep = words.size() < 20 && now - since > 1500;

        if (wanted) {
            state = CV1_TOUCH_ENDING;
            if (pressed && now - wanted < 10000) return;
            if (now - wanted > 15000) { wanted = sent = 0; usual = false; }   // it will not
            else {
                if (sent && now - sent > 3000) sent = 0;   // it still talks, so ask again
                if (!sent && now - tried >= 100 && (awake || (asleep && now - last >= 430 && now - last < 700))) {   // asleep, it only listens when it talks
                    tried = now;
                    if (tell(kPower, 0, !awake)) sent = now;
                }
                return;
            }
        }
        if (awake) state = CV1_TOUCH_AWAKE;
        else if (asleep) state = CV1_TOUCH_ASLEEP;
        else if (state == CV1_TOUCH_OFF) state = CV1_TOUCH_AWAKE;   // just turned on
        if (awake && !usual && now - tried > 500) {
            tried = now;
            usual = tell(kSleepAfter, rest, false) && tell(kOffAfter, 7 * 24 * 60, false);
        }
    }

private:
    int state = CV1_TOUCH_OFF;
    ULONGLONG last = 0, since = 0, wanted = 0, sent = 0, tried = 0;
    bool usual = false;     // usual: it has the usual times
    std::deque<ULONGLONG> words;           // when it said something, the last second
};
