// sensor.h - one Rift CV1 sensor, through Meta's own driver (OCUSBVID): starts it, takes its pictures, stops it.
// Used by the app and by everything that tracks. Include <initguid.h> before this in one file of each program.
#pragma once
#include "cv1.h"
#include <cmath>
#include <windows.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <wincodec.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using Bytes = std::vector<BYTE>;

constexpr GUID kSensorInterface = { 0x0b6cce76, 0x2100, 0x4c02, { 0x91, 0x9e, 0x01, 0x55, 0x5e, 0xcb, 0xa6, 0x65 } };

constexpr DWORD kIoControl = 0x230008;   // control request: entity, selector, request, u16 length, data
constexpr DWORD kIoProbe   = 0x23000C;   // stream format: selector, request, 2 pad bytes, 26-byte struct
constexpr DWORD kIoAlt     = 0x230010;   // streaming alternate setting: 1 byte
constexpr DWORD kIoFrame   = 0x23003A;   // one whole picture; pixels start at byte 0x1000
constexpr DWORD kHeader    = 0x1000;
constexpr int kSensorWidth = 1280, kSensorHeight = 960;
constexpr DWORD kPixels    = kSensorWidth * kSensorHeight;
constexpr DWORD kBufSize   = kPixels + 0x2020;   // what Oculus itself asks for
constexpr DWORD kPayload   = 16384;
constexpr int   kExposureLines = 400;            // of 997 per picture
constexpr int   kRequests  = 4;
constexpr WORD  kLine      = 1388;               // clock ticks per picture line: 52 pictures a second

// On USB 2 the sensor sends JPEG, as 240 strips of 640 x 8 pixels that can each be read alone. When a picture is
// more than the cable can carry, some strips arrive broken. Every strip is checked before decoding; a broken one is
// filled from the last picture. Only the brightness is used.
class Jpeg {
public:
    Jpeg() {
        com_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_));
        gray_.resize(kPixels); before_.resize(kPixels); color_.resize(kPixels);   // the colour half is always empty
    }
    ~Jpeg() {
        if (factory_) factory_->Release();
        if (com_) CoUninitialize();
    }
    Jpeg(const Jpeg&) = delete;
    Jpeg& operator=(const Jpeg&) = delete;

    // The pixels, or null if it is no picture at all. broken = how many strips had to be filled.
    const BYTE* Decode(const BYTE* sent, DWORD sentSize, int& broken) {
        if (!factory_ || !Repair(sent, sentSize)) return nullptr;
        broken = (int)std::count(good_.begin(), good_.end(), false);
        BYTE* data = fixed_.data();
        const DWORD size = (DWORD)fixed_.size();
        gray_.swap(before_);
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICPlanarBitmapSourceTransform* planes = nullptr;
        UINT w = kSensorWidth, h = kSensorHeight;
        const WICPixelFormatGUID kinds[2] = { GUID_WICPixelFormat8bppY, GUID_WICPixelFormat16bppCbCr };
        WICBitmapPlaneDescription about[2]{};
        BOOL can = FALSE;
        const bool ok = SUCCEEDED(factory_->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory(data, size)) &&
            SUCCEEDED(factory_->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->QueryInterface(&planes)) &&
            SUCCEEDED(planes->DoesSupportTransform(&w, &h, WICBitmapTransformRotate0, WICPlanarOptionsDefault, kinds, about, 2, &can)) &&
            can && w == kSensorWidth && h == kSensorHeight && about[1].Width * 2 * about[1].Height <= color_.size() && [&] {
                WICBitmapPlane out[2] = { { kinds[0], gray_.data(), w, (UINT)gray_.size() },
                                          { kinds[1], color_.data(), about[1].Width * 2, (UINT)color_.size() } };
                return SUCCEEDED(planes->CopyPixels(nullptr, w, h, WICBitmapTransformRotate0, WICPlanarOptionsDefault, out, 2));
            }();
        if (planes) planes->Release();
        if (frame) frame->Release();
        if (decoder) decoder->Release();
        if (stream) stream->Release();
        if (!ok) return nullptr;
        for (int n = 0; n < kStrips; ++n) {
            if (good_[n]) continue;
            for (int row = 0; row < 8; ++row) {
                const size_t at = (size_t)(n / 2 * 8 + row) * w + n % 2 * 640;
                std::memcpy(&gray_[at], &before_[at], 640);
            }
        }
        return gray_.data();
    }
