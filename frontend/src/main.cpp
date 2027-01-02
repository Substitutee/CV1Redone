// main.cpp - window, D3D11 device and frame loop.
#include "common.h"
#include "updates.h"
#include "glass_config.h"
#include "ui.h"
#include "../../driver/redone/src/sensor.h"
#include "drag_layer.h"
#include "sensor_cam.h"
#include "glass/glass.h"
#include "glass/backdrop.h"
#include "glass/fonts_embedded.h"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <string>



ImFont* g_font_regular = nullptr;
ImFont* g_font_semibold = nullptr;
ImFont* g_font_fa = nullptr;
ImFont* g_font_fa_brands = nullptr;
ImFont* g_font_script = nullptr;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

const wchar_t* kMutexName   = L"Local\\CV1RedoneSingleInstance";
const wchar_t* kWindowClass = L"CV1Redone";
const wchar_t* kWindowTitle = L"CV1 Redone";
constexpr int  kHotkeyId    = 1;

ID3D11Device*           g_device = nullptr;
ID3D11DeviceContext*    g_context = nullptr;
IDXGISwapChain*         g_swapChain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT                    g_resizeWidth = 0;
UINT                    g_resizeHeight = 0;
bool                    g_swapChainOccluded = false;

Glass::Renderer g_glass_renderer;
Glass::Backdrop g_backdrop;
bool            g_backdrop_initialized = false;
DragLayer       g_drag_layer;
bool            g_dragging = false;
SensorCam       g_camera;
ID3D11Texture2D*          g_cameraTex = nullptr;
ID3D11ShaderResourceView* g_cameraView = nullptr;
DeviceIcon      g_icons[DEVICE_ICONS];

void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer) {
        g_device->CreateRenderTargetView(backBuffer, nullptr, &g_rtv);
        backBuffer->Release();
    }
}

void CleanupRenderTarget() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

bool CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 2, D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &obtained, &g_context);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            levels, 2, D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &obtained, &g_context);
    }
    if (FAILED(hr) || !g_swapChain || !g_device || !g_context) return false;
    IDXGIDevice1* dxgi = nullptr;
    if (SUCCEEDED(g_device->QueryInterface(IID_PPV_ARGS(&dxgi)))) {
        dxgi->SetMaximumFrameLatency(1);   // no queue of old frames between input and screen
        dxgi->Release();
    }
    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context)   { g_context->Release();   g_context = nullptr; }
    if (g_device)    { g_device->Release();    g_device = nullptr; }
}

