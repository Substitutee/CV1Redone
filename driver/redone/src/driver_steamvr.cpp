// driver_steamvr.cpp - the part SteamVR talks to: tells it about the headset, its screens, its lenses and
// the controllers.
#include "headset.h"
#include "native_bridge.h"
#include "lens.h"
#include "tether.h"
#include "touch.h"
#include "battery.h"
#include <windows.h>
#pragma warning(push)
#pragma warning(disable : 4100)   // names it does not use
#include "openvr/openvr_driver.h"
#pragma warning(pop)
#include "room_video.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

namespace {
constexpr float kRefresh = 89.998f, kDimmest = 0.1f;
constexpr ULONGLONG kPictureBack = 8000;
constexpr double kEyes = 1.6;   // m above the floor
constexpr double kEarly = 400, kLate = 1500;   // ms
constexpr uint64_t kUniverse = 0x43563152;   // our own room, set up with SteamVR's Room Setup. With the sensors it is another one, + 1
uint64_t g_universe = kUniverse;

void Log(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    vr::VRDriverLog()->Log(text);
}

std::string RoomSource() {
    std::ifstream stream(std::filesystem::path(SettingsPath()).parent_path() / L"room-view.txt");
    std::string id;
    std::getline(stream, id);
    return id;
}

class Headset final : public vr::ITrackedDeviceServerDriver, public vr::IVRDisplayComponent {
public:
    Headset(HeadsetLink& link, float ipd, bool room) : link_(link), ipd_(ipd), room_(room), base_{ 0, room ? 0 : kEyes, 0 } {
        if (room) {
            const auto serial = RoomSource();
            if (!serial.empty()) video_ = std::make_unique<RoomVideo>(serial);
        }
    }

