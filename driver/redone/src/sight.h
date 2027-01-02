// sight.h - what one sensor makes of one picture. Shared inside sensortrackingcheck.dll, not outside.
#pragma once
#include <optional>
#include "lights.h"
#include "sensortrackingcheck.h"

struct Sight {
    int dots = 0;
    bool phaseConfirmed = false;  // headset geometry and readable LED codes agree
    bool rear = false;           // the flexible strap is visible but cannot anchor room geometry
    Pose pose;                  // from the headset to the sensor's camera
    std::vector<Pair> pairs;    // which light is which dot
    double miss = 0;            // how far off they are, in pixels
    int step = -1;              // where in their ten-flash code the lights were
};
Stc* StcWith(const Model& headset, bool calibrating = false);   // does not talk to the headset itself; close it with StcClose
// True if the headset is in this picture. near_by: where it should be, if that is known; then the step can stay -1.
// Calibration can also report visibility before sync. Only use step >= 0 for shared flashes.
bool StcSight(Stc*, const unsigned char* gray, Sight& out, const Pose* near_by = nullptr, int calibrationStep = -1);
Lens StcLensOf(const Stc*);

// A controller in the picture StcSight looked at last. Its lights do not blink, but its motion sensor knows which way is up.
struct HandGuess {
    Pose lights;                // from the controller's lights to the sensor's camera, as far as it is known
    double unseen = 1e9;        // seconds since a sensor saw it. Over 1e8: the place is not known at all
    double around = 3.2;        // radians: how far off it may be turned around "up"
    double stray = 0.01;        // metres: how far off its place may be
    bool afresh = false;        // what was known may be wrong: only a very good fit counts
    double lean = 0.09;         // radians: how far off "up" may be
    V3 up;                      // "up" as the camera sees it
    V3 spot;                    // where it was seen last, and how far it may have gone since, in metres: looked at first. 0: not known
    double gone = 0;
};
struct HandSight { Pose pose; std::vector<Pair> pairs; std::vector<int> dots; double miss = 0; int expected = 0; };
// Near the guess, which way it is turned being known. taken: from StcFree, minus what the other hand has.
std::vector<char> StcFree(Stc*);
std::vector<P2> StcCenters(const Stc*);
bool StcHandNear(Stc*, const Model& hand, const HandGuess& guess, const std::vector<char>& taken, HandSight& out, bool confirm = false);
// Anywhere, for at most this long. It goes on where it stopped with the next picture.
bool StcHandSearch(Stc*, const Model& hand, const HandGuess& guess, const std::vector<char>& taken, double seconds, HandSight& out);
void StcHandIs(Stc*, const std::vector<int>& dots);   // these dots were one

// Depth along a ray from another sensor, using only unclaimed dots.
// The optional high-support peak for slow motion is independent of the
// return value, which indicates whether the moving estimate is available.
bool StcHandRange(Stc*, const Model& hand, const Pose& pose, V3 axis,
                  const std::vector<char>& taken, double& delta, std::optional<double>* strong = nullptr);