void ApplyLayeredStyle(HWND hwnd) {
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    ex |= WS_EX_LAYERED;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    SetLayeredWindowAttributes(hwnd, 0, 0xFF, LWA_ALPHA);
    // Dark title bar (attribute 20) - non-fatal if unsupported.
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    // DWM frame extension keeps per-pixel alpha compositing consistent on Win10/11.
    MARGINS margins = { -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(hwnd, &margins);
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // The real window stays put during a drag, so mouse positions relative to it mean nothing.
    if (g_dragging && msg == WM_MOUSEMOVE) return 0;
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_resizeWidth = (UINT)LOWORD(lParam);
            g_resizeHeight = (UINT)HIWORD(lParam);
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_HOTKEY:
            if ((int)wParam == kHotkeyId) {
                ShowWindow(hWnd, IsIconic(hWnd) ? SW_RESTORE : SW_MINIMIZE);
                return 0;
            }
            break;
        case WM_CLOSE:             // the loop saves the settings, then destroys the window
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// True while SteamVR's server process is running.
bool SteamVrConnected() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
        found = _wcsicmp(e.szExeFile, L"vrserver.exe") == 0;
    CloseHandle(snap);
    return found;
}

// Keeps the sensor list, the picked sensor and its picture up to date.
void UpdateCamera(AppState& app) {
    if (!g_icons[0].w) { CreateDeviceIcons(g_device, g_icons); std::copy(g_icons, g_icons + DEVICE_ICONS, app.icons);
        const DeviceIcon& h = g_icons[ICON_HEADSET]; Glass::SetHeadsetPicture((ImTextureID)(intptr_t)h.view, (float)h.h / h.w); }
    static const bool started = (Driver::Start(), true);
    (void)started;
    static const bool watching = (Driver::Watch(true), true);   // all the time, not only on the Status page
    (void)watching;
    app.driver_loaded = Driver::Read(app.driver);
    Driver::Headset(app.headset);
    Driver::Pairing(app.pairing);
    static Cv1Settings saved = [&] { Driver::GetSettings(app.headset_settings); return app.headset_settings; }();
    static ULONGLONG nextSave = 0;
    const Cv1Settings& s = app.headset_settings;
    if ((s.three_dof != saved.three_dof || s.always_worn != saved.always_worn || s.auto_ipd != saved.auto_ipd || s.ipd != saved.ipd
         || s.battery_percent != saved.battery_percent || s.battery_nimh != saved.battery_nimh || s.vibration != saved.vibration) && GetTickCount64() >= nextSave) {
        nextSave = GetTickCount64() + 200;
        Driver::SetSettings(saved = s);
    }
    static ULONGLONG nextLook = 0;
    static std::vector<std::wstring> known;
    if (GetTickCount64() >= nextLook) {
        nextLook = GetTickCount64() + 1000;
        std::vector<std::wstring> now = FindSensorPaths();
        if (now != known) {
            known = std::move(now);
            app.sensors = DescribeSensors(known);
            if (std::find(known.begin(), known.end(), app.sensor) == known.end()) app.sensor.clear();   // unplugged
        }
    }
    // Recalibrating needs every sensor for itself, so the picture is let go of meanwhile and comes back after.
    static bool start = false;
    app.room = Recalibration::Read();
    const auto busy = [](int state) { return state == ROOM_STARTING || state == ROOM_LOOKING || state == ROOM_ENDING; };
    if (app.recalibrate) {
        app.recalibrate = false;
        if (start) start = false;
        else if (busy(app.room.state)) Recalibration::Stop(false);
        else start = true;
    }
    if (start && g_camera.state() == SensorCam::State::Off) { Recalibration::Start(); start = false; app.room = Recalibration::Read(); }
    if (start) { app.room = {}; app.room.state = ROOM_STARTING; }
    const bool measuring = busy(app.room.state);
    // How it went stays there for a moment, and without a picture to show until one is chosen.
    static ULONGLONG ended = 0;
    if (measuring) ended = GetTickCount64();
    app.show_room = measuring || (app.room.state != ROOM_OFF && (app.sensor.empty() || GetTickCount64() - ended < 6000));
    g_camera.Track(app.show_tracking && !measuring);
    g_camera.Use(measuring ? std::wstring() : app.sensor);

    static std::vector<unsigned char> pixels;
    const SensorCam::State state = g_camera.state();
    if (!app.sensor.empty() && g_camera.TakeFrame(pixels)) {
        if (!g_cameraTex) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = SensorCam::kWidth; d.Height = SensorCam::kHeight;
            d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &g_cameraTex)))
                g_device->CreateShaderResourceView(g_cameraTex, nullptr, &g_cameraView);
        }
        if (g_cameraTex) g_context->UpdateSubresource(g_cameraTex, 0, nullptr, pixels.data(), SensorCam::kWidth * 4, 0);
        app.camera_picture = g_cameraView;
        app.found = g_camera.found();
    }
    if (app.sensor.empty() || state != SensorCam::State::Running) app.camera_picture = nullptr;

    app.track_note = g_camera.track_note();
    if (!app.camera_picture || !app.show_tracking) app.found.clear();

    if (app.show_room) app.camera_picture = nullptr;
    if (app.sensor.empty()) app.camera_note = "No sensor chosen";
    else if (state == SensorCam::State::Failed)
        app.camera_note = g_camera.error() + "\nClose Oculus and anything else using the sensor. Trying again...";
    else app.camera_note = "Starting the camera...";
}