private:
    static constexpr int kStrips = 240, kGroups = 40;   // a group is 2 brightness and 2 colour blocks
    struct Table { std::vector<WORD> look = std::vector<WORD>(65536); };   // next 16 bits -> length << 8 | symbol

    void ReadTable(const BYTE* p) {
        Table& t = tables_[p[0] >> 4 & 1][p[0] & 1];
        std::fill(t.look.begin(), t.look.end(), (WORD)0);
        const BYTE* symbol = p + 17;
        unsigned code = 0;
        for (int length = 1; length <= 16; ++length, code <<= 1)
            for (int k = 0; k < p[length]; ++k, ++code, ++symbol) {
                const unsigned from = code << (16 - length), to = from + (1u << (16 - length));
                for (unsigned c = from; c < to && c < 65536; ++c) t.look[c] = (WORD)(length << 8 | *symbol);
            }
    }

    // Reads a strip through: it is whole if it ends exactly where its data ends.
    bool Whole(const BYTE* p, const BYTE* end) const {
        unsigned long long bits = 0;
        int have = 0, extra = 0;   // extra = made-up bits past the end
        auto fill = [&] {
            while (have <= 48) {
                BYTE b = 0xFF;
                if (p < end) { b = *p++; if (b == 0xFF && p < end) ++p; }   // FF is sent as FF 00
                else extra += 8;
                bits = bits << 8 | b;
                have += 8;
            }
        };
        for (int block = 0; block < kGroups * 4; ++block) {
            const int color = block % 4 >= 2;
            for (int k = 0; k < 64;) {
                fill();
                const WORD hit = tables_[k > 0][color].look[(bits >> (have - 16)) & 0xFFFF];
                if (!hit) return false;
                have -= hit >> 8;
                const int skip = hit >> 4 & 15, size = hit & 15;
                have -= size;
                if (k == 0) { ++k; continue; }
                if (!size && skip != 15) break;   // the rest of the block is empty
                k += skip + 1;
                if (k > 64) return false;
            }
            if (have < extra) return false;
        }
        return have - extra < 8 && p == end;
    }

    // Copies the picture with every broken strip replaced by an empty one, so the rest stays in place.
    bool Repair(const BYTE* d, DWORD size) {
        if (size < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
        DWORD at = 2;
        bool tables = false;
        for (;;) {
            if (at + 4 > size || d[at] != 0xFF) return false;
            const BYTE kind = d[at + 1];
            const DWORD length = (DWORD)d[at + 2] << 8 | d[at + 3], next = at + 2 + length;
            if (length < 2 || next > size) return false;
            if (kind == 0xC4) {
                if (length < 19) return false;
                DWORD symbols = 0;
                for (int k = 1; k <= 16; ++k) symbols += d[at + 4 + k];
                if (length < 19 + symbols) return false;
                ReadTable(d + at + 4);
                tables = true;
            }
            if (kind == 0xDD && (d[at + 4] << 8 | d[at + 5]) != kGroups) return false;
            at = next;
            if (kind == 0xDA) break;
        }
        if (!tables) return false;

        std::array<std::pair<const BYTE*, const BYTE*>, kStrips> strips{};
        good_.assign(kStrips, false);
        const BYTE *p = d + at, *from = p, *end = d + size;
        for (int n = 0; n < kStrips;) {
            const BYTE* mark = p;   // the next marker, or the end
            while (mark + 1 < end && !(mark[0] == 0xFF && mark[1] != 0)) ++mark;
            const bool last = mark + 1 >= end || mark[1] < 0xD0 || mark[1] > 0xD7;
            if (last) n = kStrips - 1;   // whatever is missing before the end is lost
            else n += ((mark[1] - 0xD0) - n % 8 + 8) % 8;   // markers count 0 to 7: a jump means lost strips
            if (n < kStrips) { strips[n] = { from, mark }; good_[n] = Whole(from, mark); }
            if (last) break;
            ++n;
            from = p = mark + 2;
        }
        fixed_.assign(d, d + at);
        for (int n = 0; n < kStrips; ++n) {
            if (good_[n]) fixed_.insert(fixed_.end(), strips[n].first, strips[n].second);
            else for (int k = 0; k < 20; ++k) {   // two empty groups, 20 times
                static const BYTE empty[5] = { 0x28, 0xA0, 0x02, 0x8A, 0x00 };
                fixed_.insert(fixed_.end(), empty, empty + 5);
            }
            fixed_.push_back(0xFF);
            fixed_.push_back(n + 1 < kStrips ? (BYTE)(0xD0 + n % 8) : (BYTE)0xD9);
        }
        return true;
    }

    Table tables_[2][2];        // [later values][colour]
    Bytes fixed_;
    std::vector<bool> good_;
    bool com_ = false;
    IWICImagingFactory* factory_ = nullptr;
    Bytes gray_, before_, color_;
};

