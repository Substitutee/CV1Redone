// controller.h - a Touch as SteamVR sees it. Part of driver_steamvr.cpp. SteamVR uses its own description of the Touch, so
// games that know the Touch work with it.
// SteamVR's model of it is turned and shifted against the place its lights are measured from. Found by laying the lights on
// the model's ring, both hands by themselves with the same result.
constexpr double kHandTurn = 42 * 3.141592653589793 / 180;
constexpr V3 kHandShift{ 0.0070, -0.0034, 0.0514 };   // the left one; x is the other way round on the right one

// What SteamVR's menu does with the Oculus button of a Touch is less than on other controllers: nothing with the right one, and no
// recentering. So the driver has it use another setup, a copy of its own with the button on both doing what it does on an Index
// controller: press for the menu, hold for a second to recenter. A profile of our own would not do: SteamVR loads its own for the
// Touch first and then ignores any other with that controller type. This is what choosing a setup in its settings does.
constexpr const char* kSystemButtons = R"("/actions/quickrecenter": { "sources": [
  { "path": "/user/hand/left/input/system", "mode": "button", "parameters": { "long_press_delay": 1.0, "long_press_expiry": 3.0 },
    "inputs": { "long": { "output": "/actions/quickrecenter/in/Recenter" } } },
  { "path": "/user/hand/right/input/system", "mode": "button", "parameters": { "long_press_delay": 1.0, "long_press_expiry": 3.0 },
    "inputs": { "long": { "output": "/actions/quickrecenter/in/Recenter" } } } ] },
"/actions/system": { "chords": [
  { "output": "/actions/system/in/TakeScreenshot", "inputs": [ ["/user/hand/left/input/system", "held"], ["/user/hand/left/input/trigger", "click"] ] },
  { "output": "/actions/system/in/TakeScreenshot", "inputs": [ ["/user/hand/right/input/system", "held"], ["/user/hand/right/input/trigger", "click"] ] } ],
 "sources": [
  { "path": "/user/hand/left/input/trigger", "mode": "button", "parameters": { "haptic_amplitude": "0" }, "inputs": {} },
  { "path": "/user/hand/right/input/trigger", "mode": "button", "parameters": { "haptic_amplitude": "0" }, "inputs": {} },
  { "path": "/user/hand/left/input/system", "mode": "button", "inputs": { "click": { "output": "/actions/system/in/ToggleDashboard" },
    "double": { "output": "/actions/system/in/ToggleRoomView" }, "held": { "output": "/actions/system/in/SystemButtonChord" } } },
  { "path": "/user/hand/right/input/system", "mode": "button", "inputs": { "click": { "output": "/actions/system/in/ToggleDashboard" },
    "double": { "output": "/actions/system/in/ToggleRoomView" }, "held": { "output": "/actions/system/in/SystemButtonChord" } } } ] })";

// Puts that in place of "/actions/system": { ... }. False if that is not there.
bool SetSystemButtons(std::string& menu) {
    const std::string name = "\"/actions/system\"";
    const size_t from = menu.find(name);
    size_t at = from == std::string::npos ? from : menu.find_first_not_of(" \t\r\n:", from + name.size());
    if (at == std::string::npos || menu[at] != '{' || menu.find("/actions/quickrecenter") != std::string::npos) return false;
    int deep = 0;
    for (bool text = false; at < menu.size(); ++at) {
        const char c = menu[at];
        if (text && c == '\\') ++at;
        else if (c == '"') text = !text;
        else if (!text && c == '{') ++deep;
        else if (!text && c == '}' && --deep == 0) { menu.replace(from, at + 1 - from, kSystemButtons); return true; }
    }
    return false;
}

