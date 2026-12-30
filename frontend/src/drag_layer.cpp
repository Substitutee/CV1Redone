#include "drag_layer.h"
#include <dwmapi.h>
#include <dxgi.h>
#include <algorithm>

namespace {
// Between drags the layer is moved off screen, not hidden: the desktop copy behind the
// glass only leaves out windows that were visible when it was set up (screen_grab.cpp).
constexpr int kParked = -30000;
const wchar_t* kClass = L"CV1RedoneDrag";
template <class T> void Drop(T*& p) { if (p) { p->Release(); p = nullptr; } }
}

bool DragLayer::Init(HINSTANCE instance, ID3D11Device* device, ID3D11DeviceContext* ctx) {
    device_ = device; ctx_ = ctx;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = instance; wc.lpszClassName = kClass;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    // Clicks pass through, it never takes focus, and it has no taskbar button.
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                            kClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!hwnd_) return false;
    SetLayeredWindowAttributes(hwnd_, 0, 0xFF, LWA_ALPHA);
    SetPropW(hwnd_, L"NonRudeHWND", (HANDLE)TRUE);   // not a full screen app: leave the taskbar alone
    MARGINS margins = { -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    if (!Fit()) { Shutdown(); return false; }
    Clear();
    swap_->Present(0, 0);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    return true;
}

void DragLayer::Shutdown() {
    Drop(rtv_); Drop(back_); Drop(swap_);
    if (hwnd_) { RemovePropW(hwnd_, L"NonRudeHWND"); DestroyWindow(hwnd_); hwnd_ = nullptr; }
    w_ = h_ = 0; shown_ = false;
}

bool DragLayer::Fit() {
    x_ = GetSystemMetrics(SM_XVIRTUALSCREEN); y_ = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    SetWindowPos(hwnd_, nullptr, shown_ ? x_ : kParked, shown_ ? y_ : kParked, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (swap_ && w == w_ && h == h_) return true;
    Drop(rtv_); Drop(back_);
    if (swap_) {
        if (FAILED(swap_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) return false;
    } else {
        IDXGIDevice* dev = nullptr; IDXGIAdapter* adapter = nullptr; IDXGIFactory* factory = nullptr;
        if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&dev))) && SUCCEEDED(dev->GetAdapter(&adapter)))
            adapter->GetParent(IID_PPV_ARGS(&factory));
        if (factory) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 1;
            sd.BufferDesc.Width = w; sd.BufferDesc.Height = h;
            sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = hwnd_;
            sd.SampleDesc.Count = 1;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            factory->CreateSwapChain(device_, &sd, &swap_);
        }
        Drop(factory); Drop(adapter); Drop(dev);
    }
    if (!swap_ || FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back_))) ||
        FAILED(device_->CreateRenderTargetView(back_, nullptr, &rtv_))) return false;
    w_ = w; h_ = h;
    return true;
}

void DragLayer::Clear() {
    const float none[4] = {};
    ctx_->ClearRenderTargetView(rtv_, none);
}

void DragLayer::Show(bool topmost) {
    if (shown_ || !Fit()) return;
    SetWindowPos(hwnd_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(hwnd_, HWND_TOP, x_, y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    shown_ = true;
}

void DragLayer::Hide() {
    if (!shown_) return;
    Clear();                    // so the next drag cannot flash the old picture
    swap_->Present(0, 0);
    SetWindowPos(hwnd_, nullptr, kParked, kParked, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    shown_ = false;
}

HRESULT DragLayer::Present(ID3D11Texture2D* picture, int w, int h, int x, int y) {
    Clear();
    x -= x_; y -= y_;
    const int l = std::max(0, -x), t = std::max(0, -y);
    const int r = std::min(w, w_ - x), b = std::min(h, h_ - y);
    if (r > l && b > t) {
        const D3D11_BOX box = { (UINT)l, (UINT)t, 0, (UINT)r, (UINT)b, 1 };
        ctx_->CopySubresourceRegion(back_, 0, (UINT)(x + l), (UINT)(y + t), 0, picture, 0, &box);
    }
    return swap_->Present(1, 0);
}
