// pair.h - pairing a Touch with the headset. Only one part of this DLL may use the headset at a time: whoever does holds
// HeadsetUse(). The steps are those of Meta's Rift.dll.
#pragma once
#include "cv1.h"
#include <windows.h>
#include <mutex>
#include <string>

std::mutex& HeadsetUse();
bool PairingBusy();                    // wants the headset, or has it
void TouchPaired(int touch);           // in cv1.cpp: 0 left, 1 right
int TouchVoltage(HANDLE radio, int touch, bool patient);   // of its battery, in mV; 0 if it does not answer
std::string TouchSerial(HANDLE radio, int touch);   // asks a Touch that is awake; empty if it does not answer
bool TouchTell(HANDLE radio, int touch, BYTE what, DWORD value, bool patient);   // see power.h
bool TouchVibrate(HANDLE radio, int touch, DWORD frequency, DWORD strength);   // see vibration.h
bool TouchMemory(HANDLE radio, int touch, int at, int count, char* out);   // up to 20 bytes of what it has stored
void PairingLog(const std::wstring& file);          // where to write how it went
void StopPairing();                    // when the program closes
bool LeavePairingMode(HANDLE head);    // true if the headset had been left in it; it restarts
