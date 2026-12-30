// sensortrackingcheck.h - finds the CV1 headset and Touch controllers in a sensor picture.
// Only for showing what a sensor recognises; it is not a full tracking system.
//
//   Stc* t = StcOpen();                 switches the headset's tracking lights on
//   StcRadio(t, id)                     true once the headset gave its radio id: a sensor given that id
//                                       takes each picture exactly when the lights flash
//   StcLens(t, bytes)                   the 128 bytes of lens calibration stored in the sensor
//   n = StcLook(t, picture, found)      every picture, in order
//   StcClose(t);                        puts the lights back as they were
#pragma once

#ifdef STC_BUILD
#define STC_API extern "C" __declspec(dllexport)
#else
#define STC_API extern "C"
#endif

struct Stc;
enum { STC_HEADSET = 0, STC_TOUCH_LEFT = 1, STC_TOUCH_RIGHT = 2, STC_KINDS = 3 };

struct StcFound {
    int   kind;                      // STC_...
    float sure;                      // 0 to 1
    float left, top, right, bottom;  // around the whole thing, in picture pixels
    int   lights;                    // how many of its lights were recognised
    float meters;                    // distance from the sensor
};

STC_API Stc* StcOpen();
STC_API void StcClose(Stc*);
STC_API bool StcRadio(Stc*, unsigned char id[5]);
STC_API bool StcRecovery(Stc*);   // the headset is in its recovery mode and needs to be plugged in again
STC_API void StcLens(Stc*, const unsigned char* calibration);                       // 128 bytes
STC_API int  StcLook(Stc*, const unsigned char* gray, StcFound found[STC_KINDS]);   // 1280x960, returns how many

// ---- Working out where the sensors are (room.cpp) ----
// StcRoomStart(file) switches on every sensor that is plugged in and watches the headset with all of them. Once that
// says where each one is, it is saved to the file, and nothing before that. Then it goes on, and saves better ones as the
// headset gets to other places, until there are enough or no new ones come. StcRoomStop ends it, and what is saved stays; always wait for it before the program ends.
enum { ROOM_OFF, ROOM_STARTING, ROOM_LOOKING, ROOM_SAVED, ROOM_FAILED, ROOM_ENDING };   // the last: stopped, but still letting go of the sensors
constexpr int kRoomSensors = 8;
struct RoomState {
    int state;                       // ROOM_...
    int have, need;                  // flashes seen together, for the two sensors that lack the most
    bool solved;                     // there is a first answer: now it gets more exact
    int places, places_need;         // different places the headset was held in
    int sensors;
    struct { char serial[32]; bool on, sees; } sensor[kRoomSensors];   // on: it sends pictures. sees: the headset, right now
    char note[160];                  // what is in the way, or empty
    double miss;                     // once saved: how exactly it fits, in pixels
    bool kept;                       // once saved: the room is still where it was before
    bool older;                      // once saved: an earlier, more exact save was left in use, as nothing seems to have moved
    bool exact;                      // once saved: from enough places, and worked out twice it came to the same
    float within;                    // how far apart those two were, in metres. 0: not known yet
    float apart;                     // once saved: metres between the two that are farthest from each other, 0 with one
};
STC_API void StcRoomStart(const wchar_t* file);
STC_API void StcRoomStop(bool wait);
STC_API void StcRoomRead(RoomState*);
