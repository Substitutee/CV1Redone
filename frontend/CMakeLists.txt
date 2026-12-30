cmake_minimum_required(VERSION 3.20)
project(CV1Redone CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(imgui STATIC
  third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_win32.cpp third_party/imgui/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui PUBLIC third_party/imgui third_party/imgui/backends)

add_executable(CV1Redone WIN32
  app.rc src/main.cpp src/ui.cpp
  src/drag_layer.cpp src/glass_config.cpp src/glass/glass.cpp src/glass/backdrop.cpp
  src/glass/screen_grab.cpp src/sensor_cam.cpp src/driver.cpp)
target_include_directories(CV1Redone PRIVATE src src/glass)
target_compile_definitions(CV1Redone PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(CV1Redone PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(CV1Redone PRIVATE imgui d3d11 dxgi d3dcompiler dxguid dwmapi magnification winmm windowscodecs ole32 cfgmgr32 advapi32 user32 gdi32)

# Recognises the headset and Touch for "Show tracking". Ends up in driver/redone.
set(TRACK ${CMAKE_SOURCE_DIR}/../driver/redone/src)
add_library(sensortrackingcheck SHARED ${TRACK}/sensortrackingcheck.cpp ${TRACK}/lights.cpp ${TRACK}/room.cpp)
target_compile_definitions(sensortrackingcheck PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(sensortrackingcheck PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(sensortrackingcheck PRIVATE cfgmgr32 hid user32 windowscodecs ole32)

# Knows what is connected and what is wrong with it. Ends up in driver/redone.
add_library(cv1 SHARED ${TRACK}/cv1.cpp ${TRACK}/steamvr.cpp ${TRACK}/usbdriver.cpp ${TRACK}/headset.cpp ${TRACK}/sound.cpp ${TRACK}/tether.cpp ${TRACK}/video.cpp ${TRACK}/pair.cpp ${TRACK}/touch.cpp ${TRACK}/steamcard.cpp ${TRACK}/driver_steamvr.cpp
  ${TRACK}/tracker.cpp ${TRACK}/sensortrackingcheck.cpp ${TRACK}/lights.cpp)
target_compile_definitions(cv1 PRIVATE CV1_BUILD UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(cv1 PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(cv1 PRIVATE cfgmgr32 hid user32 gdi32 shell32 ole32 windowscodecs)

set_property(TARGET imgui CV1Redone sensortrackingcheck cv1 PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
