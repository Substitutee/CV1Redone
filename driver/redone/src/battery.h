// battery.h - the battery of a Touch, by the voltage it measures. It also works out a percentage itself, which Meta
// shows, but that is 100 for anything above 1.20 V, where an AA has already lost most of its charge.
#pragma once
#include <windows.h>

struct TouchBattery {
    int mv = 0;            // 0: not known yet

    // Often while it is awake. One that is asleep is asked only if it has not said yet, and a few times at most.
    // Not in its first 2 s: just turned on it measures up to 14 mV less, 16% on a rechargeable. That is gone after 1 s.
    bool Due(ULONGLONG now, bool awake, bool asleep, ULONGLONG heard) {
        if (awake && !met) met = now;
        if (awake) return now - met >= 2000 && (!asked || now - asked >= (mv && !rested ? 10000u : 1000u));
        return asleep && !mv && tries < 10 && now - asked >= 700 && now - heard >= 430 && now - heard < 700;   // it only listens when it talks
    }

    void Said(ULONGLONG now, int millivolts, bool awake) {
        asked = now;
        if (!awake) ++tries;
        if (millivolts < 500 || millivolts > 2000) return;   // no answer
        if (!awake) millivolts -= 15;   // asleep it takes nearly nothing from the battery, which then measures 13 to 21 mV more
        const double off = millivolts - mean;
        mean += mv && !rested && off > -60 && off < 60 ? off * 0.2 : off;   // calm: on a rechargeable 1 mV is almost 2%
        rested = !awake;   // only about right: the first one awake replaces it
        mv = (int)(mean + 0.5);
    }

    // How full that is, 0 to 100, rounded up. This is the percentage to use everywhere, also for SteamVR. 0 is 0.90 V, where
    // a Touch goes off. Read from Energizer's graphs at 21 C: E91 (alkaline) at 43 ohm, about what a Touch takes, and
    // NH15-2300 (NiMH) at 230 mA, the least they show.
    static int Level(int mv, bool nimh) {
        struct Point { int mv, level; };
        static const Point alkaline[] = { { 900, 0 }, { 1000, 7 }, { 1100, 17 }, { 1200, 28 }, { 1300, 61 }, { 1400, 88 }, { 1500, 100 } },
            rechargeable[] = { { 900, 0 }, { 1080, 1 }, { 1150, 5 }, { 1190, 10 }, { 1240, 25 }, { 1262, 40 }, { 1285, 80 }, { 1310, 90 }, { 1350, 97 }, { 1400, 100 } };
        const Point* p = nimh ? rechargeable : alkaline;
        const int last = (nimh ? sizeof(rechargeable) : sizeof(alkaline)) / sizeof(Point) - 1;
        if (mv <= p[0].mv) return 0;
        for (int i = 1; i <= last; ++i)
            if (mv < p[i].mv) {
                const int wide = p[i].mv - p[i - 1].mv;
                return p[i - 1].level + ((mv - p[i - 1].mv) * (p[i].level - p[i - 1].level) + wide - 1) / wide;
            }
        return 100;
    }

    // Nearly empty from 10% down, until it is over 15% again.
    static bool Low(int level, bool was) { return level <= (was ? 15 : 10); }

private:
    ULONGLONG asked = 0, met = 0;
    double mean = 0;
    int tries = 0;         // while asleep
    bool rested = false;   // mv is from while it was asleep
};