    vr::EVRInitError Activate(uint32_t id) override {
        id_ = id;
        vr::CVRPropertyHelpers* p = vr::VRProperties();
        const auto c = p->TrackedDeviceToPropertyContainer(id);
        p->SetStringProperty(c, vr::Prop_ManufacturerName_String, "Oculus");
        p->SetStringProperty(c, vr::Prop_ModelNumber_String, "Oculus Rift CV1");
        p->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "cv1");
        p->SetStringProperty(c, vr::Prop_RenderModelName_String, "generic_hmd");
        p->SetStringProperty(c, vr::Prop_InputProfilePath_String, "{oculus}/input/rift_profile.json");
        p->SetStringProperty(c, vr::Prop_ControllerType_String, "rift");
        p->SetUint64Property(c, vr::Prop_CurrentUniverseId_Uint64, g_universe);
        // By these two SteamVR finds the headset among the screens; Windows itself hides it.
        p->SetInt32Property(c, vr::Prop_EdidVendorID_Int32, 0xD23E);   // "OVR"
        p->SetInt32Property(c, vr::Prop_EdidProductID_Int32, 4);
        p->SetBoolProperty(c, vr::Prop_IsOnDesktop_Bool, false);
        p->SetFloatProperty(c, vr::Prop_DisplayFrequency_Float, kRefresh);
        p->SetFloatProperty(c, vr::Prop_SecondsFromVsyncToPhotons_Float, 1.0f / kRefresh);
        p->SetFloatProperty(c, vr::Prop_UserHeadToEyeDepthMeters_Float, 0.0f);
        p->SetFloatProperty(c, vr::Prop_UserIpdMeters_Float, ipd_ * 0.001f);
        // SteamVR shows the eye distance on a scale while it is being changed.
        p->SetFloatProperty(c, vr::Prop_IpdUIRangeMinMeters_Float, kIpdMin * 0.001f);
        p->SetFloatProperty(c, vr::Prop_IpdUIRangeMaxMeters_Float, kIpdMax * 0.001f);
        p->SetBoolProperty(c, vr::Prop_DisplayAllowNightMode_Bool, true);
        p->SetBoolProperty(c, vr::Prop_ContainsProximitySensor_Bool, true);
        // Gives SteamVR its brightness slider, like on the Index. 100% is all the screens can do.
        p->SetBoolProperty(c, vr::Prop_DisplaySupportsAnalogGain_Bool, true);
        p->SetFloatProperty(c, vr::Prop_DisplayMinAnalogGain_Float, kDimmest);
        p->SetFloatProperty(c, vr::Prop_DisplayMinUIAnalogGain_Float, kDimmest);
        p->SetFloatProperty(c, vr::Prop_DisplayMaxAnalogGain_Float, 1.0f);
        vr::VRDriverInput()->CreateBooleanComponent(c, "/proximity", &proximity_);
        if (video_) {
            video_->Properties(p, c);
            Log("cv1: Room View camera advertised\n");
        }
        GiveSound();
        PlaceEyes();
        Frame();
        return vr::VRInitError_None;
    }
    // SteamVR switches Windows' sound to these while it runs and back afterwards, as set in its audio settings.
    void GiveSound() {
        if (sound_given_ || id_ == vr::k_unTrackedDeviceIndexInvalid) return;
        const SoundIds ids = link_.sound();
        if (!ids.both()) return;
        const auto c = vr::VRProperties()->TrackedDeviceToPropertyContainer(id_);
        vr::VRProperties()->SetStringProperty(c, vr::Prop_Audio_DefaultPlaybackDeviceId_String, ids.headphones.c_str());
        vr::VRProperties()->SetStringProperty(c, vr::Prop_Audio_DefaultRecordingDeviceId_String, ids.mic.c_str());
        sound_given_ = true;
        Log("cv1: headphones and microphone found\n");
    }
    void Deactivate() override { if (video_) video_->StopVideoStream(); id_ = vr::k_unTrackedDeviceIndexInvalid; }
    // SteamVR decides when, from its own "Turn off displays after".
    void EnterStandby() override { Sleep(true, "device"); }
    void Sleep(bool on, const char* who) {
        Log("cv1: SteamVR says %s (%s)\n", on ? "sleep" : "wake", who);   // which of its ways it used
        if (on == asleep_) return;   // it says so in several ways
        asleep_ = on;
        idle_ = 0;
        Shine();
    }
    void SetBrightness(float slider) { slider_ = std::clamp(slider, kDimmest, 1.0f); }
    void SetTimeout(float seconds) { timeout_ = seconds; }
    void Idle(bool on) { idle_ = on ? GetTickCount64() : 0; Log("cv1: %s\n", on ? "nobody is using it" : "in use"); }
    void* GetComponent(const char* name) override {
        if (video_ && !std::strncmp(name, "IVRCameraComponent_", 19)) {
            Log("cv1: Room View requested %s\n", name);
            if (!std::strcmp(name, vr::IVRCameraComponent_Version)) return static_cast<vr::IVRCameraComponent*>(video_.get());
            if (!std::strcmp(name, "IVRCameraComponent_002")) return static_cast<RoomCamera002*>(video_.get());
        }
        return std::strcmp(name, vr::IVRDisplayComponent_Version) == 0 ? static_cast<vr::IVRDisplayComponent*>(this) : nullptr;
    }
    void DebugRequest(const char*, char* answer, uint32_t size) override { if (size) *answer = 0; }

