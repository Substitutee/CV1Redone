#pragma once
#include "../../driver/redone/src/native_stream.h"
inline NativeCV1::Stream* stream=nullptr;
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <algorithm>
#include <array>
// Standalone x64 host for the specific signed CV1 plugin tested here.
// No dashboard, display driver, haptics, pairing or firmware requests.
struct Sample {
 unsigned count=0, valid=0;
 double last[3]{}, first[3]{}, maxDistance=0;
};
struct Host {
 uintptr_t* methods;
 volatile LONG refs=1;
 void* device=nullptr;
 std::atomic<bool> active{false}, closing{false};
 std::mutex lock;
 Sample data[9]{};
 char serial[64]{};
 static void retain(Host* h){InterlockedIncrement(&h->refs);}
 static bool release(Host* h){return InterlockedDecrement(&h->refs)==0;}
 static void* query(Host* h,uint64_t id){return id==1||id==2?h:nullptr;}
 static uintptr_t empty(){return 0;}
 static int one(){return 1;}
 static void detected(Host* h,const char* serial){
    if(serial && *serial){std::lock_guard<std::mutex> l(h->lock);strncpy_s(h->serial,serial,_TRUNCATE);}
    printf("Headset detected (serial provided %d)\n",serial && *serial);
 }
 static int identity(Host* h,unsigned char* dest,unsigned* n){
    if(!n)return -1005;printf("display list capacity %u, buffer %d\n",*n,dest!=nullptr);
    if(!*n){*n=1;return -1016;} if(!dest)return -1005;
    std::lock_guard<std::mutex> l(h->lock);
    unsigned short product=0xd23e;
    memcpy(dest+256,&product,2);
    memcpy(dest+258,h->serial,64);
    return 0;
 }
 void mode(int m){auto f=(*static_cast<uintptr_t**>(device))[6];reinterpret_cast<void(*)(void*,int)>(f)(device,m);}
 static void state(Host* h,int id,void*,int to){
    printf("state %d -> %d\n",id,to);
    if(id==0 && to==2 && !h->closing && !h->active.exchange(true)){h->mode(2);auto v=*static_cast<uintptr_t**>(h->device);reinterpret_cast<void(*)(void*,int)>(v[55])(h->device,0x70);}
 }
 static void pose(Host* h,unsigned id,const void* src){
    if(id>=9 || !src)return;
    double p[7];memcpy(p,src,sizeof p);
    std::lock_guard<std::mutex> l(h->lock);
    auto& s=h->data[id];
    ++s.count;
    double q2=0,r2=0;
    for(int i=0;i<4;i++)q2+=p[i]*p[i];
    for(int i=4;i<7;i++)r2+=p[i]*p[i];
    if(!(q2>.98 && q2<1.02 && r2>.00001 && r2<400))return;
    if(!s.valid)memcpy(s.first,p+4,24);
    if(stream && id<3){
       auto bytes=static_cast<const unsigned char*>(src);
       NativeCV1::Pose v{};
       v.tick=GetTickCount64();
       memcpy(v.orientation,p,32);
       memcpy(v.position,p+4,24);
       memcpy(v.angular,bytes+0x38,24);
       memcpy(v.velocity,bytes+0x50,24);
       memcpy(v.offsetQ,bytes+0xe0,32);
       memcpy(v.offset,bytes+0x100,24);
       stream->samples[id].transfer(v,true);
    }
    ++s.valid;memcpy(s.last,p+4,24);
    double d=0;for(int i=0;i<3;i++)d+=pow(s.first[i]-s.last[i],2);
    s.maxDistance=std::max(s.maxDistance,sqrt(d));
 }

 Host(){
    static std::array<uintptr_t,150> v;
    v.fill((uintptr_t)empty);methods=v.data();
    v[1]=(uintptr_t)retain;v[2]=(uintptr_t)release;v[4]=(uintptr_t)query;
    v[5]=(uintptr_t)detected;v[11]=(uintptr_t)state;v[32]=(uintptr_t)pose;
    v[73]=(uintptr_t)one;v[74]=(uintptr_t)identity;
 }
 void report(){
    std::lock_guard<std::mutex> l(lock);
    for(int i=0;i<9;i++)if(data[i].count){
      auto& s=data[i];printf("id %d count %u plausible %u xyz %.4f %.4f %.4f span %.4f\n",i,s.count,s.valid,s.last[0],s.last[1],s.last[2],s.maxDistance);
    }
 }
};
struct Configuration {
 uint64_t options=0x01010100,version=0xc700000000ULL;
 static void log(const char* text){if(text)printf("%.240s\n",text);}
 static void noop(){}
 void(*logger)(const char*)=log;
 void(*reserved)()=noop;
};
static_assert(sizeof(Configuration)==32);

