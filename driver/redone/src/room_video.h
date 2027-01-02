#pragma once
#include "room_feed.h"
#include "room_queue.h"
#include "openvr/openvr_driver.h"
#include <memory>
#include <cmath>
#include <algorithm>
#include <thread>
#include <vector>
#include <windows.h>

// OpenVR 002 has three mono signatures that differ from 003. Never cast a 003 vtable to 002.
struct RoomCamera002
	{
	public:
		// ------------------------------------
		// Camera Methods
		// ------------------------------------
		virtual bool GetCameraFrameDimensions( vr::ECameraVideoStreamFormat nVideoStreamFormat, uint32_t *pWidth, uint32_t *pHeight ) = 0;
		virtual bool GetCameraFrameBufferingRequirements( int *pDefaultFrameQueueSize, uint32_t *pFrameBufferDataSize ) = 0;
		virtual bool SetCameraFrameBuffering( int nFrameBufferCount, void **ppFrameBuffers, uint32_t nFrameBufferDataSize ) = 0;
		virtual bool SetCameraVideoStreamFormat( vr::ECameraVideoStreamFormat nVideoStreamFormat ) = 0;
		virtual vr::ECameraVideoStreamFormat GetCameraVideoStreamFormat() = 0;
		virtual bool StartVideoStream() = 0;
		virtual void StopVideoStream() = 0;
		virtual bool IsVideoStreamActive( bool *pbPaused, float *pflElapsedTime ) = 0;
		virtual const vr::CameraVideoStreamFrame_t *GetVideoStreamFrame() = 0;
		virtual void ReleaseVideoStreamFrame( const vr::CameraVideoStreamFrame_t *pFrameImage ) = 0;
		virtual bool SetAutoExposure( bool bEnable ) = 0;
		virtual bool PauseVideoStream() = 0;
		virtual bool ResumeVideoStream() = 0;
		virtual bool GetCameraDistortion( float flInputU, float flInputV, float *pflOutputU, float *pflOutputV ) = 0;
		virtual bool GetCameraProjection( vr::EVRTrackedCameraFrameType eFrameType, float flZNear, float flZFar, vr::HmdMatrix44_t *pProjection ) = 0;
		virtual bool SetFrameRate( int nISPFrameRate, int nSensorFrameRate ) = 0;
		virtual bool SetCameraVideoSinkCallback( vr::ICameraVideoSinkCallback *pCameraVideoSinkCallback ) = 0;
		virtual bool GetCameraCompatibilityMode( vr::ECameraCompatibilityMode *pCameraCompatibilityMode ) = 0;
		virtual bool SetCameraCompatibilityMode( vr::ECameraCompatibilityMode nCameraCompatibilityMode ) = 0;
		virtual bool GetCameraFrameBounds( vr::EVRTrackedCameraFrameType eFrameType, uint32_t *pLeft, uint32_t *pTop, uint32_t *pWidth, uint32_t *pHeight ) = 0;
		virtual bool GetCameraIntrinsics( vr::EVRTrackedCameraFrameType eFrameType, vr::HmdVector2_t *pFocalLength, vr::HmdVector2_t *pCenter ) = 0;
};