void LoadEmbeddedFonts(ImGuiIO& io) {
    static const ImWchar kIconRanges[] = { 0x0020, 0x00FF, 0xF000, 0xF8FF, 0 };
    auto add = [&](const unsigned char* data, unsigned int size, float px, const ImWchar* ranges) {
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = false;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = false;
        return io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), (int)size, px, &cfg, ranges);
    };
    g_font_regular   = add(kFont_inter_medium,   kFont_inter_medium_size,   14.0f, nullptr);
    g_font_semibold  = add(kFont_inter_semibold, kFont_inter_semibold_size, 14.0f, nullptr);
    g_font_fa        = add(kFont_fa_solid,       kFont_fa_solid_size,       14.0f, kIconRanges);
    g_font_fa_brands = add(kFont_fa_brands,      kFont_fa_brands_size,      14.0f, kIconRanges);
    g_font_script    = add(kFont_sacramento,     kFont_sacramento_size,     34.0f, nullptr);
    Glass::SetIconFont(g_font_fa);
    Glass::SetIconFontBrands(g_font_fa_brands);
}

// Push the GlassConfig values into the Glass renderer globals.
void SyncGlassConfig(const AppState& app, Glass::Renderer& r) {
    const GlassConfig& c = app.glass;
    static int last_appearance = -1;
    if (c.appearance != last_appearance) {
        Glass::SetAppearance(c.appearance);
        last_appearance = c.appearance;
    }
    const float opacity = c.ui_reduce_transparency ? std::max(c.material_opacity, 0.92f) : c.material_opacity;
    const float saturation = c.ui_vibrant_colors ? c.material_saturation * 1.5f : c.material_saturation;
    Glass::SetGlobalMaterial(c.material_blur, opacity, saturation,
                             c.material_refraction, c.material_chroma, c.material_edge,
                             c.material_shadow);
    if (c.appearance == 1)
        Glass::SetInk(c.ui_increase_contrast ? IM_COL32(0, 0, 0, 255) : IM_COL32(24, 25, 30, 255),
                      c.ui_increase_contrast ? IM_COL32(50, 52, 60, 255) : IM_COL32(120, 123, 134, 255));
    else
        Glass::SetInk(c.ui_increase_contrast ? IM_COL32(255, 255, 255, 255) : IM_COL32(236, 237, 243, 255),
                      c.ui_increase_contrast ? IM_COL32(215, 217, 226, 255) : IM_COL32(151, 154, 168, 255));
    ImGui::GetStyle().Colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(Glass::InkColor());
    Glass::SetAccent(c.accent_r, c.accent_g, c.accent_b);
    float ws = c.ui_scale > 0.0f ? c.ui_scale : 1.0f;
    Glass::SetWidgetScale(ws);
    Glass::SetLiquidFlow(c.material_flow);
    Glass::SetSfxEnabled(c.fx_sound != 0);
    r.SetLights(c.light_angle, c.light_intensity, c.light_angle2, c.light_intensity2);

    Glass::GlassEdgeConfig e;
    e.fresnel_exp  = c.edge_fresnel_exp;
    e.bevel_scale  = c.edge_bevel_scale;
    e.lip          = c.edge_lip;
    e.specular_exp = c.edge_specular_exp;
    e.specular_amt = c.edge_specular_amt;
    e.front_amt    = c.edge_front_amt;
    e.back_amt     = c.edge_back_amt;
    e.sat_pop      = c.edge_sat_pop;
    e.bevel_tilt   = c.edge_bevel_tilt;
    e.light_height = c.edge_light_height;
    e.edge_shadow  = c.edge_shadow;
    e.cursor_size  = c.edge_cursor_size;
    e.cursor_glow  = c.edge_cursor_glow;
    e.sheen_amt    = c.edge_sheen;
    e.grain_amt    = c.edge_grain;
    e.ambient_rim  = c.edge_ambient_rim;
    e.front_spread = c.edge_front_spread;
    e.back_spread  = c.edge_back_spread;
    e.panel_br_spread = c.edge_panel_br_spread;
    e.panel_br_smooth = c.edge_panel_br_smooth;
    e.panel_rim_angle = c.edge_panel_rim_angle;
    e.tbl_fill        = c.edge_tbl_remove ? c.edge_tbl_fill : 0.0f;
    e.adapt_strength  = c.edge_adapt_on ? c.edge_adapt_strength : 0.0f;
    e.adapt_pivot     = c.edge_adapt_pivot;
    e.adapt_soft      = c.edge_adapt_soft;
    e.smooth_refraction = c.edge_smooth_refraction ? 1.0f : 0.0f;
    e.squircle_power  = c.edge_squircle_on ? c.edge_squircle_power : 2.0f;
    e.lens_amount     = c.edge_lens_amount;
    e.lens_power      = c.edge_lens_power;
    e.lens_a          = c.edge_lens_a;
    e.lens_b          = c.edge_lens_b;
    e.lens_c          = c.edge_lens_c;
    e.lens_d          = c.edge_lens_d;
    e.glow_weight     = c.edge_glow_weight;
    e.glow_phase      = c.edge_glow_phase;
    e.glow_edge0      = c.edge_glow_edge0;
    e.glow_edge1      = c.edge_glow_edge1;
    e.glow_bias       = c.edge_glow_bias;
    e.glow_anim       = c.edge_glow_anim;
    r.SetEdgeConfig(e);

    Glass::FlatStyle f;
    f.on = c.gui_mode == 0;
    f.light = c.appearance == 1;
    SimpleBackground(c.simple_color, f.light, f.base);
    f.accent[0] = c.accent_r; f.accent[1] = c.accent_g; f.accent[2] = c.accent_b;
    f.shading = c.simple_shading;
    f.speed = c.simple_speed;
    f.follow_mouse = c.simple_follow_mouse != 0;
    r.SetFlat(f);
}