struct SensorError : std::runtime_error {
    int where;     // CV1_... for the driver
    DWORD code;    // Windows' error
    SensorError(const std::string& what, int w, DWORD c) : std::runtime_error(what), where(w), code(c) {}
};

[[noreturn]] inline void Fail(const char* what, int where = CV1_REQUEST) {
    const DWORD code = GetLastError();
    throw SensorError(std::string(what) + " (Windows error " + std::to_string(code) + ")", where, code);
}

// Takes out pixels that are always lit (a worn chip has hundreds) and pinholes in glaring spots. A real light, however far
// away, is spread over its neighbours too.
inline void Clean(BYTE* p) {
    constexpr int w = kSensorWidth;
    for (int y = 1; y < (int)kSensorHeight - 1; ++y) for (int x = 1; x < w - 1; ++x) {
        const int i = y * w + x;
        if (!(i & 7) && x + 8 < w) {   // mostly dark: eight at a time
            uint64_t eight;
            std::memcpy(&eight, p + i, 8);
            if (!(eight & 0xF0F0F0F0F0F0F0F0ull)) { x += 7; continue; }
        }
        const int v = p[i];
        if (v < 16) continue;
        const int side = std::max({ p[i - 1], p[i + 1], p[i - w], p[i + w] }), low = std::min({ p[i - 1], p[i + 1], p[i - w], p[i + w] });
        if (v > 3 * side + 8) p[i] = (BYTE)side;
        else if (v * 2 < low) p[i] = (BYTE)low;
    }
}

// One open sensor. Used by one thread only.
class Device {
public:
    explicit Device(const std::wstring& path) {
        h_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) Fail("The sensor would not open", CV1_OPEN);
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~Device() {
        // Every request has to finish before its buffer is freed.
        CancelIoEx(h_, nullptr);
        for (Request& r : requests_) {
            DWORD got = 0;
            if (r.pending) GetOverlappedResult(h_, &r.ov, &got, TRUE);
            if (r.ov.hEvent) CloseHandle(r.ov.hEvent);
        }
        if (event_) CloseHandle(event_);
        CloseHandle(h_);
    }
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    void SetAlt(BYTE alt) { Io(kIoAlt, { alt }, 0); }

