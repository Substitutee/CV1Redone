// ui.h - state shared between the window (main.cpp) and the interface (ui.cpp).
#pragma once

#include "glass_config.h"
#include "sensor_cam.h"
#include "device_icons.h"
#include "driver.h"

#include <string>
#include <vector>

constexpr int kHeadsetTab = 1, kControllersTab = 2, kSensorsTab = 3, kCustomizeTab = 5;   // position in kTabs (ui.cpp)

struct AppState {
    GlassConfig glass;
    int  tab = kCustomizeTab;   // the page shown at start
    char search[64]{};
    DeviceIcon icons[DEVICE_ICONS];
    Cv1Status driver{};                // what is connected and what is wrong with it
    bool driver_loaded = false;        // cv1.dll is there
    Cv1Headset headset{};              // the SteamVR driver, and what it says about the headset
    Cv1Pairing pairing{};
    Cv1Settings headset_settings{};    // saved when changed
    bool install_waits = false;        // the driver was registered or removed while SteamVR runs: that counts once it restarts
    std::string install_note;          // why installing or removing the driver did not work, or empty
    std::vector<SensorInfo> sensors;   // plugged in right now
    std::wstring sensor;               // path of the one picked in the Sensors tab, empty = none
    void* camera_picture = nullptr;    // ID3D11ShaderResourceView, null while there is no picture
    bool show_tracking = false;        // the switch next to the sensor list
    std::vector<StcFound> found;       // what tracking recognises in the picture
    std::string track_note;            // why it cannot, or empty
    bool recalibrate = false;          // the button was pressed: start, or stop if it is running
    RoomState room{};                  // how that is going
    bool show_room = false;            // say so in the box instead of a picture
    std::string camera_note;           // shown in the box while there is no picture
    int  shown_sections = 0;
    std::string glass_status;
    bool steamvr_connected = false;
    bool drag_started = false;   // set for one frame when the user grabs an empty area
};

void RenderApp(AppState& app);

// Background colour of the simple look for a colour choice, in dark or light.
void SimpleBackground(int choice, bool light, float rgb[3]);
