// cv1.h - which parts of the Rift CV1 are connected, and what is wrong with them.
// The error numbers, names and limits are those of Meta's Rift.dll, worked out from its code.
//
//   Cv1Start();                      starts looking, in the background
//   Cv1Watch(true)                   also listen to the headset, which keeps its sensors awake: needed to know about
//                                    the controllers, the motion sensor and the radio
//   Cv1Read(&status)                 how things are right now
//   Cv1Failed / Cv1Pictures          for the program that has a sensor open: what it notices there
//   Cv1Stop();
#pragma once

#ifdef CV1_BUILD
#define CV1_API extern "C" __declspec(dllexport)
#else
#define CV1_API extern "C"
#endif

enum { CV1_HEADSET, CV1_TOUCH_LEFT, CV1_TOUCH_RIGHT, CV1_SENSOR, CV1_FREETOUCH };
constexpr int kCv1Most = 16;

struct Cv1Device {
    int  kind;           // CV1_...
    char serial[32];     // COM port for FreeTouch, otherwise serial if known
};

struct Cv1Error {
    int code;
    const char* name;    // Meta's; code 0 is one of ours
    const char* text;    // in plain words
};

struct Cv1Problem {
    Cv1Device device;    // what it is about
    Cv1Error  error;
    char detail[64];     // numbers that go with it, or empty
    char brief[40];      // short enough to stand next to the device, or empty
    bool serious;        // an error. false: a warning, it works but not as it should
};

enum { CV1_TOUCH_OFF, CV1_TOUCH_AWAKE, CV1_TOUCH_ASLEEP, CV1_TOUCH_ENDING };   // the last: told to turn off, not asleep yet
struct Cv1Touch {
    int  side;           // 0 left, 1 right
    char serial[32];     // "?" while that is not known
    bool current;        // the one touch_state and battery are about; the others of that hand are off
};
constexpr int kCv1MostTouches = 64;
struct Cv1Status {
    int devices, problems;
    Cv1Device  device[kCv1Most];     // only what is connected
    Cv1Problem problem[kCv1Most];
    int touches;
    Cv1Touch touch[kCv1MostTouches]; // all that belong to the headset, connected or not. left ones first
    int touch_state[2];              // CV1_TOUCH_...
    int battery[2];                  // measured, in mV; 0 while off, or not known yet
    int battery_level[2];            // how full that is for the kind of battery in the settings, 0 to 100
    bool battery_low[2];             // nearly empty
    bool radio_off;                  // the headset cannot hear them
};

// Where a sensor failed.
enum { CV1_FINE, CV1_OPEN, CV1_REQUEST, CV1_ANSWER, CV1_NO_PICTURE };

CV1_API void Cv1Start();
CV1_API void Cv1Stop();
CV1_API void Cv1Watch(bool on);
CV1_API void Cv1Read(Cv1Status* status);
CV1_API void Cv1Failed(const char* serial, int where, unsigned long windows_error);   // CV1_FINE: it works, or was closed
// Pictures of the last 5 seconds or so. expected 0: do not judge how many came.
CV1_API void Cv1Pictures(const char* serial, int expected, int complete, int skipped, int cut_off, int damaged);
CV1_API int  Cv1Errors(const Cv1Error** list);   // the whole table, returns how many

CV1_API void Cv1TurnOff(int touch);   // 0 left, 1 right. Takes a minute; a button turns it on again

// ---- Pairing ------------------------------------------------------------------------------------------------
// Cv1Pair(true) puts the headset in its pairing mode, for which it restarts, and pairs every Touch that asks for it.
// It ends by itself, or with Cv1Pair(false). Not while SteamVR has the headset.

enum { CV1_PAIR_OFF, CV1_PAIR_STARTING, CV1_PAIR_WAITING, CV1_PAIR_SAVING, CV1_PAIR_ENDING, CV1_PAIR_FAILED };
struct Cv1Pairing {
    int  state;          // CV1_PAIR_...
    bool left, right;    // paired since it was started
    char note[64];       // why it failed
};
CV1_API void Cv1Pair(bool on);