    // Where the sensors see it. Without them it turns with the head, at the place it was last, or at standing height.
    vr::DriverPose_t GetPose() override {
        vr::DriverPose_t p{};
        p.qWorldFromDriverRotation.w = p.qDriverFromHeadRotation.w = p.qRotation.w = 1.0;
        const V3 neck{ 0, 0.075, -0.0805 };   // heads turn on one, so the eyes swing around a point below and behind them. Meta's measures
        auto put = [](double (&to)[3], V3 v) { to[0] = v.x; to[1] = v.y; to[2] = v.z; };
        const Facing f = link_.facing();
        Tracker::Where w;
        if(!NativeCV1::read(0,w))w=link_.where();
        const std::lock_guard<std::mutex> hold(front_lock_);
        put(p.vecPosition, base_);
        if (w.known) {
            p.qRotation = { w.q.w, w.q.x, w.q.y, w.q.z };
            put(p.vecPosition, w.at); put(p.vecVelocity, w.going); put(p.vecAngularVelocity, w.turning);
            if (f.known) {   // if the sensors stop, it goes on from here
                const Quat d = w.q * Quat{ f.q.w, -f.q.x, -f.q.y, -f.q.z };
                if (std::hypot(d.w, d.y) > 0.1) { front_ = Unit(Quat{ d.w, 0, d.y, 0 }); fronted_ = true; }
                base_ = w.at - (Turned(w.q, neck) - neck);
            }
        } else if (f.known) {
            // Straight ahead is where it pointed at the start.
            const V3 ahead = Turned(f.q, { 0, 0, -1 });
            if (!fronted_) { fronted_ = true; front_ = Around({ 0, std::hypot(ahead.x, ahead.z) > 0.2 ? std::atan2(ahead.x, -ahead.z) : 0, 0 }); }
            const Quat q = front_ * f.q;
            p.qRotation = { q.w, q.x, q.y, q.z };
            put(p.vecPosition, base_ + Turned(q, neck) - neck); put(p.vecVelocity, Turned(q, Cross(f.speed, neck)));
            // SteamVR turns the picture on by this much for the moment it is shown. It wants it as the headset sees it.
            put(p.vecAngularVelocity, f.speed);
        }
        p.result = link_.connected() ? vr::TrackingResult_Running_OK : vr::TrackingResult_Uninitialized;
        p.deviceIsConnected = p.poseIsValid = link_.connected();
        return p;
    }

    // From the link's thread, for every few samples of the motion sensor.
    void Moved() {
        const uint32_t id = id_;
        if (id == vr::k_unTrackedDeviceIndexInvalid) return;
        sent_ = GetTickCount64();
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id, GetPose(), sizeof(vr::DriverPose_t));
    }
    void SetIpd(float mm) {
        if (mm == 0 || std::fabs(mm - ipd_) < 0.01f || id_ == vr::k_unTrackedDeviceIndexInvalid) return;
        ipd_ = mm;
        vr::VRProperties()->SetFloatProperty(vr::VRProperties()->TrackedDeviceToPropertyContainer(id_), vr::Prop_UserIpdMeters_Float, mm * 0.001f);
        PlaceEyes();
        vr::VREvent_Data_t e{};
        e.ipd.ipdMeters = mm * 0.001f;
        vr::VRServerDriverHost()->VendorSpecificEvent(id_, vr::VREvent_IpdChanged, e, 0.0);
    }

    uint32_t id() const { return id_; }

    void Frame() {
        if (id_ == vr::k_unTrackedDeviceIndexInvalid) return;
        if (GetTickCount64() - sent_ > 50) vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id_, GetPose(), sizeof(vr::DriverPose_t));
        const int worn = link_.worn();
        if (worn && worn_ == 0) { idle_ = 0; if (asleep_) Sleep(false, "put on"); }
        if (worn != worn_) { vr::VRDriverInput()->UpdateBooleanComponent(proximity_, worn != 0, 0.0); Log("cv1: headset %s\n", worn ? "put on" : "taken off"); }
        worn_ = worn;
        Shine();
    }

    // ---- The screens ----
    void GetWindowBounds(int32_t* x, int32_t* y, uint32_t* w, uint32_t* h) override { *x = *y = 0; *w = Lens::kWidth; *h = Lens::kHeight; }
    bool IsDisplayOnDesktop() override { return false; }
    bool IsDisplayRealDisplay() override { return true; }
    void GetRecommendedRenderTargetSize(uint32_t* w, uint32_t* h) override { *w = 1350; *h = 1500; }
    void GetEyeOutputViewport(vr::EVREye eye, uint32_t* x, uint32_t* y, uint32_t* w, uint32_t* h) override {
        *w = Lens::kWidth / 2; *h = Lens::kHeight; *x = eye == vr::Eye_Right ? *w : 0; *y = 0;
    }
    void GetProjectionRaw(vr::EVREye eye, float* left, float* right, float* top, float* bottom) override {
        const bool r = eye == vr::Eye_Right;
        *left = -(r ? Lens::kInTan : Lens::kOutTan); *right = r ? Lens::kOutTan : Lens::kInTan;
        *top = -Lens::kDownTan; *bottom = Lens::kUpTan;   // SteamVR has these two the other way round
    }
    vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye eye, float u, float v) override {
        const Lens::Colors c = Lens::Look(eye == vr::Eye_Right, u, v);
        return { { c.red[0], c.red[1] }, { c.green[0], c.green[1] }, { c.blue[0], c.blue[1] } };
    }
    bool ComputeInverseDistortion(vr::HmdVector2_t*, vr::EVREye, uint32_t, float, float) override { return false; }   // SteamVR works it out

