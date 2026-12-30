// video.h - does the graphics card see the headset's screen, that is, is HDMI plugged in?
#pragma once

// 1 yes, 0 no, -1 cannot tell. The headset only answers while its video link is on. NVIDIA hides VR headsets from Windows,
// so its own driver is asked; on other cards the answer is always -1.
int SeesHeadsetScreen();
