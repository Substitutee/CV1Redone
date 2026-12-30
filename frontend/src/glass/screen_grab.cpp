#include <windows.h>
#include <magnification.h>
#include <wincodec.h>
#include <dwmapi.h>
#include "screen_grab.h"
#include <cstring>

#pragma warning(disable : 4995 4996)   // the image callback is marked deprecated but still works

namespace Glass {
namespace {

struct Target { std::vector<unsigned char>* out; int w, h; bool got; };
thread_local Target* t_target = nullptr;

BOOL CALLBACK OnImage(HWND, void* src, MAGIMAGEHEADER h, void*, MAGIMAGEHEADER, RECT, RECT, HRGN) {
    Target* t = t_target;
    if (!t || !src || h.format != GUID_WICPixelFormat32bppRGBA) return FALSE;
    if ((int)h.width != t->w || (int)h.height != t->h) return FALSE;
    const size_t row = (size_t)h.width * 4;
    t->out->resize(row * h.height);
    for (UINT y = 0; y < h.height; ++y)
        std::memcpy(t->out->data() + y * row, (const unsigned char*)src + h.offset + (size_t)y * h.stride, row);
    t->got = true;
    return TRUE;
}

}

void ScreenGrab::Start(std::vector<HWND> exclude) {
    Stop();
    quit_ = wanted_ = false;
    state_ = State::Ready;
    pixels_.clear();
    thread_ = std::thread(&ScreenGrab::Run, this, std::move(exclude));
}

void ScreenGrab::Stop() {
    if (!thread_.joinable()) return;
    { std::lock_guard<std::mutex> l(lock_); quit_ = true; }
    wake_.notify_one();
    thread_.join();
}

void ScreenGrab::Request(const RECT& area) {
    { std::lock_guard<std::mutex> l(lock_);
      if (state_ != State::Ready) return;
      area_ = area; wanted_ = true; state_ = State::Busy; }
    wake_.notify_one();
}

ScreenGrab::State ScreenGrab::Poll() {
    std::lock_guard<std::mutex> l(lock_);
    return state_;
}

void ScreenGrab::Run(std::vector<HWND> exclude) {
    const bool started = MagInitialize() != FALSE;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = inst; wc.lpszClassName = L"GlassGuiGrabHost";
    RegisterClassExW(&wc);
    // Never shown; it only has to exist for the magnifier control to live in.
    HWND host = started ? CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP,
                                          0, 0, 1, 1, nullptr, nullptr, inst, nullptr) : nullptr;
    HWND mag = nullptr;
    int magW = 0, magH = 0;
    RECT last{};
    for (;;) {
        RECT area;
        { std::unique_lock<std::mutex> l(lock_);
          wake_.wait(l, [&] { return quit_ || wanted_; });
          if (quit_) break;
          wanted_ = false; area = area_; }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);

        const int w = area.right - area.left, h = area.bottom - area.top;
        if (host && (!mag || w != magW || h != magH)) {
            // The control crashes inside Windows if it is resized after use, so make a new one.
            if (mag) DestroyWindow(mag);
            mag = CreateWindowExW(0, WC_MAGNIFIERW, L"", WS_CHILD | WS_VISIBLE, 0, 0, w, h, host, nullptr, inst, nullptr);
            magW = w; magH = h;
            if (mag && (!MagSetWindowFilterList(mag, MW_FILTERMODE_EXCLUDE, (int)exclude.size(), exclude.data()) ||
                        !MagSetImageScalingCallback(mag, &OnImage))) {
                DestroyWindow(mag);
                mag = nullptr;
            }
        }
        Target t{ &pixels_, w, h, false };
        t_target = &t;
        bool ok = mag && MagSetWindowSource(mag, area) && t.got;   // calls OnImage before returning
        if (ok && !EqualRect(&area, &last)) {
            // The first picture after the area moves can still show the old spot, which made
            // the glass jump while dragging. Throw it away and take another.
            DwmFlush();
            t.got = false;
            ok = MagSetWindowSource(mag, area) && t.got;
        }
        last = area;
        t_target = nullptr;
        std::lock_guard<std::mutex> l(lock_);
        state_ = ok ? State::Ready : State::Failed;
    }
    if (host) DestroyWindow(host);   // takes the control with it
    if (started) MagUninitialize();
}

}
