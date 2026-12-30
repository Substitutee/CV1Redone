// drag_layer.h - shows the window while it is being dragged.
// Windows cannot move a window and change its picture at exactly the same moment, so
// glass always trails a moving window a little. During a drag the real window stays put
// and empty, and its picture is drawn on this see-through layer over all monitors instead.
// Position and glass are then one single image and cannot come apart.
#pragma once
#include <windows.h>
#include <d3d11.h>

class DragLayer {
public:
    bool Init(HINSTANCE instance, ID3D11Device* device, ID3D11DeviceContext* ctx);
    void Shutdown();
    HWND hwnd() const { return hwnd_; }
    bool ok() const { return swap_ != nullptr; }
    bool shown() const { return shown_; }
    void Show(bool topmost);
    void Hide();
    // Puts a w x h picture with its corner at screen position x, y.
    HRESULT Present(ID3D11Texture2D* picture, int w, int h, int x, int y);

private:
    bool Fit();        // match the area of all monitors
    void Clear();
    HWND hwnd_ = nullptr;
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    IDXGISwapChain* swap_ = nullptr;
    ID3D11Texture2D* back_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
    bool shown_ = false;
};
