CV1 REDONE FRONTEND
The app, and the SteamVR driver it installs.

Run:    CV1 Redone.exe in the main folder
Build:  Build.bat   (needs Visual Studio with C++)

Move it by dragging any empty part of the sidebar or top bar.
Insert hides it to the taskbar and brings it back. Close it from the taskbar or with Alt+F4.
Settings are saved to glass.cfg when it closes.

WHERE THINGS ARE
src/ui.cpp      layout, the Customize page, and the tab list (kTabs)
src/main.cpp    window, frame loop, SteamVR check
src/sensor_cam.*  finds the sensors and reads their camera through Meta's driver
src/driver.*        loads driver/redone/cv1.dll: what is connected and what is wrong
../driver/redone/src/cv1.*  that DLL, with Meta's error numbers, names and limits
../driver/redone/src/driver_steamvr.cpp  the same DLL as SteamVR sees it: the headset, its screens and lenses (lens.h)
../driver/redone/src/headset.*  keeps the headset and its screens on for SteamVR, wear sensor, settings file
../driver/redone/src/steamvr.*  installing the driver, and what the app shows about it
../driver/redone/steamvr/  the folder SteamVR loads; Build.bat puts the DLL there as driver_cv1.dll
src/device_icons.h  Touch pictures for the Status tab
../driver/redone/src/  sensortrackingcheck.dll: recognises the headset and Touch for "Show tracking"
src/drag_layer.*  draws the window while it is dragged, so the glass cannot trail behind
src/glass/      the glass renderer and its widgets

SWAPPING IN NEWER GLASS CODE
Replace the files in src/glass, then carry these changes over:
- sliding highlights, toggles and sliders use one follower (SidebarNav, SegmentedControl,
  SegmentedIcons, TabBar, Toggle, RowToggle, Slider)
- AnimDt (glass.cpp)
- Button: click highlight stays inside the rounded shape (widgets_core.inc)
- Dropdown: floating list, width, text when empty (widgets_input.inc)
- Icon::Sensor and DrawSensorShape, Icon::Headset and DrawHeadsetShape: our own icons (glass.h, widgets_core.inc)
- SetFlat / PS_Flat: the Simple look (glass.cpp, shaders.h)
- BeginPanel / EndPanel: equal space above and below the contents (widgets_input.inc)
- BeginOverlay / RenderOverlay: popups draw over the finished page (glass.cpp)
- screen_grab + CaptureBehind: glass shows what is behind the window, not itself (backdrop.cpp)
