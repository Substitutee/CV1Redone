#include <windows.h>
#include <cstdio>
#include <cstdint>
#include "meta_host.h"
#include "meta_file.h"
// Local telemetry sink. No network or logging of telemetry payloads.
struct Lifetime {
 virtual ~Lifetime()=default;
 virtual void retain(){}
 virtual bool release(){return false;}
 virtual uintptr_t reserved(){return 0;}
 virtual void* query(uint64_t id){return id==1||id==2?this:nullptr;}
};
struct Sink: Lifetime{
 static constexpr uint64_t normal=0x0B00B00088073380ULL, critical=normal+2;
 void* query(uint64_t id)override{return id==normal||id==critical?this:Lifetime::query(id);}
 virtual int event(const char*,const void*,size_t){return 0;}
 virtual int tick(){return 0;}
};
struct Log:Lifetime{
 static constexpr uint64_t key=0x0B00B00044683AB0ULL;
 void* query(uint64_t id)override{return id==key?this:Lifetime::query(id);}
 virtual void write(int level,const char* area,const char* msg){
   // Not settled is only a sensor that has just joined; it is tracked all the same.
   if(stream && msg && strstr(msg,"Sensors Settled Changed"))InterlockedExchange(&stream->aligned,strstr(msg,"Aligned : true")?1:0);
   if(msg && (level>=3 || strstr(msg,"Camera") || strstr(msg,"state change") || strstr(msg,"Touch")))printf("[%d] %.50s %.220s\n",level,area?area:"",msg);
 }
};
struct Defaults:Lifetime{
 static constexpr uint64_t key=0x32AA1AA5EF7D2559ULL, cls=0x5C048F7B40366B52ULL;
 void* query(uint64_t id)override{return id==key?this:Lifetime::query(id);}
 virtual int option(){return 2;}
};
struct Services:Lifetime{
 Defaults defaults;
 Log logger;
 Sink local;
 virtual void** make(void** out,uint64_t id){
   if(id==Defaults::cls){*out=&defaults;return out;}if(id==Log::key+1){*out=&logger;return out;} *out=(id==Sink::normal+1 || id==Sink::critical+1)?&local:nullptr;return out;
 }
 virtual bool list(size_t* count,void* buffer,uint64_t id){
   if(id!=Defaults::key && id!=Log::key && id!=Sink::normal && id!=Sink::critical){*count=0;return true;}
   auto cap=*count;*count=1;
   if(!buffer)return true;
   if(!cap)return false;
   uint64_t desc[13]{};desc[0]=id==Defaults::key?Defaults::cls:id+1;desc[9]=id;
   memcpy(buffer,desc,sizeof desc);return true;
 }
};
// "CV1 Redone.exe" --meta <Rift.dll> <shared memory> <SteamVR process>: started by our driver, apart from SteamVR.
int RunMeta(int argc,wchar_t** argv){
 SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);setvbuf(stdout,nullptr,_IONBF,0); if(argc!=2 && argc!=4)return 1;
 HANDLE parent=nullptr,mapping=nullptr;
 if(argc==4){
    parent=OpenProcess(SYNCHRONIZE,FALSE,wcstoul(argv[3],nullptr,10));
    mapping=OpenFileMappingW(FILE_MAP_WRITE,FALSE,argv[2]);
    if(!parent || !mapping)return 15;
    stream=(NativeCV1::Stream*)MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,sizeof(NativeCV1::Stream));
    if(!stream)return 16;
 }
 // Kept open, so that what was checked is what gets loaded.
 HANDLE file=CreateFileW(argv[1],GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
 const MetaFile::Build* build=file==INVALID_HANDLE_VALUE?nullptr:MetaFile::Known(file);
 if(!build)return 7;
 HMODULE lib=LoadLibraryExW(argv[1],nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32|LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
 if(!lib){printf("load error %lu\n",GetLastError());return 2;}
 AddVectoredExceptionHandler(1,[](EXCEPTION_POINTERS* e)->LONG {
  if(e->ExceptionRecord->ExceptionCode==EXCEPTION_ACCESS_VIOLATION){
   auto base=(uintptr_t)GetModuleHandleW(L"Rift.dll");
   auto ctx=*e->ContextRecord;
   for(int i=0;i<16;i++){
    DWORD64 image=0;auto fn=RtlLookupFunctionEntry(ctx.Rip,&image,nullptr);
    if(ctx.Rip>=base && ctx.Rip-base<0x460000)printf("Rift call %llx\n",ctx.Rip-base);
    else printf("external %llx\n",ctx.Rip-image);
    if(!fn)break;
    PVOID h;DWORD64 frame;
    RtlVirtualUnwind(0,image,ctx.Rip,fn,&ctx,&h,&frame,nullptr);
   }
  }
  return EXCEPTION_CONTINUE_SEARCH;
 });
 auto factory = reinterpret_cast<void* (__cdecl*)()>(GetProcAddress(lib,"GetOVRInterfaceFactory"));
 if(!factory|| !GetProcAddress(lib,"OVRInterfaceInitialize")||!GetProcAddress(lib,"OVRInterfaceShutdown"))return 3;
 if(GetModuleHandleW(L"driver_iris.dll")||GetModuleHandleW(L"LibOVRRT64_1.dll"))return 4;
 auto p=factory();
 if(!p)return 5;
 printf("Meta factory acquired in standalone helper\n");
 auto table=*static_cast<uintptr_t**>(p);
 auto base=(uintptr_t)lib;
 auto locator=reinterpret_cast<const unsigned*>(table[-1]);
 if(locator[0]!=1 || (uintptr_t)locator-base!=locator[5])return 6;
 printf("type: %.128s\n",reinterpret_cast<const char*>(base+locator[3]+16));
 if((uintptr_t)table-base!=build->factory)return 7;
 using Create=void**(*)(void*,void**,uint64_t);
 using Query=void*(*)(void*,uint64_t);
 using Release=bool(*)(void*);
 auto create=reinterpret_cast<Create>(table[5]);
 auto release=[](void* obj){reinterpret_cast<Release>((*static_cast<uintptr_t**>(obj))[2])(obj);};
 void* obj=nullptr;
 create(p,&obj,0xEB5208F2B6F376B4ULL);
 printf("RiftPluginAddition created: %s\n",obj?"yes":"no");
 if(!obj){release(p);return 8;}
 auto v=*static_cast<uintptr_t**>(obj);
 if((uintptr_t)v-base!=build->addition)return 9;
 auto iface=reinterpret_cast<Query>(v[4])(obj,0xD03B08ABE91CC11CULL);
 printf("Plugin interface verified: %s\n",iface==obj?"yes":"no");
 if(iface!=obj)return 10;
 static Services services;
 using Lifecycle=void(*)(Services*);
 auto start=reinterpret_cast<Lifecycle>(GetProcAddress(lib,"OVRInterfaceInitialize"));
 auto stop=reinterpret_cast<Lifecycle>(GetProcAddress(lib,"OVRInterfaceShutdown"));
 start(&services);
 puts("Interface runtime initialized");
 static Host host;
 Host* input=&host;
 void* headset=nullptr;
 using MakeHeadset=int(*)(void*,Host**,void**);
 int result=reinterpret_cast<MakeHeadset>(v[5])(iface,&input,&headset);
 printf("Create headset: %d, host refs: %ld\n",result,host.refs);
 if(result!=0 || !headset)return 11;
 auto hv=*static_cast<uintptr_t**>(headset);
 if((uintptr_t)hv-base!=build->headset)return 12;
 auto headInterface=reinterpret_cast<Query>(hv[4])(headset,0x7A29B555057B48ABULL);
 if(headInterface!=headset)return 13;
 if(argc==2){puts("Load check passed");release(headset);release(obj);stop(&services);release(p);return 0;}
 static Configuration config;
 host.device=headset;
 puts("Starting plugin");
 reinterpret_cast<void(*)(void*,Configuration*)>(hv[5])(headset,&config);
 // Asking for the mode also asks for a restart of the headset, seconds without a picture. Ours is running already, so
 // that wish is taken back as soon as it is made. Meta still restarts a headset that says nothing.
 puts("Detection");
 static volatile LONG asked=0;
 static char** manager;manager=reinterpret_cast<char**>(base+build->manager);
 const HANDLE calm=CreateThread(nullptr,0,[](void*)->DWORD{
   SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_HIGHEST);
   for(ULONGLONG start=GetTickCount64(),now=start;now-start<1000;now=GetTickCount64()){
     char* m=*manager;
     if(m && *(volatile char*)(m+0x53C)==1){InterlockedExchange8(m+0x53C,0);puts("No restart needed");}
     if(!asked || now-start>100)Sleep(0);else YieldProcessor();
   }
   return 0;
 },nullptr,0,nullptr);
 if(calm)Sleep(5);   // it is looking by now
 InterlockedExchange(&asked,1);
 host.mode(1);
 if(calm)CloseHandle(calm);
 if(stream){
   while(!InterlockedCompareExchange(&stream->stop,0,0) && WaitForSingleObject(parent,30)==WAIT_TIMEOUT){}
 }else for(int i=0;i<22;i++){Sleep(1000);host.report();}
 host.closing=true;
 puts("Turning off detection");
 if(host.active) reinterpret_cast<void(*)(void*)>(hv[24])(headset);
 host.mode(0);
 Sleep(500);
 release(headset);
 printf("Headset released, host refs: %ld\n",host.refs);
 release(obj); stop(&services); puts("Interface shutdown complete");
 release(p);
 return GetModuleHandleW(L"driver_iris.dll") || GetModuleHandleW(L"LibOVRRT64_1.dll") ? 14 : 0;
}

