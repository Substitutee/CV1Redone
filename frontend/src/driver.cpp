#include "driver.h"
#include <windows.h>

namespace {
decltype(&Cv1Start)    g_start = nullptr;
decltype(&Cv1Stop)     g_stop = nullptr;
decltype(&Cv1Watch)    g_watch = nullptr;
decltype(&Cv1Read)     g_read = nullptr;
decltype(&Cv1Failed)   g_failed = nullptr;
decltype(&Cv1Pictures) g_pictures = nullptr;
decltype(&Cv1ReadHeadset) g_headset = nullptr;
decltype(&Cv1GetSettings) g_getSettings = nullptr;
decltype(&Cv1SetSettings) g_setSettings = nullptr;
decltype(&Cv1Install)  g_install = nullptr;
decltype(&Cv1UsbDriver) g_usb = nullptr;
decltype(&Cv1UninstallMeta) g_meta = nullptr;
decltype(&Cv1FreeTouchOff) g_receiverOff = nullptr;
decltype(&Cv1FreeTouchV2) g_receiver = nullptr;
decltype(&Cv1Pair)     g_pair = nullptr;
decltype(&Cv1TurnOff)  g_turnOff = nullptr;
decltype(&Cv1ReadPairing) g_pairing = nullptr;
bool g_ready = false;
}

void Driver::Start() {
    wchar_t path[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH, L"driver\\redone\\cv1.dll");
    const HMODULE dll = LoadLibraryW(path);   // stays loaded until the app closes
    if (!dll) return;
    auto get = [&](auto& f, const char* name) {
        f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
        return f != nullptr;
    };
    get(g_receiverOff, "Cv1FreeTouchOff");
    get(g_receiver, "Cv1FreeTouchV2");
    g_ready = get(g_start, "Cv1Start") & get(g_stop, "Cv1Stop") & get(g_watch, "Cv1Watch") & get(g_read, "Cv1Read") &
              get(g_failed, "Cv1Failed") & get(g_pictures, "Cv1Pictures") & get(g_headset, "Cv1ReadHeadset") &
              get(g_getSettings, "Cv1GetSettings") & get(g_setSettings, "Cv1SetSettings") & get(g_install, "Cv1Install") & get(g_usb, "Cv1UsbDriver") & get(g_meta, "Cv1UninstallMeta") &
              get(g_turnOff, "Cv1TurnOff") & get(g_pair, "Cv1Pair") & get(g_pairing, "Cv1ReadPairing");
    if (g_ready) g_start();
}
void Driver::Stop() { if (g_ready) g_stop(); g_ready = false; }
void Driver::Watch(bool on) { if (g_ready) g_watch(on); }
bool Driver::Read(Cv1Status& status) { if (g_ready) g_read(&status); return g_ready; }
void Driver::Failed(const std::string& serial, int where, unsigned long error) { if (g_ready) g_failed(serial.c_str(), where, error); }
void Driver::Pictures(const std::string& serial, int expected, int complete, int skipped, int cut_off, int damaged) {
    if (g_ready) g_pictures(serial.c_str(), expected, complete, skipped, cut_off, damaged);
}
void Driver::Headset(Cv1Headset& headset) { if (g_ready) g_headset(&headset); }
void Driver::GetSettings(Cv1Settings& settings) { if (g_ready) g_getSettings(&settings); }
void Driver::SetSettings(const Cv1Settings& settings) { if (g_ready) g_setSettings(&settings); }
void Driver::TurnOff(int touch) { if (g_ready) g_turnOff(touch); }
void Driver::ReceiverOff(unsigned chip, int touch) { if (g_ready && g_receiverOff) g_receiverOff(chip, touch); }
void Driver::Receiver(Cv1Receiver& out, bool pair) { if (g_ready && g_receiver) g_receiver(&out, pair); }
void Driver::Pair(bool on) { if (g_ready) g_pair(on); }
void Driver::Pairing(Cv1Pairing& pairing) { if (g_ready) g_pairing(&pairing); }
const char* Driver::Install(bool on) { return g_ready ? g_install(on) : "cv1.dll is missing."; }
void Driver::UninstallMeta() { if (g_ready) g_meta(); }
void Driver::UsbDriver(bool on) { if (g_ready) g_usb(on); }