    void Start() {
        WakeBridge();
        Bytes probe(26, 0);     // format 1, picture type 4, 52 pictures a second
        probe[2] = 1; probe[3] = 4;
        Put32(probe, 4, 192000); Put32(probe, 18, kPixels); Put32(probe, 22, kPayload);
        SetProbe(1, probe);
        Bytes offer = Io(kIoProbe, ProbeRequest(1, 0x81), 26);
        DWORD interval = 0;
        std::memcpy(&interval, &offer[4], 4);
        if (interval > 1000000) {   // on USB 2 it offers only 8 of these a second: take JPEG instead
            jpeg_ = std::make_unique<Jpeg>();
            probe[2] = 2; probe[3] = 2;
            Put32(probe, 4, 185185); Put32(probe, 22, 3072);
            SetProbe(1, probe);
            offer = Io(kIoProbe, ProbeRequest(1, 0x81), 26);
        }
        SetProbe(2, offer);
        SetAlt(jpeg_ ? 3 : 2);
        for (Request& r : requests_) {
            r.buf.resize(kBufSize);
            r.ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            Submit(r);
        }
        if (jpeg_) Sleep(250);   // it does not answer right after the stream opens
        SetupCamera();
    }

    // Puts the camera chip back as it was found, with its streaming switched off, and closes the stream.
    void Stop() {
        try {
            for (size_t i = original_.size(); i-- > 0;) {
                const auto [reg, val] = original_[i];
                WriteReg(reg, reg == 0x301A ? (WORD)(val & ~(1 << 2)) : val);
            }
        } catch (const SensorError&) {}   // unplugged: it resets itself anyway
        try { SetAlt(0); } catch (const SensorError&) {}
    }

    // The pixels of the next picture, or null if none came in time. Valid until Release().
    const BYTE* Next(DWORD timeout, bool newest = true, bool linear = false) {
        // Too slow for all of them: straight to the newest. An old one would only hold up the next.
        while (newest && requests_[(turn_ + 1) % kRequests].pending && WaitForSingleObject(requests_[(turn_ + 1) % kRequests].ov.hEvent, 0) == WAIT_OBJECT_0) {
            DWORD skipped = 0;
            requests_[turn_].pending = false;
            if (!GetOverlappedResult(h_, &requests_[turn_].ov, &skipped, FALSE)) Fail("The picture stopped");
            Release();
        }
        Request& r = requests_[turn_];
        const bool waited = WaitForSingleObject(r.ov.hEvent, 0) != WAIT_OBJECT_0;
        if (waited && WaitForSingleObject(r.ov.hEvent, timeout) != WAIT_OBJECT_0) return nullptr;
        DWORD got = 0;
        r.pending = false;
        if (!GetOverlappedResult(h_, &r.ov, &got, FALSE)) Fail("The picture stopped");
        came_ = CameAt(r.buf.data(), got, waited);
        const BYTE* gray = nullptr;
        bool damaged = false;
        if (!jpeg_) { if (got >= kHeader + kPixels) gray = r.buf.data() + kHeader; }
        else if (got > kHeader) {
            int broken = 0;
            gray = jpeg_->Decode(r.buf.data() + kHeader, got - kHeader, broken);
            const ULONGLONG now = GetTickCount64();
            damaged_ = std::max(0, damaged_ + (gray && !broken ? -1 : 2));
            if (damaged_ > 24 && !timed_ && exposure_ > 40) {   // a darker picture is smaller; slowing down makes it worse
                exposure_ = (WORD)(exposure_ * 3 / 4);
                WriteReg(0x3012, exposure_);
                damaged_ = 0;
            }
            if (gray && broken <= kFewBroken) whole_ = now;
            else {
                damaged = true;
                if (now - whole_ < 500) gray = nullptr;   // skip it, unless there is nothing better
            }
            if (gray) {   // makes up for the lower gain
                bright_.resize(kPixels);
                // Calibration needs both levels of the blink code, including bright cores.
                if (linear) std::memcpy(bright_.data(), gray, kPixels);
                else for (DWORD i = 0; i < kPixels; ++i) bright_[i] = (BYTE)std::min(255, gray[i] * 2);
                Clean(bright_.data());
                gray = bright_.data();
            }
        }
        ++(damaged ? tally_.damaged : gray ? tally_.complete : tally_.cut_off);
        if (!gray) Release();
        return gray;
    }