class MenuButtons {
public:
    void Use() {
        const std::wstring settings = SettingsPath(), folder = settings.substr(0, settings.find_last_of(L'\\') + 1) + L"resources\\input\\";
        const std::wstring file = folder + L"vrcompositor_bindings_touch.json";
        char path[1024]{};
        if (vr::VRResources()) vr::VRResources()->GetResourceFullPath("{oculus}/input/vrcompositor_bindings_touch.json", nullptr, path, sizeof(path));
        std::ifstream from(std::filesystem::u8path(path), std::ios::binary);
        std::string menu((std::istreambuf_iterator<char>(from)), std::istreambuf_iterator<char>());
        if (!SetSystemButtons(menu)) { Log("cv1: SteamVR's Touch buttons are not as expected; the Oculus buttons stay as they are\n"); return; }
        CreateDirectoryW(folder.c_str(), nullptr);
        std::ofstream to(file.c_str(), std::ios::binary);
        to << menu;
        to.close();
        if (!to) { Log("cv1: could not write the setup of the Oculus buttons\n"); return; }
        const std::string url = Url(file), now = Chosen();
        if (!now.empty() && now != url && now.find("/driver/redone/steamvr/") == std::string::npos) { Log("cv1: SteamVR's menu has buttons of the user's own\n"); return; }
        vr::EVRSettingsError bad = vr::VRSettingsError_None;
        vr::VRSettings()->SetString(kApp, kChosen, url.c_str(), &bad);
        ours_ = bad == vr::VRSettingsError_None ? url : "";
        Log("cv1: the Oculus buttons %s\n", ours_.empty() ? "could not be set up" : "are set up");
    }
    // Without this driver SteamVR has its own again.
    void Leave() { if (!ours_.empty() && Chosen() == ours_) vr::VRSettings()->RemoveKeyInSection(kApp, kChosen); ours_.clear(); }

private:
    static constexpr const char* kApp = "openvr.component.vrcompositor";
    static constexpr const char* kChosen = "oculus_touch_250820_CurrentURL_steamvrinput";   // 250820 is SteamVR itself
    static std::string Chosen() {
        char now[2048]{};
        vr::EVRSettingsError bad = vr::VRSettingsError_None;
        vr::VRSettings()->GetString(kApp, kChosen, now, sizeof(now), &bad);
        return bad == vr::VRSettingsError_None ? now : "";
    }
    static std::string Url(const std::wstring& file) {
        std::string url = "file:///";
        for (const char c : std::filesystem::path(file).u8string()) {
            char code[4];
            if (c == '\\') url += '/';
            else if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || std::strchr("/:._-~", c)) url += c;
            else { snprintf(code, sizeof(code), "%%%02X", (unsigned char)c); url += code; }
        }
        return url;
    }
    std::string ours_;
};

class Controller final : public vr::ITrackedDeviceServerDriver {
public:
    Controller(TouchLink& link, int touch, const std::string& serial) : serial(serial), link_(link), touch_(touch) {}
    const std::string serial;

