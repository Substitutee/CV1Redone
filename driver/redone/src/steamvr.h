// steamvr.h - for the app: is our SteamVR driver installed, and putting it there.
#pragma once
void LookAtSteamVr();   // refreshes what Cv1ReadHeadset says about the installation

struct DriverTouch { int state = 0, mv = 0; char serial[32]{}; };
bool DriverTouches(DriverTouch (&touch)[2]);   // false if our driver is not running with a headset
bool DriverTurnOff(int touch);                 // the same

struct Cv1Headset;
void LookAtUsbDriver();                        // the same for the Windows driver of the sensors, see usbdriver.cpp
void ReadUsbDriver(Cv1Headset* out);