    // When the picture Next gave came in, in seconds on QueryPerformanceCounter's clock. Not when we got round to it: unpacking
    // takes longer the busier the PC is.
    double came() const { return came_; }

    struct Tally { int complete = 0, cut_off = 0, damaged = 0; };
    Tally TakeTally() { return std::exchange(tally_, {}); }   // since the last time
    double PicturesPerSecond() const { return 52.0 * kLine / line_; }
    void Release() {
        Submit(requests_[turn_]);
        turn_ = (turn_ + 1) % kRequests;
    }

    // Only the viewer asks for more light. Level zero restores the free-running settings from SetupCamera.
    bool Compressed() const { return jpeg_ != nullptr; }
    void PreviewLight(int level) {
        if (timed_) return;
        exposure_ = level ? 980 : (WORD)(kExposureLines * kLine / line_);
        WriteReg(0x3012, exposure_);
        // Increase exposure before gain. Keep USB 2 one gain step lower to limit JPEG noise.
        WriteReg(0x30B0, (WORD)((jpeg_ ? 0x0480 : 0x0490) + std::max(0, level - 1) * 0x10));
    }

    // Recognising works best with what Oculus uses: a very short picture taken at the moment the headset's
    // lights flash. The sensor's radio hears the flashes once it knows the headset's id.
    void Synced(const BYTE id[5]) {
        Radio({ 0x40, 0x10, id[0], id[1], id[2], id[3], id[4] });
        Radio({ 0x50, 0x11, 0xF4, 0x01, 0, 0, 0x67, 0xFF, 0xFF, 0xFF });
        Radio({ 0x61, 0x12 }); Radio({ 0x71, 0x85 }); Radio({ 0x81, 0x86 });
        timed_ = true;
        WriteReg(0x300C, kLine); WriteReg(0x3012, 26); WriteReg(0x3014, 646);
        WriteReg(0x301A, (WORD)((ReadReg(0x301A) | 1 << 11 | 1 << 8) & ~(1 << 2)));
    }
    void Free() {
        timed_ = false;
        WriteReg(0x300C, line_); WriteReg(0x3012, exposure_);
        for (auto [reg, val] : original_) if (reg == 0x3014) WriteReg(0x3014, val);
        WriteReg(0x301A, (WORD)((ReadReg(0x301A) | 1 << 2) & ~(1 << 8)));
    }

    // The lens calibration stored in the sensor.
    Bytes LensData() {
        const Bytes turn = GetCur(10, 1);
        SetCur(11, { turn[0], 0x41, 3, 1, 0, 0x01, 0xD0, 0x00, 0, 128, 0, 0, 0, 0, 0, 0 });
        Bytes data = GetCur(12, 128);
        SetCur(10, turn);
        return data;
    }

    WORD ReadReg(WORD reg) {
        SetCur(2, { 0x86, 0x20, (BYTE)(reg >> 8), (BYTE)reg, 0, 0 });
        const Bytes r = GetCur(2, 3);
        return (WORD)(r[2] << 8 | r[1]);
    }

private:
    // Windows notes the millisecond a picture came in, at byte 6 of its header, on a clock that started at another moment.
    double CameAt(const BYTE* header, DWORD got, bool waited) {
        LARGE_INTEGER t, second;
        QueryPerformanceCounter(&t);
        QueryPerformanceFrequency(&second);
        const double now = (double)t.QuadPart / second.QuadPart, ms = now * 1000;
        if (got < 10) return now;
        uint32_t stamp;
        std::memcpy(&stamp, header + 6, 4);
        const double ahead = (int32_t)((uint32_t)(uint64_t)ms - stamp) + (ms - std::floor(ms));
        // The quickest one says how far apart the clocks are. The slow rise is for when they drift; only from pictures that were
        // waited for, as one that lay around says nothing about the clocks.
        if (!stamped_ || std::fabs(ahead - ahead_) > 1000) { ahead_ = ahead; stamped_ = true; }
        ahead_ = std::min(ahead_ + (waited ? 0.002 : 0), ahead);
        return now - (ahead - ahead_) / 1000;
    }
    double came_ = 0, ahead_ = 0;
    bool stamped_ = false;