    vr::EVRInitError Activate(uint32_t id) override {
        vr::CVRPropertyHelpers* p = vr::VRProperties();
        c_ = p->TrackedDeviceToPropertyContainer(id);
        const bool left = touch_ % 2 == 0;
        p->SetStringProperty(c_, vr::Prop_ManufacturerName_String, "Oculus");
        p->SetStringProperty(c_, vr::Prop_ModelNumber_String, left ? "Oculus Rift CV1 (Left Controller)" : "Oculus Rift CV1 (Right Controller)");
        p->SetStringProperty(c_, vr::Prop_SerialNumber_String, serial.c_str());
        p->SetStringProperty(c_, vr::Prop_TrackingSystemName_String, "cv1");
        p->SetStringProperty(c_, vr::Prop_RenderModelName_String, left ? "oculus_cv1_controller_left" : "oculus_cv1_controller_right");
        p->SetStringProperty(c_, vr::Prop_InputProfilePath_String, "{oculus}/input/touch_profile.json");
        p->SetStringProperty(c_, vr::Prop_ControllerType_String, "oculus_touch");
        p->SetInt32Property(c_, vr::Prop_ControllerRoleHint_Int32, touch_ >= 2 ? vr::TrackedControllerRole_OptOut : left ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
        p->SetUint64Property(c_, vr::Prop_CurrentUniverseId_Uint64, g_universe);
        p->SetBoolProperty(c_, vr::Prop_DeviceIsWireless_Bool, true);
        p->SetBoolProperty(c_, vr::Prop_DeviceIsCharging_Bool, false);
        p->SetBoolProperty(c_, vr::Prop_DeviceProvidesBatteryStatus_Bool, false);   // until it is measured
        canPowerOff_ = touch_ < 2 || link_.now(touch_).canPowerOff;
        p->SetBoolProperty(c_, vr::Prop_DeviceCanPowerOff_Bool, canPowerOff_);
        p->SetBoolProperty(c_, vr::Prop_Identifiable_Bool, touch_ < 2);   // SteamVR's "Identify Controller": it vibrates
        auto button = [&](vr::VRInputComponentHandle_t& h, const char* name) { vr::VRDriverInput()->CreateBooleanComponent(c_, name, &h); };
        auto axis = [&](vr::VRInputComponentHandle_t& h, const char* name, bool both) {
            vr::VRDriverInput()->CreateScalarComponent(c_, name, &h, vr::VRScalarType_Absolute, both ? vr::VRScalarUnits_NormalizedTwoSided : vr::VRScalarUnits_NormalizedOneSided);
        };
        button(a_, left ? "/input/x/click" : "/input/a/click");
        button(on_a_, left ? "/input/x/touch" : "/input/a/touch");
        button(b_, left ? "/input/y/click" : "/input/b/click");
        button(on_b_, left ? "/input/y/touch" : "/input/b/touch");
        button(menu_, "/input/system/click");   // both open SteamVR's menu: there is no Oculus one.
        button(stick_, "/input/joystick/click");
        button(on_stick_, "/input/joystick/touch");
        button(on_trigger_, "/input/trigger/touch");
        button(on_rest_, "/input/thumbrest/touch");
        axis(x_, "/input/joystick/x", true);
        axis(y_, "/input/joystick/y", true);
        axis(trigger_, "/input/trigger/value", false);
        axis(grip_, "/input/grip/value", false);
        if (touch_ < 2) vr::VRDriverInput()->CreateHapticComponent(c_, "/output/haptic", &haptic_);
        used_ = GetTickCount64();
        id_ = id;
        return vr::VRInitError_None;
    }
    void Deactivate() override { id_ = vr::k_unTrackedDeviceIndexInvalid; }
    // SteamVR wants it off: somebody chose that in its menu, or it was not used for a while.
    void EnterStandby() override { Log("cv1: SteamVR says %s controller off\n", Side()); asked_ = true; }
    void* GetComponent(const char*) override { return nullptr; }
    void DebugRequest(const char*, char* answer, uint32_t size) override { if (size) *answer = 0; }
    vr::DriverPose_t GetPose() override {
        vr::DriverPose_t p{};
        p.qWorldFromDriverRotation.w = p.qDriverFromHeadRotation.w = p.qRotation.w = 1.0;
        p.deviceIsConnected = here_;
        p.result = vr::TrackingResult_Running_OutOfRange;
        Tracker::Where w;
        if(touch_<2 && NativeCV1::read(touch_+1,w)){
            if(!here_ || !w.known)return p;
            p.qRotation={w.q.w,w.q.x,w.q.y,w.q.z};
            auto put=[](double (&a)[3],V3 v){a[0]=v.x;a[1]=v.y;a[2]=v.z;};
            put(p.vecPosition,w.at);put(p.vecVelocity,w.going);put(p.vecAngularVelocity,w.turning);
            p.poseIsValid=true;p.result=vr::TrackingResult_Running_OK;
            return p;
        }
        w=link_.where(touch_);
        if (!here_ || !w.known) return p;
        const Quat back = Around({ kHandTurn, 0, 0 }), q = w.q * back;
        const V3 off = Turned(back, V3{ touch_ % 2 ? kHandShift.x : -kHandShift.x, -kHandShift.y, -kHandShift.z });   // to the model's middle
        const V3 at = w.at + Turned(w.q, off), going = w.going + Turned(w.q, Cross(w.turning, off)), turning = Turned({ back.w, -back.x, 0, 0 }, w.turning);
        auto put = [](double (&to)[3], V3 v) { to[0] = v.x; to[1] = v.y; to[2] = v.z; };
        p.qRotation = { q.w, q.x, q.y, q.z };
        put(p.vecPosition, at); put(p.vecVelocity, going); put(p.vecAngularVelocity, turning);
        // As it is: nothing smoothed, and no time offset, which SteamVR would push it further ahead by.
        p.poseIsValid = true;
        p.result = vr::TrackingResult_Running_OK;
        return p;
    }

    // Something was pressed or let go, or this one was just added. From the link's thread and SteamVR's.
    void Press() {
        if (id_ == vr::k_unTrackedDeviceIndexInvalid) return;
        const std::lock_guard<std::mutex> hold(lock_);
        const TouchInput in = link_.input(touch_);
        auto button = [](vr::VRInputComponentHandle_t h, bool was, bool now) { if (was != now) vr::VRDriverInput()->UpdateBooleanComponent(h, now, 0.0); };
        auto axis = [](vr::VRInputComponentHandle_t h, float was, float now) { if (was != now) vr::VRDriverInput()->UpdateScalarComponent(h, now, 0.0); };
        button(a_, was_.a, in.a); button(b_, was_.b, in.b); button(menu_, was_.menu, in.menu); button(stick_, was_.stick, in.stick);
        button(on_a_, was_.on_a, in.on_a); button(on_b_, was_.on_b, in.on_b); button(on_stick_, was_.on_stick, in.on_stick);
        button(on_trigger_, was_.on_trigger, in.on_trigger); button(on_rest_, was_.on_rest, in.on_rest);
        axis(trigger_, was_.trigger, in.trigger); axis(grip_, was_.grip, in.grip);
        axis(x_, was_.x, in.x); axis(y_, was_.y, in.y);
        was_ = in;
        used_ = GetTickCount64();
    }

    // From the link's thread, with every other message of it.
    void Moved() {
        const uint32_t id = id_;
        if (id == vr::k_unTrackedDeviceIndexInvalid || !here_) return;
        const vr::DriverPose_t p = GetPose();
        if (p.poseIsValid || valid_) vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id, p, sizeof(p));
        valid_ = p.poseIsValid;
    }