private:
    // SteamVR stops drawing when it goes to sleep, which would leave the last picture on the screens. So the picture goes
    // black just before that. Changing anything at the moment itself would wake SteamVR up again.
    bool AboutToSleep() const {
        if (!idle_ || timeout_ <= 0) return false;
        const double left = idle_ + timeout_ * 1000.0 - GetTickCount64();
        return left < kEarly && left > -kLate;   // it did not go to sleep after all: picture back
    }
    // The CV1 ignores the brightness it is sent, so SteamVR darkens the picture. At 0 the pixels of its OLED screens are off.
    void Shine() {
        const float want = asleep_ || AboutToSleep() ? 0.0f : slider_;
        if (want == shown_ || id_ == vr::k_unTrackedDeviceIndexInvalid) return;
        const auto c = vr::VRProperties()->TrackedDeviceToPropertyContainer(id_);
        vr::HmdVector3_t v{ { want, want, want } };
        bool good = true;
        for (auto eye : { vr::Prop_DisplayColorMultLeft_Vector3, vr::Prop_DisplayColorMultRight_Vector3 })
            good &= vr::VRProperties()->SetProperty(c, eye, &v, sizeof(v), vr::k_unHmdVector3PropertyTag) == vr::TrackedProp_Success;
        if (!good) Log("cv1: SteamVR did not take the brightness\n");
        else if (want == 0 || shown_ == 0) Log("cv1: screens %s\n", want == 0 ? "off" : "on");
        shown_ = want;
    }
    void PlaceEyes() {
        vr::HmdMatrix34_t left{}, right{};
        for (int i = 0; i < 3; ++i) left.m[i][i] = right.m[i][i] = 1.0f;
        right.m[0][3] = ipd_ * 0.0005f;
        left.m[0][3] = -right.m[0][3];
        vr::VRServerDriverHost()->SetDisplayEyeToHead(id_, left, right);
    }
    HeadsetLink& link_;
    float ipd_;
    const bool room_;          // the sensors say where it is
    bool fronted_ = false;
    V3 base_;                  // where it is while they do not
    Quat front_;
    std::mutex front_lock_;
    std::atomic<ULONGLONG> sent_{ 0 };
    int worn_ = -1;
    bool sound_given_ = false;
    float slider_ = 1.0f, shown_ = 1.0f;
    std::unique_ptr<RoomVideo> video_;
    bool asleep_ = false;
    ULONGLONG idle_ = 0;      // since when SteamVR sees nobody using it
    float timeout_ = 0;       // SteamVR's "Turn off displays after", in seconds
    std::atomic<uint32_t> id_{ vr::k_unTrackedDeviceIndexInvalid };
    vr::VRInputComponentHandle_t proximity_ = vr::k_ulInvalidInputComponentHandle;
};

