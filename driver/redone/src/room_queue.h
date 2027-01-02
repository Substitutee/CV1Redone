#pragma once
#include "openvr/openvr_driver.h"
#include <cstdint>
#include <cstring>

// Windows SteamVR 2.19.7: IVRCameraComponent negotiates the stream, but the
// compositor reads pixels and timing separately. Only use these exact ABI versions.
class RoomQueue {
    using Handle = uint64_t;
    struct Queue {
        virtual int Create(Handle*,const char*,uint32_t,uint32_t,uint32_t,uint32_t)=0;
        virtual int Connect(Handle*,const char*)=0;
        virtual int Destroy(Handle)=0;
        virtual int AcquireWrite(Handle,Handle*,void**)=0;
        virtual int ReleaseWrite(Handle,Handle)=0;
    };
    struct Write {
        Handle id;
        const char* name;
        void* data;
        uint32_t bytes, tag;
        int error, operation;
        uint64_t extra;
        bool immediate, reserved;
    };
    static_assert(sizeof(Write)==56 && offsetof(Write,immediate)==48);
    struct Paths {
        virtual int ReadBatch(Handle,void*,uint32_t)=0;
        virtual int WriteBatch(Handle,Write*,uint32_t)=0;
        virtual int Resolve(Handle*,const char*)=0;
    };
    Queue* queue=nullptr;
    Paths* paths=nullptr;
    Handle id=0, keys[9]{};
    uint32_t capacity=0;
    template<class T> bool Set(Handle target,int key,T value,uint32_t type) {
        Write w{keys[key],nullptr,&value,sizeof(value),type,0,0,0,true,false};
        return paths->WriteBatch(target,&w,1)==0 && w.error==0;
    }
public:
    bool Open(int w,int h,int format,uint32_t size) {
        auto* context=vr::VRDriverContext();
        if (!context) return false;
        vr::EVRInitError err{};
        queue=static_cast<Queue*>(context->GetGenericInterface("IVRBlockQueue_005",&err));
        if (!queue || err) return false;
        paths=static_cast<Paths*>(context->GetGenericInterface("IVRPaths_002",&err));
        if (!paths || err) return false;
        const char* fields[]={"/width","/height","/format","/frame_sequence","/frame_size",
                              "/frame_time_monotonic","/server_time_ticks","/delivery_rate","/elapsed_time"};
        for(int i=0;i<9;++i) if(paths->Resolve(&keys[i],fields[i]) || !keys[i]) return false;
        if(queue->Create(&id,"/lighthouse/camera/raw_frames",size,512,4,0)!=0 || !id) { id=0; return false; }
        capacity=size;
        return Set(id,0,w,vr::k_unInt32PropertyTag) && Set(id,1,h,vr::k_unInt32PropertyTag) &&
               Set(id,2,format,vr::k_unInt32PropertyTag);
    }
    bool Publish(const vr::CameraVideoStreamFrame_t& frame) {
        if(!id || frame.m_nImageDataSize!=capacity) return false;
        Handle block=0; void* pixels=nullptr;
        if(queue->AcquireWrite(id,&block,&pixels)) return false;
        bool ok=false;
        if(block && pixels) {
            std::memcpy(pixels,reinterpret_cast<const void*>(frame.m_pImageData),capacity);
            ok=Set(block,3,uint64_t(frame.m_nFrameSequence),vr::k_unUint64PropertyTag) &&
               Set(block,4,capacity,vr::k_unInt32PropertyTag) &&
               Set(block,5,frame.m_flFrameCaptureTime_DriverAbsolute,vr::k_unDoublePropertyTag) &&
               Set(block,6,frame.m_nFrameCaptureTicks_ServerAbsolute,vr::k_unUint64PropertyTag) &&
               Set(block,7,frame.m_flFrameDeliveryRate,vr::k_unDoublePropertyTag) &&
               Set(block,8,frame.m_flFrameElapsedTime,vr::k_unDoublePropertyTag);
        }
        return queue->ReleaseWrite(id,block)==0 && ok;
    }
    void Close() { if(id) queue->Destroy(id); id=0; }
    bool Active() const { return id!=0; }
};