    struct Request { OVERLAPPED ov{}; Bytes buf; bool pending = false; };

    static void Put32(Bytes& b, size_t at, DWORD v) { std::memcpy(&b[at], &v, 4); }

    Bytes Io(DWORD code, Bytes in, DWORD outLen) {
        Bytes out(outLen);
        OVERLAPPED ov{};
        ov.hEvent = event_;
        ResetEvent(event_);
        DWORD got = 0;
        if (!DeviceIoControl(h_, code, in.data(), (DWORD)in.size(), outLen ? out.data() : nullptr, outLen, nullptr, &ov) &&
            GetLastError() != ERROR_IO_PENDING) Fail("The sensor refused a request");
        if (WaitForSingleObject(event_, 2000) != WAIT_OBJECT_0) CancelIoEx(h_, &ov);
        if (!GetOverlappedResult(h_, &ov, &got, TRUE)) Fail("The sensor did not answer", CV1_ANSWER);
        std::fill(out.begin() + std::min<size_t>(got, out.size()), out.end(), (BYTE)0);
        return out;
    }

    static Bytes ProbeRequest(BYTE selector, BYTE request) {
        Bytes b(30, 0);
        b[0] = selector; b[1] = request;
        return b;
    }
    void SetProbe(BYTE selector, const Bytes& data) {
        Bytes b = ProbeRequest(selector, 1);
        std::copy(data.begin(), data.end(), b.begin() + 4);
        Io(kIoProbe, b, 0);
    }
    void SetCur(BYTE selector, const Bytes& data) {
        Bytes b{ 4, selector, 1, (BYTE)data.size(), 0 };
        b.insert(b.end(), data.begin(), data.end());
        if (b.size() < 7) b.resize(7);   // the driver refuses anything shorter
        Io(kIoControl, b, 0);
    }
    Bytes GetCur(BYTE selector, BYTE length) { return Io(kIoControl, { 4, selector, 0x81, length, 0, 0, 0 }, length); }

    void Radio(Bytes message) {
        message.resize(127);
        BYTE sum = 0;
        for (BYTE b : message) sum = (BYTE)(sum - b);
        message[126] = sum;
        auto next = [&](BYTE way) { SetCur(11, { 0, way, 0x80, 1, 0, 0, 0, 0, 0, 127, 0, 0, 0, 0, 0, 0 }); };
        next(0x81); SetCur(12, message);
        next(0x41); GetCur(12, 127);
        next(0x81); SetCur(12, Bytes(127, 0));
        next(0x41); GetCur(12, 127);
    }

    void ReadBridge(BYTE reg) { SetCur(3, { 0x82, 0xF0, reg, 0 }); GetCur(3, 3); }
    void WriteBridge(BYTE reg, BYTE val) { SetCur(3, { 0x02, 0xF0, reg, val }); GetCur(3, 4); }
    void WakeBridge() {
        SetCur(3, { 0xA0, 0x03, 0, 0 });
        GetCur(3, 4);
        ReadBridge(0x5A); WriteBridge(0x5A, 0x01); ReadBridge(0x5A);
        ReadBridge(0x18); WriteBridge(0x18, 0x0F);
        ReadBridge(0x17); WriteBridge(0x17, 0xED); WriteBridge(0x17, 0xEC);
        WriteBridge(0x18, 0x0E); ReadBridge(0x14);
    }

    void WriteReg(WORD reg, WORD val) {
        const bool known = std::any_of(original_.begin(), original_.end(), [&](auto& o) { return o.first == reg; });
        if (!known) original_.push_back({ reg, ReadReg(reg) });
        SetCur(2, { 0x06, 0x20, (BYTE)(reg >> 8), (BYTE)reg, (BYTE)(val >> 8), (BYTE)val });
        GetCur(2, 64);
    }