#include "controller.h"
#include "camera.h"

class Provider final : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext* context) override {
        VR_INIT_SERVER_DRIVER_CONTEXT(context);
        const Cv1Settings s = LoadSettings();
        tether_.Start(link_.lost());   // stays on without a headset, to say why there is none
        link_.on_turn = [this] { if (Headset* h = live_) h->Moved(); };
        const bool room = !s.three_dof && Tracker::Possible(SensorsPath());
        Log("cv1: %s\n", s.three_dof ? "3 DOF is on, the sensors are not used" : room ? "using the sensors" : "no sensor whose place is known, so only turning is followed");
        link_.log() = [](const char* text) { Log("%s", text); };
        link_.AlwaysWorn(s.always_worn);
        link_.UseSensors(room);
        g_universe = kUniverse + room;
        link_.Start();
        for (int i = 0; i < 80 && !link_.ready() && (link_.connected() || i < (link_.trouble() == Trouble::NotPlugged ? 10 : 50)); ++i) Sleep(100);
        for (int i = 0; i < 15 && link_.ready() && !link_.sound().both(); ++i) Sleep(100);   // best known from the start
        if (!link_.ready()) {   // SteamVR has a message of its own for each of these
            const Trouble why = link_.trouble();
            Log("cv1: %s\n", why == Trouble::NotPlugged ? "the headset is not plugged in." : why == Trouble::InUse ? "another program is using the headset."
                : why == Trouble::Recovery ? "the headset is stuck in recovery mode. Unplug it and plug it in again." : "the headset does not answer over USB.");
            Cleanup();
            return why == Trouble::NotPlugged ? vr::VRInitError_Init_HmdNotFound : why == Trouble::InUse ? vr::VRInitError_Driver_HmdInUse
                : vr::VRInitError_VendorSpecific_HmdFound_CantOpenDevice;
        }
        serial_ = link_.serial();
        by_hand_ = s.auto_ipd ? 0 : s.ipd;
        const float mm = Ipd() ? Ipd() : kUsualIpd;
        Log("cv1: headset %s, eyes %.1f mm apart (%s)\n", serial_.c_str(), mm, by_hand_ ? "set by hand" : Ipd() ? "its slider" : "until it says");
        headset_ = std::make_unique<Headset>(link_, mm, room);
        if (!vr::VRServerDriverHost()->TrackedDeviceAdded(serial_.c_str(), vr::TrackedDeviceClass_HMD, headset_.get())) {
            Log("cv1: SteamVR did not take the headset.\n");
            Cleanup();
            return vr::VRInitError_Driver_Failed;
        }
        live_ = headset_.get();
        nimh_ = s.battery_nimh;
        touches_.volume = s.vibration / 100;
        touches_.on_input = [this](int t) { if (Controller* c = held_[t]) c->Press(); };
        touches_.on_move = [this](int t) { if (Controller* c = held_[t]) c->Moved(); };
        menu_buttons_.Use();
        touches_.Start();
        return vr::VRInitError_None;
    }
    void Cleanup() override {
        told_ = false;
        menu_buttons_.Leave();
        if (headset_) {   // SteamVR's own setting, on unless changed
            vr::EVRSettingsError bad = vr::VRSettingsError_None;
            const bool off = vr::VRSettings()->GetBool(vr::k_pch_Power_Section, vr::k_pch_Power_PowerOffOnExit_Bool, &bad);
            touches_.Stop(off || bad != vr::VRSettingsError_None);
        }
        for (auto& c : held_) c = nullptr;
        controllers_.clear();
        cameras_.clear();
        if (headset_) tether_.Stop();
        link_.Stop();
        live_ = nullptr;
        headset_.reset();
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }
    const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }
    void RunFrame() override {
        if (!headset_) return;
        link_.Called();
        vr::VREvent_t e;
        while (vr::VRServerDriverHost()->PollNextEvent(&e, sizeof(e))) {
            const bool mine = e.trackedDeviceIndex == headset_->id();
            if (e.eventType == vr::VREvent_EnterStandbyMode) headset_->Sleep(true, "event");
            else if (e.eventType == vr::VREvent_LeaveStandbyMode) headset_->Sleep(false, "event");
            else if (e.eventType == vr::VREvent_Input_HapticVibration) { for (Controller* c : { held_[0].load(), held_[1].load() }) if (c && c->Vibrate(e.data.hapticVibration)) break; }
            else if (e.eventType == vr::VREvent_Compositor_DisplayDisconnected) { no_picture_ = link_.no_picture = true; Log("cv1: the video cable is off\n"); }
            else if (e.eventType == vr::VREvent_Compositor_DisplayReconnected) { no_picture_ = link_.no_picture = false; Log("cv1: the video cable is back\n"); }
            else if (e.eventType == vr::VREvent_TrackedDeviceUserInteractionStarted && mine) { headset_->Idle(false); headset_->Sleep(false, "moved or put on"); }
            else if (e.eventType == vr::VREvent_TrackedDeviceUserInteractionEnded && mine) headset_->Idle(true);
        }
        headset_->SetIpd(Ipd());
        const ULONGLONG now = GetTickCount64();
        if (now - looked_ > 250) {   // did the app change anything?
            looked_ = now;
            headset_->GiveSound();   // if they were not there yet
            vr::EVRSettingsError bad = vr::VRSettingsError_None;   // SteamVR's own brightness slider
            const float gain = vr::VRSettings()->GetFloat(vr::k_pch_SteamVR_Section, "analogGain", &bad);
            if (bad == vr::VRSettingsError_None) headset_->SetBrightness(gain);
            const float wait = vr::VRSettings()->GetFloat(vr::k_pch_Power_Section, vr::k_pch_Power_TurnOffScreensTimeout_Float, &bad);
            if (bad == vr::VRSettingsError_None) headset_->SetTimeout(wait);
            const float unused = vr::VRSettings()->GetFloat(vr::k_pch_Power_Section, vr::k_pch_Power_TurnOffControllersTimeout_Float, &bad);
            if (bad == vr::VRSettingsError_None) controllers_timeout_ = unused;
            WIN32_FILE_ATTRIBUTE_DATA a{};
            if (GetFileAttributesExW(SettingsPath().c_str(), GetFileExInfoStandard, &a) && CompareFileTime(&a.ftLastWriteTime, &changed_) != 0) {
                changed_ = a.ftLastWriteTime;
                const Cv1Settings s = LoadSettings();
                by_hand_ = s.auto_ipd ? 0 : s.ipd;
                link_.AlwaysWorn(s.always_worn);
                nimh_ = s.battery_nimh;
                link_.UseSensors(!s.three_dof && Tracker::Possible(SensorsPath()));
                if (touches_.volume.exchange(s.vibration / 100) != s.vibration / 100 || !told_) Log("cv1: vibration at %.0f %%\n", s.vibration);
                told_ = true;
            }
        }
        Cable(now);
        headset_->Frame();
        Controllers();
        Cameras();
    }
    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override { if (headset_) headset_->Sleep(true, "driver"); }
    void LeaveStandby() override { if (headset_) headset_->Sleep(false, "driver"); }