class RoomVideo final : public vr::IVRCameraComponent, public RoomCamera002 {
    using Format = vr::ECameraVideoStreamFormat;
    using Frame = vr::CameraVideoStreamFrame_t;
    using Type = vr::EVRTrackedCameraFrameType;
    static constexpr unsigned W = 1280, H = 960, N = W * H;
    static constexpr float F = 600;
    struct Slot { Frame frame{}; unsigned char* data{}; bool held = false; };
    RoomQueue transport;
    std::string serial;
    std::mutex guard;
    std::recursive_mutex notify;
    vr::ICameraVideoSinkCallback* sink = nullptr;
    std::atomic<Format> format{vr::CVS_FORMAT_NV12};
    std::atomic<bool> running{false}, paused{false};
    std::atomic<ULONGLONG> began{0};
    std::thread worker;
    std::unique_ptr<RoomFeed::Picture> input, copy;
    std::vector<Slot> pool;
    std::vector<unsigned char> owned;
    int ready = -1;
    double delivered = -1;
    unsigned sequence = 0;
    static void Trace(const char* message) {
        if (vr::VRDriverContext()) if (auto* log = vr::VRDriverLog()) log->Log(message);
    }
    static void Setup(const char* what, int a=0, int b=0, int c=0) {
        char text[128];
        std::snprintf(text,sizeof(text),"cv1: Room View %s %d %d %d\n",what,a,b,c);
        Trace(text);
    }
    static unsigned BytesFor(Format f) {
        switch (f) {
        case vr::CVS_FORMAT_NV12: return N * 3 / 2;
        case vr::CVS_FORMAT_RGB24: return N * 3;
        case vr::CVS_FORMAT_RGBX32: return N * 4;
        case vr::CVS_FORMAT_YUYV16: return N * 2;
        default: return 0;
        }
    }
    static double Seconds() {
        LARGE_INTEGER ticks, hz;
        QueryPerformanceCounter(&ticks); QueryPerformanceFrequency(&hz);
        return double(ticks.QuadPart) / hz.QuadPart;
    }
    // Rectify the fixed camera into one virtual pinhole view. All tone mapping is local.
    // Subpixel positions for full-resolution bilinear rectification.
    struct Sample { unsigned offset; unsigned short x, y; };
    static void Map(const RoomFeed::Calibration& lens, std::vector<Sample>& offsets) {
        for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x) {
            const double u=(x-W*.5)/F, v=(y-H*.5)/F;
            const double r=std::sqrt(u*u+v*v), a=std::atan(r), b=a*a;
            const double scale=r>0 ? lens[0]*a/r*(1+b*(lens[3]+b*(lens[4]+b*(lens[5]+b*lens[6])))) : 0;
            const double px=lens[1]+u*scale, py=lens[2]+v*scale;
            Sample sample{UINT_MAX,0,0};
            if (px >= 0 && px < 1279 && py >= 0 && py < 959) {
                sample.offset = unsigned(py)*1280 + unsigned(px);
                sample.x = (unsigned short)((px - unsigned(px))*256 + .5);
                sample.y = (unsigned short)((py - unsigned(py))*256 + .5);
            }
            offsets[y*W+x] = sample;
        }
    }
    static void Convert(unsigned char* dest, Format fmt, const unsigned char* src, const std::vector<Sample>& offsets) {
        unsigned char lut[256];
        for (int i=0; i<256; ++i) {
            const double v = 255.0 * i / (i + 18.0);
            lut[i] = (unsigned char)((fmt == vr::CVS_FORMAT_NV12 || fmt == vr::CVS_FORMAT_YUYV16) ? 16 + v*219/255 : v);
        }
        for (auto sample : offsets) {
            unsigned y = 0;
            if (sample.offset != UINT_MAX) {
                const auto* p = src + sample.offset;
                const unsigned top = p[0]*(256-sample.x) + p[1]*sample.x;
                const unsigned bottom = p[1280]*(256-sample.x) + p[1281]*sample.x;
                y = (top*(256-sample.y) + bottom*sample.y + 32768) >> 16;
            }
            *dest++ = lut[y];
            if (fmt == vr::CVS_FORMAT_YUYV16) *dest++ = 128;
            else if (fmt != vr::CVS_FORMAT_NV12) {
                *dest++ = lut[y]; *dest++ = lut[y];
                if (fmt == vr::CVS_FORMAT_RGBX32) *dest++ = 255;
            }
        }
        if (fmt == vr::CVS_FORMAT_NV12) std::memset(dest, 128, N/2);
    }
    void Pump() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::vector<Sample> offsets(N);
        std::vector<unsigned char> preview(BytesFor(format));
        bool warned=false;
        RoomFeed::Calibration lens{};
        bool mapped = false;
        LARGE_INTEGER hz; QueryPerformanceFrequency(&hz);
        while (running) {
            Sleep(4);
            if (paused || !running) continue;
            {
                std::lock_guard<std::mutex> lock(RoomFeed::gate);
                if (input->time <= 0) continue;
                input.swap(copy);
                input->time = 0;
                RoomFeed::pending = input.get();
            }
            if (!mapped || lens != copy->lens) {
                lens = copy->lens; Map(lens, offsets); mapped = true;
            }
            if (Seconds() - copy->time > .25) continue;
            int slot = -1;
            {
                std::lock_guard<std::mutex> lock(guard);
                for (int i = 0; i < (int)pool.size(); ++i)
                    if (!pool[i].held && i != ready) { slot = i; break; }
            }
            // The compositor queue remains independent of any outstanding client buffers.
            if (slot < 0 && !transport.Active()) continue;
            if (slot < 0 && !warned) { Trace("cv1: Room View all client buffers outstanding\n"); warned=true; }
            auto* pixels = slot < 0 ? preview.data() : pool[slot].data;
            Convert(pixels, format, copy->gray, offsets);
            Frame frame{};
            frame.m_nStreamFormat = format;
            frame.m_nWidth = W; frame.m_nHeight = H;
            frame.m_nImageDataSize = BytesFor(format);
            frame.m_nFrameSequence = sequence++;
            frame.m_nBufferIndex = slot; frame.m_nBufferCount = (uint32_t)pool.size();
            frame.m_pImageData = reinterpret_cast<uint64_t>(pixels);
            // Room View requires a nonzero capture tick to reconstruct a valid pose.
            frame.m_nFrameCaptureTicks_ServerAbsolute = uint64_t(copy->time * hz.QuadPart);
            frame.m_flFrameCaptureTime_DriverAbsolute = copy->time;
            if (auto* host = vr::VRDriverContext() ? vr::VRServerDriverHost() : nullptr)
                host->GetRawTrackedDevicePoses(float(copy->time - Seconds()), &frame.m_RawTrackedDevicePose, 1);
            frame.m_flFrameElapsedTime = (GetTickCount64() - began.load()) / 1000.0;
            frame.m_flFrameDeliveryRate = delivered > 0 && copy->time > delivered ? 1.0/(copy->time-delivered) : 26.0;
            {
                std::lock_guard<std::mutex> lock(guard);
                if (paused || !running) continue;
                if (slot >= 0) pool[slot].frame = frame;
                if (slot >= 0) ready = slot;
                delivered = copy->time;
            }
            const bool published = transport.Publish(frame);
            if (sequence == 1 || sequence == 100) Setup("queue published",published,sequence,slot);
            if (slot < 0) continue;
            if (sequence == 1) Trace("cv1: Room View first frame ready (1280x960)\n");
            std::lock_guard<std::recursive_mutex> lock(notify);
            if (running && !paused && sink) sink->OnCameraVideoSinkCallback();
        }
    }