    void SetupCamera() {
        for (int i = 0, missed = 0; i < 10; ++i) {   // wait for the chip to answer
            try { if (ReadReg(0x3000) == 0x2406) break; } catch (const SensorError&) { if (++missed == 3) throw; }
            Sleep(5);
        }
        WriteReg(0x3064, (WORD)(ReadReg(0x3064) & ~0x0180));   // no metadata rows
        WriteReg(0x301E, 0);         // black level
        WriteReg(0x3032, 0);         // no binning
        WriteReg(0x305E, 0x20);      // digital gain 1x
        WriteReg(0x3002, 0); WriteReg(0x3006, kSensorHeight - 1);
        WriteReg(0x3004, 0); WriteReg(0x3008, kSensorWidth - 1);
        WriteReg(0x30B0, jpeg_ ? 0x0480 : 0x0490);   // analog gain 2x; on USB 2 only 1x, as the noise would break the JPEG
        WriteReg(0x300A, 997);
        if (jpeg_) line_ = kLine * 3 / 2;   // fewer pictures a second, each with the same light
        exposure_ = (WORD)(kExposureLines * kLine / line_);
        WriteReg(0x300C, line_); WriteReg(0x3012, exposure_);
        // Streaming on, external trigger off. (Oculus instead waits for a radio pulse per picture.)
        WriteReg(0x301A, (WORD)((ReadReg(0x301A) | 1 << 2) & ~(1 << 8)));
    }

    void Submit(Request& r) {
        ResetEvent(r.ov.hEvent);
        if (!DeviceIoControl(h_, kIoFrame, nullptr, 0, r.buf.data(), kBufSize, nullptr, &r.ov) &&
            GetLastError() != ERROR_IO_PENDING) Fail("The picture stopped");
        r.pending = true;
    }

    HANDLE h_ = INVALID_HANDLE_VALUE, event_ = nullptr;
    Request requests_[kRequests];
    int turn_ = 0;
    static constexpr int kFewBroken = 24;    // of 240 strips: more would look odd when something moves
    std::unique_ptr<Jpeg> jpeg_;             // only on USB 2
    Bytes bright_;
    WORD line_ = kLine, exposure_ = kExposureLines;
    bool timed_ = false;                     // the headset sets the pace
    int damaged_ = 0;
    Tally tally_;
    ULONGLONG whole_ = 0;                    // when the last good picture came
    std::vector<std::pair<WORD, WORD>> original_;   // camera registers as they were found
};

// The serial number is the last part of the USB device's name, one level above the camera interface.
inline std::string Serial(const std::wstring& path) {
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    ULONG size = sizeof(id);
    DEVPROPTYPE type = 0;
    DEVINST dev = 0, parent = 0;
    if (CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId, &type, (PBYTE)id, &size, 0) != CR_SUCCESS ||
        CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
        CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS ||
        CM_Get_Device_IDW(parent, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return {};
    std::string s;
    if (const wchar_t* last = wcsrchr(id, L'\\'))
        for (++last; *last; ++last) s += *last < 128 ? (char)*last : '?';
    return s.find('&') == std::string::npos ? s : std::string();   // with '&' Windows made it up
}

// Paths of the sensors plugged in right now. Cheap enough to call every second or two.
inline std::vector<std::wstring> FindSensorPaths() {
    std::vector<std::wstring> found;
    ULONG n = 0;
    GUID guid = kSensorInterface;
    if (CM_Get_Device_Interface_List_SizeW(&n, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || n < 2)
        return found;
    std::wstring all(n, L'\0');
    if (CM_Get_Device_Interface_ListW(&guid, nullptr, all.data(), n, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
        return found;
    for (const wchar_t* p = all.c_str(); *p; p += wcslen(p) + 1) {
        std::wstring low(p);
        CharLowerW(low.data());
        if (low.find(L"vid_2833&pid_0211") != std::wstring::npos) found.push_back(p);
    }
    return found;
}