private:
    // SteamVR gets to know a controller the first time it is heard, by its serial number. They come and go after that.
    void Controllers() {
        for (int t = 0; t < kTrackedTouches; ++t) {
            const TouchNow now = touches_.now(t);
            Controller* c = held_[t];
            if (!now.serial.empty() && (!c || c->serial != now.serial)) {
                held_[t] = nullptr;
                if (c) c->Frame({}, nimh_, controllers_timeout_);   // another one took its place
                c = nullptr;
                for (const auto& known : controllers_) if (known->serial == now.serial) c = known.get();
                if (!c) {
                    controllers_.push_back(std::make_unique<Controller>(touches_, t, now.serial));
                    c = controllers_.back().get();
                    Log("cv1: %s controller %s\n", t % 2 ? "right" : "left", now.serial.c_str());
                    if (!vr::VRServerDriverHost()->TrackedDeviceAdded(now.serial.c_str(), vr::TrackedDeviceClass_Controller, c)) Log("cv1: SteamVR did not take it\n");
                }
                held_[t] = c;
                c->Press();   // what is down already
            }
            if (c) c->Frame(now, nimh_, controllers_timeout_);
        }
    }
    // The sensors, where they are in the room. One that is not plugged in shows up once it is.
    void Cameras() {
        if (!NativeCV1::owns) eyes_ = link_.sensors();   // while Meta has them they stand where they stood
        const std::vector<Tracker::Eye>& now = eyes_;
        for (const Tracker::Eye& e : now) {
            const auto known = std::find_if(cameras_.begin(), cameras_.end(), [&](const auto& c) { return c->serial == e.serial; });
            if (known != cameras_.end() || !e.on) continue;
            cameras_.push_back(std::make_unique<Camera>(e.serial));
            if (!vr::VRServerDriverHost()->TrackedDeviceAdded(e.serial.c_str(), vr::TrackedDeviceClass_TrackingReference, cameras_.back().get())) Log("cv1: SteamVR did not take a sensor\n");
        }
        for (const auto& c : cameras_) {
            const auto e = std::find_if(now.begin(), now.end(), [&](const Tracker::Eye& e) { return e.serial == c->serial; });
            c->Frame(e != now.end() ? *e : Tracker::Eye{});   // not used any more
        }
    }
    // SteamVR shows its own warning for a pulled cable. This follows the headset coming back.
    void Cable(ULONGLONG now) {
        const bool here = link_.ready();
        if (here != here_) {
            here_ = here;
            Log("cv1: headset %s\n", here ? "plugged in again" : "unplugged");
            back_ = here ? now : 0;
        }
        if (tether_.loose() != loose_) { loose_ = !loose_; if (loose_) Log("cv1: the cable is out at the headset\n"); }
        if (!back_ || now - back_ < kPictureBack) return;
        back_ = 0;   // the picture had its time to come back
        if (!no_picture_) return;
        Log("cv1: no picture after plugging it in, asking for a restart\n");
        vr::VRServerDriverHost()->RequestRestart("Your headset is plugged in again. Restart SteamVR to get the picture back.", "", "", "");
    }
    bool here_ = true, no_picture_ = false, loose_ = false;
    ULONGLONG back_ = 0;
    TetherCard tether_;
    MenuButtons menu_buttons_;
    HeadsetLink link_;
    TouchLink touches_{ link_ };
    std::vector<std::unique_ptr<Controller>> controllers_;
    std::vector<std::unique_ptr<Camera>> cameras_;
    std::vector<Tracker::Eye> eyes_;
    std::atomic<Controller*> held_[kTrackedTouches]{};
    bool nimh_ = false;
    float controllers_timeout_ = 0;        // SteamVR's "Turn off controllers after", in seconds
    std::unique_ptr<Headset> headset_;
    std::atomic<Headset*> live_{ nullptr };
    float Ipd() const { return by_hand_ ? by_hand_ : link_.slider(); }   // mm, 0 if the headset has not said
    float by_hand_ = 0;
    static constexpr float kUsualIpd = 63.5f;   // mm, for a headset that never says
    std::string serial_;
    ULONGLONG looked_ = 0;
    bool told_ = false;   // the log has the strength of vibration
    FILETIME changed_{};
};
Provider g_provider;
}  // namespace

extern "C" __declspec(dllexport) void* HmdDriverFactory(const char* name, int* error) {
    if (std::strcmp(name, vr::IServerTrackedDeviceProvider_Version) == 0) return &g_provider;
    if (error) *error = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