int RunGui(HINSTANCE instance) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    AppState app;
    Updates::Start();
    glass::LoadConfig(app.glass);
    const int width = app.glass.window_width > 0 ? app.glass.window_width : 1000;
    const int height = app.glass.window_height > 0 ? app.glass.window_height : 760;
    // Reopen where it was last closed, or centred if that spot is no longer on a screen.
    int x = app.glass.window_x, y = app.glass.window_y;
    const POINT middle{ x + width / 2, y + height / 2 };
    if ((x == -1 && y == -1) || !MonitorFromPoint(middle, MONITOR_DEFAULTTONULL)) {
        x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    }

    DWORD exStyle = WS_EX_LAYERED | WS_EX_APPWINDOW;
    if (app.glass.always_on_top) exStyle |= WS_EX_TOPMOST;
    HWND hwnd = CreateWindowExW(
        exStyle, kWindowClass, kWindowTitle,
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
        x, y, width, height, nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        UnregisterClassW(kWindowClass, instance);
        CloseHandle(mutex);
        return 1;
    }
    ApplyLayeredStyle(hwnd);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(kWindowClass, instance);
        CloseHandle(mutex);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.ChildRounding = 0.0f;
    st.FrameRounding = 0.0f;
    st.PopupRounding = 12.0f;
    st.ScrollbarRounding = 9.0f;
    st.WindowPadding = ImVec2(0.0f, 0.0f);
    st.WindowBorderSize = 0.0f;
    st.ChildBorderSize = 0.0f;
    st.FrameBorderSize = 0.0f;
    st.PopupBorderSize = 0.0f;
    st.ScrollbarSize = 4.0f;
    st.Colors[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_PopupBg] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_Text] = ImVec4(0.925f, 0.929f, 0.953f, 1.0f);
    LoadEmbeddedFonts(io);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    g_drag_layer.Init(instance, g_device, g_context);

    // Glass frosted-glass renderer + live desktop backdrop.
    bool glassReady = g_glass_renderer.Init(g_device, g_context);
    if (glassReady) {
        Glass::g = &g_glass_renderer;
        g_backdrop_initialized = g_backdrop.Init(g_device, g_context, hwnd, g_drag_layer.hwnd());
        SyncGlassConfig(app, g_glass_renderer);
    }

    // INSERT hides the window to the taskbar and brings it back.
    RegisterHotKey(hwnd, kHotkeyId, 0, VK_INSERT);

    int lastOnTop = app.glass.always_on_top;

    POINT grab{};             // where on the window the drag started
    RECT dragRect{};          // where the dragged window is drawn
    ULONGLONG nextVrCheck = 0;
    bool done = false;
    while (!done) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (IsIconic(hwnd)) { g_dragging = false; g_drag_layer.Hide(); Sleep(30); continue; }

        if (GetTickCount64() >= nextVrCheck) {
            app.steamvr_connected = SteamVrConnected();
            if (!app.steamvr_connected) app.install_waits = false;
            nextVrCheck = GetTickCount64() + 2000;
        }

        if (g_swapChainOccluded && g_swapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            Sleep(10);
            continue;
        }
        g_swapChainOccluded = false;

        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            CleanupRenderTarget();
            g_swapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = g_resizeHeight = 0;
            CreateRenderTarget();
        }

        // A drag is drawn on the drag layer; the real window moves once, when it is dropped.
        if (g_dragging) {
            POINT c{}; GetCursorPos(&c);
            OffsetRect(&dragRect, c.x - grab.x - dragRect.left, c.y - grab.y - dragRect.top);
            if (!(GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) {
                g_dragging = false;
                SetWindowPos(hwnd, nullptr, dragRect.left, dragRect.top, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        RECT place{};             // where the window is drawn on screen (it has no border)
        if (g_dragging) place = dragRect; else GetWindowRect(hwnd, &place);

        if (app.glass.always_on_top != lastOnTop) {
            lastOnTop = app.glass.always_on_top;
            SetWindowPos(hwnd, lastOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }

        if (glassReady) SyncGlassConfig(app, g_glass_renderer);

        // The simple look does not use the desktop picture, so it is not captured.
        const bool simple = app.glass.gui_mode == 0;
        if (g_backdrop_initialized && !simple) {
            g_backdrop.SetArea(place);
            g_backdrop.FollowWindow();
            g_backdrop.Capture();
        }
        const bool useLiveBackdrop = !simple && g_backdrop_initialized && g_backdrop.hasFrame();

        RECT cr{}; GetClientRect(hwnd, &cr);
        const int cw = cr.right - cr.left, ch = cr.bottom - cr.top;
        const int origin_x = place.left - g_backdrop.originX();
        const int origin_y = place.top - g_backdrop.originY();
        if (glassReady) {
            g_glass_renderer.BeginFrame(cw, ch, origin_x, origin_y,
                                        g_backdrop.width(), g_backdrop.height(), io.MousePos);
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        if (g_dragging) io.AddMousePosEvent((float)grab.x, (float)grab.y);
        ImGui::NewFrame();

        UpdateCamera(app);
        if (glassReady) RenderApp(app);
        if (app.drag_started) {
            GetWindowRect(hwnd, &dragRect);
            GetCursorPos(&grab);
            grab.x -= dragRect.left; grab.y -= dragRect.top;
            g_dragging = g_drag_layer.ok();
            g_backdrop.RefreshAll();
        }

        ImGui::Render();
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, clear);
        {
            D3D11_VIEWPORT vp{};
            vp.Width = (float)cw; vp.Height = (float)ch;
            vp.MaxDepth = 1.0f;
            g_context->RSSetViewports(1, &vp);
        }
        if (glassReady) {
            ID3D11ShaderResourceView* backdropHeavy = useLiveBackdrop ? g_backdrop.heavySRV() : nullptr;
            ID3D11ShaderResourceView* backdropSoft  = useLiveBackdrop ? g_backdrop.softSRV()  : nullptr;
            g_glass_renderer.Render(backdropHeavy, backdropSoft);
        }
        // The page first, then popups on top of a blurred copy of it.
        ImDrawData* all = ImGui::GetDrawData();
        ImDrawData page = *all, popups = *all;
        auto keep = [](ImDrawData& d, bool wantPage) {
            ImVector<ImDrawList*> lists;
            d.TotalIdxCount = d.TotalVtxCount = 0;
            for (ImDrawList* l : d.CmdLists) {
                const bool isPage = l->_OwnerName && (strncmp(l->_OwnerName, "##root", 6) == 0 ||
                                                      strncmp(l->_OwnerName, "##Background", 12) == 0);
                if (isPage != wantPage) continue;
                lists.push_back(l);
                d.TotalIdxCount += l->IdxBuffer.Size; d.TotalVtxCount += l->VtxBuffer.Size;
            }
            d.CmdLists = lists; d.CmdListsCount = lists.Size;
        };
        keep(page, true); keep(popups, false);
        ImGui_ImplDX11_RenderDrawData(&page);
        if (glassReady && g_glass_renderer.HasOverlay()) {
            ID3D11Texture2D* back = nullptr;
            if (!simple && SUCCEEDED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) {
                g_backdrop.SetUIBlurSpread(2.0f + app.glass.popup_blur * 10.0f);
                g_backdrop.BlurUI(back, cw, ch);
                back->Release();
            }
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            D3D11_VIEWPORT vp{}; vp.Width = (float)cw; vp.Height = (float)ch; vp.MaxDepth = 1.0f;
            g_context->RSSetViewports(1, &vp);
            g_glass_renderer.RenderOverlay(g_backdrop.uiSRV());
        }
        ImGui_ImplDX11_RenderDrawData(&popups);

        HRESULT hr;
        if (g_dragging) {
            ID3D11Texture2D* back = nullptr;
            hr = g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
            if (SUCCEEDED(hr)) {
                const bool first = !g_drag_layer.shown();
                g_drag_layer.Show(app.glass.always_on_top != 0);
                hr = g_drag_layer.Present(back, cw, ch, place.left, place.top);
                back->Release();
                if (first) {      // the layer has the picture now, so empty the real window
                    g_context->ClearRenderTargetView(g_rtv, clear);
                    g_swapChain->Present(0, 0);
                }
            }
        } else {
            hr = g_swapChain->Present(1, 0);   // vsync
            if (g_drag_layer.shown()) { DwmFlush(); g_drag_layer.Hide(); }   // dropped
        }
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            break;
        }
        if (hr == DXGI_STATUS_OCCLUDED) g_swapChainOccluded = true;
    }

    RECT rc{};
    if (IsWindow(hwnd) && !IsIconic(hwnd) && GetWindowRect(hwnd, &rc)) {
        app.glass.window_x = rc.left;
        app.glass.window_y = rc.top;
        app.glass.window_width = rc.right - rc.left;
        app.glass.window_height = rc.bottom - rc.top;
    }
    glass::SaveConfig(app.glass);

    UnregisterHotKey(hwnd, kHotkeyId);
    Recalibration::Stop(true);
    g_camera.Shutdown();   // switches the camera off
    Driver::Stop();
    for (DeviceIcon& i : g_icons) if (i.view) { i.view->Release(); i.view = nullptr; }
    if (g_cameraView) { g_cameraView->Release(); g_cameraView = nullptr; }
    if (g_cameraTex) { g_cameraTex->Release(); g_cameraTex = nullptr; }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (glassReady) {
        g_backdrop.Shutdown();
        g_glass_renderer.Shutdown();
        Glass::g = nullptr;
    }
    g_drag_layer.Shutdown();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(kWindowClass, instance);
    CloseHandle(mutex);
    return 0;
}

} // namespace

int RunMeta(int argc, wchar_t** argv);   // meta.cpp

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (__argc >= 3 && !wcscmp(__wargv[1], L"--meta")) return RunMeta(__argc - 1, __wargv + 1);
    ImGui_ImplWin32_EnableDpiAwareness();
    return RunGui(instance);
}
