// steamcard.h - has SteamVR's window show its own "Tether Disconnected at Headset" card.
#pragma once
#include <windows.h>

// SteamVR only shows it by itself for the Index, and has no way for a driver to ask. Its window is made with Qt though, where
// functions can be called by name. So this goes into that window for a moment and calls the one SteamVR uses.
enum class SteamCard { Done, NoWindow, Failed };   // Failed: not possible in this SteamVR
SteamCard ShowSteamCard(bool on);
HWND StatusWindow();
