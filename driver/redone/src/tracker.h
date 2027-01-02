// tracker.h - where the headset and the controllers are in the room: every sensor's pictures and their motion sensors put together.
// The sensors' own places come from the calibration (sensors.txt). Any number of them; more only see it more often.
#pragma once
#include "imu.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct Light;
struct TouchBody;
// Is there while the driver has the sensors: the app leaves them alone then.
constexpr const wchar_t* kSensorsTaken = L"Local\\CV1RedoneSensors";

class Tracker {
public:
    // known: a sensor has seen it, and it was followed from there. The place is that of the eyes.
    struct Where { bool known = false, frozen = false; V3 at, going, turning; Quat q; double unseen = 0; };

    Tracker();
    ~Tracker();
    std::function<void(const char*)> log;   // set it before Start

    static bool Possible(const std::wstring& file);   // a sensor is plugged in whose place is known
    void Start(const std::wstring& file);             // takes the sensors
    void Stop();                                      // gives them back
    bool on() const;

    // The headset's lights are on and blinking. Its lights, the number of its radio, and the motion sensor's calibration.
    void Begin(const std::vector<Light>& lights, const unsigned char radio[5], const ImuCalibration& factory);
    void End();                                       // the headset is gone
    void Report(const uint8_t* report, const Turning& turning);   // every report 0x0B, right as it comes in
    Where now() const;
    // The controllers, 0 left and 1 right. HandHere once its factory data is known, HandGone when it is off or asleep.
    void HandHere(int hand, const TouchBody& body);
    void HandGone(int hand);
    void InvalidateTouchPoses();
    void HandSays(int hand, const uint8_t* message);      // every new message of 28 bytes, right as it comes in
    static constexpr double kTouchLate = 0.00375;          // seconds: how much later than the headset's their motion comes in
    Where hand(int hand) const;                           // the place is that of the middle its lights are measured from
    // The sensors whose place is known. on: it sends pictures. As SteamVR has it, they look along their -z.
    struct Eye { std::string serial; V3 at; Quat q; bool on = false; };
    std::vector<Eye> sensors() const;
private:
    struct Inside;
    std::unique_ptr<Inside> in_;
};
