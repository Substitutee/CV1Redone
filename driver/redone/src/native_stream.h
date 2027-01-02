#pragma once
#include <windows.h>
#include <cstdint>
namespace NativeCV1 {
struct Pose {
 ULONGLONG tick;
 double orientation[4], position[3], angular[3], velocity[3], offsetQ[4], offset[3];
};
struct Slot {
 volatile LONG busy;
 Pose latest;
 bool transfer(Pose& pose,bool write){
    if(InterlockedCompareExchange(&busy,1,0))return false;
    if(write) latest=pose; else pose=latest;
    InterlockedExchange(&busy,0);
    return true;
 }
};
struct Stream {
 volatile LONG stop,aligned;
 Slot samples[3];
};
}
