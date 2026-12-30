// camera.h - a sensor as SteamVR sees it: something that stands in the room and tracks. Part of driver_steamvr.cpp.
class Camera final : public vr::ITrackedDeviceServerDriver {
public:
    explicit Camera(const std::string& serial) : serial(serial) {}
    const std::string serial;

    vr::EVRInitError Activate(uint32_t id) override {
        vr::CVRPropertyHelpers* p = vr::VRProperties();
        const auto c = p->TrackedDeviceToPropertyContainer(id);
        p->SetStringProperty(c, vr::Prop_ManufacturerName_String, "Oculus");
        p->SetStringProperty(c, vr::Prop_ModelNumber_String, "Oculus Rift CV1 (Camera)");   // its icons go by this
        p->SetStringProperty(c, vr::Prop_SerialNumber_String, serial.c_str());
        p->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "cv1");
        p->SetStringProperty(c, vr::Prop_RenderModelName_String, "{cv1}camera");
        p->SetUint64Property(c, vr::Prop_CurrentUniverseId_Uint64, g_universe);
        p->SetFloatProperty(c, vr::Prop_FieldOfViewLeftDegrees_Float, 41.8f);
        p->SetFloatProperty(c, vr::Prop_FieldOfViewRightDegrees_Float, 41.8f);
        p->SetFloatProperty(c, vr::Prop_FieldOfViewTopDegrees_Float, 33.8f);
        p->SetFloatProperty(c, vr::Prop_FieldOfViewBottomDegrees_Float, 33.8f);
        p->SetFloatProperty(c, vr::Prop_TrackingRangeMinimumMeters_Float, 0.3f);
        p->SetFloatProperty(c, vr::Prop_TrackingRangeMaximumMeters_Float, 3.0f);
        id_ = id;
        return vr::VRInitError_None;
    }
    void Deactivate() override { id_ = vr::k_unTrackedDeviceIndexInvalid; }
    void EnterStandby() override {}
    void* GetComponent(const char*) override { return nullptr; }
    void DebugRequest(const char*, char* answer, uint32_t size) override { if (size) *answer = 0; }
    vr::DriverPose_t GetPose() override {
        vr::DriverPose_t p{};
        p.qWorldFromDriverRotation.w = p.qDriverFromHeadRotation.w = 1.0;
        p.qRotation = { now_.q.w, now_.q.x, now_.q.y, now_.q.z };
        p.vecPosition[0] = now_.at.x; p.vecPosition[1] = now_.at.y; p.vecPosition[2] = now_.at.z;
        p.deviceIsConnected = p.poseIsValid = now_.on;
        p.result = now_.on ? vr::TrackingResult_Running_OK : vr::TrackingResult_Uninitialized;
        return p;
    }
    void Frame(const Tracker::Eye& now) {
        const bool changed = now.on != now_.on || Len(now.at - now_.at) > 0.0005;
        now_ = now;
        if (id_ == vr::k_unTrackedDeviceIndexInvalid || (!changed && GetTickCount64() - sent_ < 500)) return;
        sent_ = GetTickCount64();
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(id_, GetPose(), sizeof(vr::DriverPose_t));
    }
private:
    uint32_t id_ = vr::k_unTrackedDeviceIndexInvalid;
    Tracker::Eye now_;
    ULONGLONG sent_ = 0;
};