    // True if it was for this one.
    bool Vibrate(const vr::VREvent_HapticVibration_t& v) {
        if (id_ == vr::k_unTrackedDeviceIndexInvalid || v.componentHandle != haptic_) return false;
        if (here_) link_.Vibrate(touch_, v.fDurationSeconds, v.fFrequency, v.fAmplitude);
        return true;
    }

    // now: how this one is doing; nothing if another Touch took its place.
    void Frame(const TouchNow& now, bool nimh, float timeout) {
        if (id_ == vr::k_unTrackedDeviceIndexInvalid) return;
        const ULONGLONG t = GetTickCount64();
        const bool here = now.state == CV1_TOUCH_AWAKE || now.state == CV1_TOUCH_ENDING;
        if (touch_ >= 2 && now.canPowerOff != canPowerOff_) {
            canPowerOff_ = now.canPowerOff;
            vr::VRProperties()->SetBoolProperty(c_, vr::Prop_DeviceCanPowerOff_Bool, canPowerOff_);
        }
        if (here != here_ || t - posed_ > 1000) {
            if (here != here_) { Log("cv1: %s controller %s\n", Side(), here ? "on" : now.state == CV1_TOUCH_ASLEEP ? "asleep" : "off"); if (here) { used_ = t; asked_ = false; } }
            here_ = here;
            posed_ = t;
            vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id_, GetPose(), sizeof(vr::DriverPose_t));
        }
        if (now.mv) {   // our own percentage: the one a Touch works out itself stays at 100 far too long
            const int level = TouchBattery::Level(now.mv, nimh);
            if (level != level_) {
                if (level_ < 0) vr::VRProperties()->SetBoolProperty(c_, vr::Prop_DeviceProvidesBatteryStatus_Bool, true);
                vr::VRProperties()->SetFloatProperty(c_, vr::Prop_DeviceBatteryPercentage_Float, level / 100.0f);
                level_ = level;
            }
        }
        if (!asked_) return;
        // Without the sensors SteamVR cannot see that it moves, so to SteamVR one that is held without pressing anything is not
        // in use. That one is turned off once it is put down.
        const bool unused = timeout > 0 && t - used_ >= timeout * 900.0f;
        if (unused) waits_ = true;
        else if (waits_) { waits_ = asked_ = false; return; }   // used again before that
        if (waits_ && t - now.moved < 5000) return;
        waits_ = asked_ = false;
        if (here) { Log("cv1: turning the %s controller off\n", Side()); link_.TurnOff(touch_); }
    }

private:
    const char* Side() const { return touch_ % 2 ? "right" : "left"; }
    TouchLink& link_;
    const int touch_;
    std::mutex lock_;
    TouchInput was_;
    std::atomic<ULONGLONG> used_{ 0 };
    std::atomic<bool> asked_{ false }, here_{ false };
    std::atomic<bool> valid_{ false };
    bool canPowerOff_ = false;
    bool waits_ = false;
    ULONGLONG posed_ = 0;
    int level_ = -1;
    vr::PropertyContainerHandle_t c_ = vr::k_ulInvalidPropertyContainer;
    std::atomic<uint32_t> id_{ vr::k_unTrackedDeviceIndexInvalid };
    vr::VRInputComponentHandle_t a_ = 0, b_ = 0, menu_ = 0, stick_ = 0, on_a_ = 0, on_b_ = 0, on_stick_ = 0, on_trigger_ = 0, on_rest_ = 0,
        x_ = 0, y_ = 0, trigger_ = 0, grip_ = 0, haptic_ = 0;
};
