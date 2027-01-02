#pragma once
#include "native_stream.h"
#include "tracker.h"
#include <atomic>
#include <mutex>
#include <string>
#include <filesystem>
#include <fstream>

// A single writer (the headset thread) owns the child and both camera transitions.
// Pose readers never wait for device initialization or process shutdown.
namespace NativeCV1 {
inline std::atomic<bool> owns{false};
inline std::mutex poseLock;
inline Tracker::Where published[3]{};
inline ULONGLONG ticks[3]{};
inline bool read(int index,Tracker::Where& w){
    if(!owns || index<0 || index>2)return false;
    std::lock_guard<std::mutex> guard(poseLock);
    w=published[index];
    if(GetTickCount64()-ticks[index]>100)w={};
    return true;
}
inline bool selected(const std::wstring& path){
    std::ifstream f(path);
    std::string s;
    return std::getline(f,s) && s=="Meta";
}
class Bridge {
    HANDLE mapping=nullptr,process=nullptr;
    Stream* shared=nullptr;
    ULONGLONG started=0,lastGood=0;
    Tracker::Where anchor{};
    Quat yaw{};
    V3 translation{};
    bool aligned=false;
    ULONGLONG settled=0;
    V3 previous{};
    static V3 vec(const double* a){return {a[0],a[1],a[2]};}
    static Quat quat(const double* a){return {a[3],a[0],a[1],a[2]};}
    static bool sane(Quat q){return std::abs(q.w*q.w+q.x*q.x+q.y*q.y+q.z*q.z-1)<.02;}
    static bool decode(const Pose& p,Tracker::Where& w){
        const auto q=quat(p.orientation),offset=quat(p.offsetQ);
        if(!sane(q)||!(Len(vec(p.position))<20))return false;
        w.q=q;
        w.at=vec(p.position);
        if(sane(offset)&&Len(vec(p.offset))<.5){
            w.at=w.at+Turned(q,vec(p.offset));
            w.q=Unit(q*offset);
        }
        if(Len(vec(p.velocity))<20)w.going=vec(p.velocity);
        if(Len(vec(p.angular))<70)w.turning=vec(p.angular);
        w.known=true;
        return true;
    }
public:
    bool ready()const{return aligned;}
    bool running()const{return process!=nullptr;}
    bool start(const std::wstring& directory,const Tracker::Where& reference){
        if(!reference.known || reference.unseen>.1)return false;
        const auto exe=directory+L"\\touch.exe",dll=directory+L"\\Rift.dll";
        if(GetFileAttributesW(exe.c_str())==INVALID_FILE_ATTRIBUTES||GetFileAttributesW(dll.c_str())==INVALID_FILE_ATTRIBUTES)return false;
        started=GetTickCount64();anchor=reference;aligned=false;settled=0;lastGood=0;
        auto pid=std::to_wstring(GetCurrentProcessId());
        auto key=L"Local\\CV1RedoneCompare-"+pid+L"-"+std::to_wstring(started);
        mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Stream),key.c_str());
        if(!mapping||GetLastError()==ERROR_ALREADY_EXISTS){close();return false;}
        shared=(Stream*)MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,sizeof(Stream));
        if(!shared){close();return false;}
        auto line=L"\""+exe+L"\" \""+dll+L"\" "+key+L" "+pid;
        PROCESS_INFORMATION p{};STARTUPINFOW si{};si.cb=sizeof(si);
        if(!CreateProcessW(exe.c_str(),line.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,directory.c_str(),&si,&p)){close();return false;}
        CloseHandle(p.hThread);process=p.hProcess;
        return true;
    }
    bool update(){
        if(WaitForSingleObject(process,0)!=WAIT_TIMEOUT)return false;
        auto now=GetTickCount64();
        if(now-(aligned?lastGood:started)>(aligned?3500:30000))return false;
        if(!InterlockedCompareExchange(&shared->aligned,0,0)){settled=0;return true;}
        Pose poses[3]{};Tracker::Where out[3]{};
        for(int i=0;i<3;i++){
            if(!shared->samples[i].transfer(poses[i],false))return true;
            if(poses[i].tick && now-poses[i].tick<100)decode(poses[i],out[i]);
        }
        if(!out[0].known || Len(out[0].at)<.25)return true;
        if(!aligned){
            if(!settled || Len(out[0].at-previous)>.035){settled=now;previous=out[0].at;}
            if(now-settled<1000)return true;
        }
        if(!aligned){
            // Anchor to Redone's last optical head pose. Hold still during startup.
            auto q=out[0].q;
            auto d=anchor.q*Quat{q.w,-q.x,-q.y,-q.z};
            if(std::hypot(d.w,d.y)<.5)return true;
            yaw=Unit(Quat{d.w,0,d.y,0});
            translation=anchor.at-Turned(yaw,out[0].at);
            aligned=true;
        }
        lastGood=now;
        std::lock_guard<std::mutex> guard(poseLock);
        for(int i=0;i<3;i++){
            auto& w=out[i];
            if(w.known){
                w.at=translation+Turned(yaw,w.at);w.q=yaw*w.q;
                w.going=Turned(yaw,w.going);
                if(i && (Len(vec(poses[i].position))<.15 || Len(w.at-out[0].at)>2.5))w={};
            }
            published[i]=w;ticks[i]=poses[i].tick;
        }
        return true;
    }
    void requestStop(){if(shared)InterlockedExchange(&shared->stop,1);}
    bool exited()const{return !process||WaitForSingleObject(process,0)==WAIT_OBJECT_0;}
    void close(){
        if(process){
            requestStop();
            // A hanging plugin must not hang vrserver on exit.
            if(WaitForSingleObject(process,10000)==WAIT_TIMEOUT){
                TerminateProcess(process,1);
                WaitForSingleObject(process,2000);
            }
            CloseHandle(process);process=nullptr;
        }
        if(shared){UnmapViewOfFile(shared);shared=nullptr;}
        if(mapping){CloseHandle(mapping);mapping=nullptr;}
        std::lock_guard<std::mutex> guard(poseLock);
        for(auto& w:published)w={};
        owns=false;
    }
    ~Bridge(){close();}
};
}
