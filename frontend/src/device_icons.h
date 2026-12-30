// device_icons.h - SteamVR's own small icons of the Touch and the headset (cv1_..._ready.png), in white.
// They belong to Valve: replace them before sharing the app.
#pragma once
#include <d3d11.h>
#include <vector>

struct DeviceIcon {
    ID3D11ShaderResourceView* view = nullptr;
    int w = 0, h = 0;   // in pixels
};
enum { ICON_TOUCH_LEFT, ICON_TOUCH_RIGHT, ICON_HEADSET, DEVICE_ICONS };

// The caller releases the views.
inline void CreateDeviceIcons(ID3D11Device* device, DeviceIcon icons[DEVICE_ICONS]) {
    static const unsigned char left[] = {
#include "touch_left_icon.inc"
    }, right[] = {
#include "touch_right_icon.inc"
    }, headset[] = {
#include "headset_icon.inc"
    };
    const struct { const unsigned char* solid; int w, h; } from[DEVICE_ICONS] = { { left, 28, 24 }, { right, 28, 24 }, { headset, 46, 26 } };
    static_assert(sizeof(left) == 28 * 24 && sizeof(right) == 28 * 24 && sizeof(headset) == 46 * 26);
    for (int n = 0; n < DEVICE_ICONS; ++n) {
        const int w = from[n].w, h = from[n].h;
        std::vector<unsigned> pixels(w * h);
        for (int i = 0; i < w * h; ++i) pixels[i] = (unsigned)from[n].solid[i] << 24 | 0xFFFFFFu;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{ pixels.data(), (UINT)w * 4, 0 };
        ID3D11Texture2D* texture = nullptr;
        icons[n].w = w; icons[n].h = h;
        if (FAILED(device->CreateTexture2D(&d, &data, &texture))) continue;
        device->CreateShaderResourceView(texture, nullptr, &icons[n].view);
        texture->Release();
    }
}
