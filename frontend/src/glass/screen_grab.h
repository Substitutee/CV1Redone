// screen_grab.h - reads the desktop as it looks without our own window on it.
// Uses the Windows Magnification API, so the window itself stays visible to
// screenshots and screen sharing. Runs on its own thread: a grab takes several
// milliseconds and must not hold up the interface.
#pragma once
#include <windows.h>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace Glass {

class ScreenGrab {
public:
    enum class State { Busy, Ready, Failed };
    ~ScreenGrab() { Stop(); }
    void Start(std::vector<HWND> exclude);   // windows to leave out
    void Stop();
    void Request(const RECT& area);          // screen coordinates; ignored while busy
    State Poll();                            // Ready: read area()/pixels(), then Request again
    const RECT& area() const { return area_; }
    const std::vector<unsigned char>& pixels() const { return pixels_; }   // BGRA, tightly packed

private:
    void Run(std::vector<HWND> exclude);
    std::thread thread_;
    std::mutex lock_;
    std::condition_variable wake_;
    bool quit_ = false, wanted_ = false;
    State state_ = State::Ready;
    RECT area_{};
    std::vector<unsigned char> pixels_;
};

}