// FreeTouch has an independent pairing window. Its receiver is shared by the app and SteamVR.
constexpr bool kFreeTouchEnabled = false; // Rebuild the app and driver together to re-enable.
constexpr int kReceiverSlots = 4;
constexpr int kTrackedTouches = 2 + (kFreeTouchEnabled ? kReceiverSlots * 2 : 0); // headset, then one left/right choice per slot
struct Cv1Receiver {
    char port[32], note[96];
    unsigned chip;
    bool ready, pairing;
    unsigned char side[kReceiverSlots]; // 2 left, 3 right, 0 unknown
    bool live[kReceiverSlots];
    char serial[kReceiverSlots][15];
    bool turningOff; // in the alignment gap before mv
    int mv[kReceiverSlots];  // zero until the controller answers

    // Stock FreeTouch sleep broadcasts to both hands, including reserved slots.
    bool CanTurnOff(int slot) const {
        if (!ready || pairing || slot < 0 || slot >= kReceiverSlots || !live[slot] || side[slot] < 2) return false;
        for (int i = 0; i < kReceiverSlots; ++i) if (i != slot && side[i]) return false;
        return true;
    }
};
CV1_API void Cv1FreeTouchOff(unsigned chip, int touch);
CV1_API void Cv1FreeTouchV2(Cv1Receiver* out, bool pair);
CV1_API void Cv1ReadPairing(Cv1Pairing* pairing);

// ---- The SteamVR driver -------------------------------------------------------------------------------------
// The same DLL is also the driver: SteamVR loads a copy of it, steamvr/bin/win64/driver_cv1.dll.

constexpr float kMaxVibration = 200.0f;   // percent of the original Touch strength
constexpr float kIpdMin = 58.0f, kIpdMax = 72.0f;   // mm, as far as the CV1's slider goes

struct Cv1Settings {
    bool  three_dof = false;     // follow only how the head turns, without the sensors
    bool  auto_ipd = true;       // the eye distance follows the slider on the headset
    bool  always_worn = false;   // report a connected headset as worn to SteamVR
    float ipd = 63.5f;           // mm, used while that is off
    bool  battery_percent = false;   // show how full the batteries are, not their voltage
    bool  battery_nimh = false;  // the Touches have rechargeable batteries (NiMH, 1.2 V)
    float vibration = 100;       // strength in SteamVR, 0 to 200 percent, 100 matches Meta
};

struct Cv1Headset {
    bool steamvr;                // SteamVR is installed on this PC
    bool installed;              // our driver is registered with it
    bool running;                // the driver is running right now; the rest is only known then
    bool connected, worn;
    bool no_picture;       // while running: HDMI is out
    bool in_steamvr;             // SteamVR has our driver loaded and is using it
    bool loose;                  // its cable came out at the headset; known without the driver too
    int  proximity;              // what the wear sensor says
    bool usb_driver;             // the sensors' Windows driver is there
    bool usb_busy, usb_restart, usb_missing;   // being put in or taken out; Windows wants a restart to finish; our copy of it is gone
    bool meta_app;               // Meta's own app is installed
    unsigned long usb_error;     // why that did not work, Windows' number, or 0
    float slider;                // eye distance the headset reports for its slider, in mm; 0 if it has not said
};

CV1_API void Cv1ReadHeadset(Cv1Headset* headset);
CV1_API void Cv1GetSettings(Cv1Settings* settings);
CV1_API void Cv1SetSettings(const Cv1Settings* settings);   // a running driver follows within a moment
CV1_API const char* Cv1Install(bool on);                    // registers or removes the driver; nullptr = done, else why not
CV1_API void Cv1UninstallMeta();                            // opens the uninstaller of Meta's app, which asks for itself. It takes the sensors' driver along
CV1_API void Cv1UsbDriver(bool on);                         // puts the sensors' Windows driver in or takes it out; Windows asks first. See Cv1Headset
