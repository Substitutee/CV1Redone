// driver.h - driver/redone/cv1.dll, which knows what is connected and what is wrong with it.
// Without the file every call does nothing and Read() returns false.
#pragma once
#include "../../driver/redone/src/cv1.h"
#include <string>

namespace Driver {
void Start();
void Stop();
void Watch(bool on);
bool Read(Cv1Status& status);
void Failed(const std::string& serial, int where, unsigned long windows_error);
void Pictures(const std::string& serial, int expected, int complete, int skipped, int cut_off, int damaged);
// The SteamVR driver, which is the same DLL.
void Headset(Cv1Headset& headset);
void GetSettings(Cv1Settings& settings);
void SetSettings(const Cv1Settings& settings);
void TurnOff(int touch);   // 0 left, 1 right
void ReceiverOff(unsigned chip, int touch);
void Receiver(Cv1Receiver& out, bool pair = false);
void Pair(bool on);
void Pairing(Cv1Pairing& pairing);
const char* Install(bool on);   // nullptr = done, else why not
void UninstallMeta();           // opens its own uninstaller
void UsbDriver(bool on);        // Windows asks first; how it went is in Cv1Headset
}