public:
    explicit RoomVideo(const std::string& id) : serial(id) {}
    ~RoomVideo() { StopVideoStream(); transport.Close(); }
    void Properties(vr::CVRPropertyHelpers* p, vr::PropertyContainerHandle_t c) {
        if (transport.Open(W,H,format,BytesFor(format))) {
            // SteamVR's mono Room View uses legacy camera compatibility revisions.
            // These describe the virtual bridge, not the physical headset firmware.
            p->SetUint64Property(c, vr::Prop_FPGAVersion_Uint64, 0x104);
            p->SetUint64Property(c, vr::Prop_FirmwareVersion_Uint64, 0x56456ba0);
            p->SetUint64Property(c, vr::Prop_CameraFirmwareVersion_Uint64, 0x200040049ULL);
            p->SetStringProperty(c, vr::Prop_CameraFirmwareDescription_String, "CV1 Redone virtual camera");
            Trace("cv1: Room View queue ready\n");
        }
        else Trace("cv1: Room View queue setup failed\n");
        p->SetBoolProperty(c, vr::Prop_HasCamera_Bool, true);
        p->SetBoolProperty(c, vr::Prop_HasCameraComponent_Bool, true);
        p->SetBoolProperty(c, vr::Prop_AllowCameraToggle_Bool, true);
        p->SetInt32Property(c, vr::Prop_NumCameras_Int32, 1);
        p->SetInt32Property(c, vr::Prop_CameraFrameLayout_Int32, vr::EVRTrackedCameraFrameLayout_Mono);
        p->SetInt32Property(c, vr::Prop_CameraStreamFormat_Int32, format);
        p->SetBoolProperty(c, vr::Prop_CameraSupportsCompatibilityModes_Bool, false);
        p->SetInt32Property(c, vr::Prop_CameraCompatibilityMode_Int32, vr::CAMERA_COMPAT_MODE_BULK_DEFAULT);
        // The worker already outputs a rectified monochrome image.
        int32_t distortion = vr::VRDistortionFunctionType_None;
        float params[vr::k_unMaxDistortionFunctionParameters]{};
        vr::HmdVector4_t balance{{1,1,1,1}};
        p->SetProperty(c, vr::Prop_CameraDistortionFunction_Int32_Array, &distortion, sizeof(distortion), vr::k_unInt32PropertyTag);
        p->SetProperty(c, vr::Prop_CameraDistortionCoefficients_Float_Array, params, sizeof(params), vr::k_unFloatPropertyTag);
        p->SetProperty(c, vr::Prop_CameraWhiteBalance_Vector4_Array, &balance, sizeof(balance), vr::k_unHmdVector4PropertyTag);
        vr::HmdMatrix34_t m{};
        m.m[0][0]=m.m[1][1]=m.m[2][2]=1;
        p->SetProperty(c, vr::Prop_CameraToHeadTransform_Matrix34, &m, sizeof(m), vr::k_unHmdMatrix34PropertyTag);
        p->SetProperty(c, vr::Prop_CameraToHeadTransforms_Matrix34_Array, &m, sizeof(m), vr::k_unHmdMatrix34PropertyTag);
    }
    bool GetCameraFrameDimensions(Format f, uint32_t* w, uint32_t* h) override { Setup("GetCameraFrameDimensions",f);
        if (!w || !h || !BytesFor(f)) return false;
        *w=W; *h=H; return true;
    }
    bool GetCameraFrameBufferingRequirements(int* count, uint32_t* size) override { Setup("GetCameraFrameBufferingRequirements",format);
        if (!count || !size) return false;
        *count=8; *size=BytesFor(format); return true;
    }
    bool SetCameraFrameBuffering(int count, void** buffers, uint32_t size) override { Setup("SetCameraFrameBuffering",count, size, buffers!=nullptr);
        std::lock_guard<std::mutex> lock(guard);
        if (running || worker.joinable() || count<0 || count>64 || (count && (!buffers || size < BytesFor(format)))) return false;
        for (const auto& s : pool) if (s.held) return false;
        for (int i=0; i<count; ++i) if (!buffers[i]) return false;
        pool.assign(count, Slot{}); owned.clear(); ready=-1;
        for (int i=0; i<count; ++i) pool[i].data=static_cast<unsigned char*>(buffers[i]);
        return true;
    }
    bool SetCameraVideoStreamFormat(Format f) override { Setup("SetCameraVideoStreamFormat",f);
        std::lock_guard<std::mutex> lock(guard);
        if (format == f) return true;
        if (transport.Active() || running || worker.joinable() || !BytesFor(f)) return false;
        for (const auto& s : pool) if (s.held) return false;
        pool.clear(); owned.clear(); ready=-1;
        format=f; return true;
    }
    Format GetCameraVideoStreamFormat() override { return format; }
    bool StartVideoStream() override { Setup("StartVideoStream",running.load());
        std::lock_guard<std::mutex> lock(guard);
        if (running) return true;
        if (worker.joinable() || serial.empty()) return false;
        Trace("cv1: Room View starting stream\n");
        try {
            if (pool.empty()) {
                owned.resize(3*BytesFor(format)); pool.resize(3);
                for (unsigned i=0; i<3; ++i) pool[i].data=owned.data()+i*BytesFor(format);
            }
            input=std::make_unique<RoomFeed::Picture>(); copy=std::make_unique<RoomFeed::Picture>();
            std::lock_guard<std::mutex> gate(RoomFeed::gate);
            RoomFeed::source=serial;
            ready=-1; sequence=0; delivered=-1; began=GetTickCount64(); paused=false; running=true;
            worker=std::thread([this]{ try { Pump(); } catch (...) { RoomFeed::streaming=false; running=false; } });
            RoomFeed::last=-1; RoomFeed::pending=input.get(); RoomFeed::streaming=true;
        } catch (...) { running=false; return false; }
        return true;
    }
    void StopVideoStream() override {
        RoomFeed::streaming=false;
        running=false;
        if (worker.joinable() && worker.get_id() == std::this_thread::get_id()) return;
        if (worker.joinable()) {
            worker.join();
            Trace("cv1: Room View stream stopped\n");
        }
        std::lock_guard<std::mutex> lock(guard);
        std::lock_guard<std::mutex> gate(RoomFeed::gate);
        RoomFeed::pending=nullptr;
        input.reset(); copy.reset(); ready=-1;
    }
    bool IsVideoStreamActive(bool* p, float* elapsed) override {
        if (p) *p=paused;
        if (elapsed) *elapsed=running ? (GetTickCount64()-began.load())*.001f : 0;
        return running;
    }
    const Frame* GetVideoStreamFrame() override {
        std::lock_guard<std::mutex> lock(guard);
        if (!running || paused || ready < 0 || Seconds()-delivered > .25) return nullptr;
        auto& slot = pool[ready]; slot.held=true; ready=-1;
        if (slot.frame.m_nFrameSequence == 0) Trace("cv1: Room View first frame acquired by SteamVR\n");
        return &slot.frame;
    }
    void ReleaseVideoStreamFrame(const Frame* frame) override {
        std::lock_guard<std::mutex> lock(guard);
        if (!frame || frame->m_nBufferIndex >= pool.size()) return;
        auto& s = pool[frame->m_nBufferIndex];
        if (frame->m_nFrameSequence == s.frame.m_nFrameSequence) s.held=false;
    }
    bool SetAutoExposure(bool enable) override { Setup("SetAutoExposure",enable); return true; }
    bool PauseVideoStream() override {
        std::lock_guard<std::mutex> lock(guard);
        paused=true; RoomFeed::streaming=false; ready=-1; return running;
    }
    bool ResumeVideoStream() override {
        paused=false; RoomFeed::streaming=running.load(); return running;
    }
    bool SetFrameRate(int isp, int sensor) override { Setup("SetFrameRate",isp,sensor); return true; }
    bool SetCameraVideoSinkCallback(vr::ICameraVideoSinkCallback* cb) override { Setup("SetCameraVideoSinkCallback",cb!=nullptr);
        std::lock_guard<std::recursive_mutex> lock(notify); sink=cb; return true;
    }
    bool GetCameraCompatibilityMode(vr::ECameraCompatibilityMode* m) override { Setup("GetCameraCompatibilityMode",0);
        if (!m) return false;
        *m=vr::CAMERA_COMPAT_MODE_BULK_DEFAULT; return true;
    }
    bool SetCameraCompatibilityMode(vr::ECameraCompatibilityMode m) override { Setup("SetCameraCompatibilityMode",m);
        return m==vr::CAMERA_COMPAT_MODE_BULK_DEFAULT;
    }
    bool GetCameraFrameBounds(Type, uint32_t* l,uint32_t* t,uint32_t* w,uint32_t* h) override {
        if (!l || !t || !w || !h) return false;
        *l=*t=0; *w=W; *h=H; return true;
    }
    bool GetCameraDistortion(float u,float v,float* x,float* y) override {
        if (!x || !y) return false;
        *x=u; *y=v; return true;
    }
    bool GetCameraDistortion(uint32_t index,float u,float v,float* x,float* y) override {
        return index==0 && GetCameraDistortion(u,v,x,y);
    }
    bool GetCameraProjection(Type, float n,float f,vr::HmdMatrix44_t* m) override {
        if (!m || n<=0 || f<=n) return false;
        *m={}; m->m[0][0]=2*F/W; m->m[1][1]=2*F/H;
        m->m[2][2]=-f/(f-n); m->m[2][3]=-f*n/(f-n); m->m[3][2]=-1;
        return true;
    }
    bool GetCameraProjection(uint32_t i,Type t,float n,float f,vr::HmdMatrix44_t* m) override {
       
        return i==0 && GetCameraProjection(t,n,f,m);
    }
    bool GetCameraIntrinsics(Type,vr::HmdVector2_t* focal,vr::HmdVector2_t* center) override {
        if (!focal || !center) return false;
        *focal={{F,F}}; *center={{W*.5f,H*.5f}}; return true;
    }
    bool GetCameraIntrinsics(uint32_t i,Type t,vr::HmdVector2_t* focal,vr::HmdVector2_t* center,
                             vr::EVRDistortionFunctionType* d,double* coeff) override {
       
        if (i) return false;
        if (d) *d=vr::VRDistortionFunctionType_None;
        if (coeff) std::fill_n(coeff, vr::k_unMaxDistortionFunctionParameters, 0.);
        return GetCameraIntrinsics(t,focal,center);
    }
};
