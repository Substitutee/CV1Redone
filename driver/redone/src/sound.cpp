#include "sound.h"
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

namespace {
std::string Find(IMMDeviceEnumerator* all, EDataFlow way) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceCollection> list;
    UINT n = 0;
    if (FAILED(all->EnumAudioEndpoints(way, DEVICE_STATE_ACTIVE, &list)) || FAILED(list->GetCount(&n))) return {};
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> about;
        if (FAILED(list->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &about))) continue;
        PROPVARIANT name;
        PropVariantInit(&name);
        about->GetValue(PKEY_DeviceInterface_FriendlyName, &name);
        const bool mine = name.vt == VT_LPWSTR && name.pwszVal && wcsstr(name.pwszVal, L"Rift Audio");   // the headset's own name for it
        PropVariantClear(&name);
        LPWSTR id = nullptr;
        if (!mine || FAILED(device->GetId(&id))) continue;
        std::string text;
        for (const wchar_t* c = id; *c; ++c) text += (char)*c;   // only plain letters and digits
        CoTaskMemFree(id);
        return text;
    }
    return {};
}
}  // namespace

SoundIds FindSound() {
    SoundIds ids;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> all;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all)))) ids = { Find(all.Get(), eRender), Find(all.Get(), eCapture) };
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return ids;
}
