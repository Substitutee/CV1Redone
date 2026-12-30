// tape.h - writes down everything a session's tracking is made from, so it can be played through the tracker again. For
// finding faults: only if there is a file "record" next to the settings. Two whole sessions are kept, some 11 GB an
// hour. It only stops to leave 20 GB of the disk free.
#pragma once
#include <windows.h>
#include <share.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class Tape {
public:
    ~Tape() { Close(); }
    void Open(const std::wstring& folder) {
        Close();
        if (GetFileAttributesW((folder + L"record").c_str()) == INVALID_FILE_ATTRIBUTES) return;
        const std::wstring now = folder + L"session.bin", before = folder + L"session_before.bin";
        MoveFileExW(now.c_str(), before.c_str(), MOVEFILE_REPLACE_EXISTING);
        file_ = _wfsopen(now.c_str(), L"wb", _SH_DENYWR);   // others may read it meanwhile
        if (!file_) return;
        ULARGE_INTEGER room{};
        left_ = GetDiskFreeSpaceExW(folder.c_str(), &room, nullptr, nullptr) ? (long long)room.QuadPart - 20000000000 : 0;
        quit_ = false;
        writer_ = std::thread([this] { Write(); });
        on_ = true;
    }
    void Close() {
        if (!file_) return;
        { std::lock_guard<std::mutex> l(lock_); on_ = false; quit_ = true; }
        some_.notify_one();
        writer_.join();
        std::fclose(file_);
        file_ = nullptr;
        full_.clear();
    }
    bool on() const { return on_; }
    // kind and which: what it is and of whom. t: this computer's clock, in seconds.
    void Put(char kind, int which, double t, const void* data, size_t size) {
        std::lock_guard<std::mutex> l(lock_);
        if (!on_) return;
        const uint32_t n = (uint32_t)size;
        if (left_ < (long long)size || full_.size() > 64000000) { if (left_ < (long long)size) on_ = false; return; }   // the disk is too slow: rather a gap than a hold up
        left_ -= size + 14;
        const size_t at = full_.size();
        full_.resize(at + 14 + size);
        uint8_t* o = full_.data() + at;
        o[0] = (uint8_t)kind; o[1] = (uint8_t)which;
        std::memcpy(o + 2, &t, 8); std::memcpy(o + 10, &n, 4); std::memcpy(o + 14, data, size);
        some_.notify_one();
    }
    // Only what is around bright spots: rows of 8 lines with something at least as bright as a light.
    void Picture(int which, double t, const uint8_t* gray, int wide, int high) {
        if (!on_) return;
        std::vector<uint8_t> o;
        for (int top = 0; top < high; top += 8) {
            bool light = false;
            for (int i = top * wide; i < (top + 8) * wide && !light; i += 8) {
                uint64_t v; std::memcpy(&v, gray + i, 8);
                if (v & 0xE0E0E0E0E0E0E0E0ull) for (int k = 0; k < 8; ++k) light |= gray[i + k] >= 48;
            }
            if (!light) continue;
            for (int y = top; y < top + 8; ++y) {
                const uint8_t* row = gray + y * wide;
                for (int x = 0; x < wide;) {
                    if (x + 8 <= wide) { uint64_t v; std::memcpy(&v, row + x, 8); if (!(v & 0xF0F0F0F0F0F0F0F0ull)) { x += 8; continue; } }
                    if (row[x] < 24) { ++x; continue; }
                    int e = x;
                    while (e < wide && row[e] >= 24) ++e;
                    const uint16_t head[3] = { (uint16_t)y, (uint16_t)x, (uint16_t)(e - x) };
                    const size_t at = o.size();
                    o.resize(at + 6 + (e - x));
                    std::memcpy(&o[at], head, 6); std::memcpy(&o[at + 6], row + x, e - x);
                    x = e;
                }
            }
        }
        Put('P', which, t, o.data(), o.size());
    }
private:
    void Write() {
        std::vector<uint8_t> now;
        for (;;) {
            bool last;
            {
                std::unique_lock<std::mutex> l(lock_);
                some_.wait(l, [&] { return quit_ || full_.size() > 1000000; });
                now.clear(); now.swap(full_); last = quit_;
            }
            std::fwrite(now.data(), 1, now.size(), file_);
            if (last) return;
        }
    }
    std::FILE* file_ = nullptr;
    std::atomic<bool> on_{ false };
    bool quit_ = false;
    long long left_ = 0;
    std::vector<uint8_t> full_;
    std::mutex lock_;
    std::condition_variable some_;
    std::thread writer_;
};
