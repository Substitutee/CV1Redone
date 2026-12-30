// Included by touch.cpp to use the same factory calibration reader as headset Touches.
#include <freetouch/freetouch.h>
#include <memory>

namespace {
struct ReceiverPage {
    Cv1Receiver info;
    ULONGLONG updated, request;
    unsigned target;
    int offTouch; // zero for pairing
};
ReceiverPage* page = nullptr;
HANDLE mapping = nullptr, guard = nullptr, finish = nullptr, priority = nullptr;
std::thread service;
constexpr wchar_t kPriority[] = L"Local\\CV1RedoneFreeTouchDriver1";

bool LockReceiver() {
    if (!page || !guard) return false;
    DWORD r = WaitForSingleObject(guard, 10);
    return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
}
bool DriverOwnsReceiver() {
    Handle active(OpenEventW(SYNCHRONIZE, FALSE, kPriority));
    return active.ok();
}
int FreeSlot(const Cv1Receiver& state) {
    for (int i = 0; i < kReceiverSlots; ++i) if (!state.side[i]) return i;
    return -1;
}
} // namespace

void Cv1FreeTouchV2(Cv1Receiver* out, bool pair) {
    *out = {};
    if (!LockReceiver()) return;
    const auto now = GetTickCount64();
    if (now - page->updated < 1500) {
        *out = page->info;
        if (pair && out->ready && !out->pairing && !page->request) {
            page->offTouch = 0;
            page->target = out->chip;
            page->request = now;
        }
        if (!page->offTouch && page->request && now - page->request < 1000) out->pairing = true;
    }
    if (now - page->request >= 1000) page->request = 0;
    ReleaseMutex(guard);
}

void Cv1FreeTouchOff(unsigned chip, int touch) {
    if (touch < 2 || touch >= kTrackedTouches || !LockReceiver()) return;
    const auto now = GetTickCount64();
    const int slot = (touch - 2) / 2;
    const auto& info = page->info;
    if (!page->request && now - page->updated < 600 && chip == info.chip &&
        info.CanTurnOff(slot) && touch == 2 * slot + info.side[slot]) {
        page->target = chip;
        page->offTouch = touch;
        page->request = now;
    }
    ReleaseMutex(guard);
}

void TouchLink::TurnOff(int touch) {
    if (touch < 0 || touch >= kTrackedTouches) return;
    if (touch < 2) { turn_off_[touch] = true; return; }
    const auto state = now(touch);
    if (state.canPowerOff) Cv1FreeTouchOff(state.receiver, touch);
}

// One receiver owner at a time. The app yields the port to SteamVR between pairing windows.
struct ReceiverSession {
    TouchLink* link;
    freetouch_port* usb;
    Cv1Receiver info{};
    std::wstring file;
    ULONGLONG last[kReceiverSlots]{}, deadline = 0, nextAsk = 0, sleepUntil = 0;
    int pending = -1, cursor = 0;
    int shutdownSlot = -1, attempts = 0;
    ULONGLONG sendAt = 0;
    bool identified = false, writable = true;
    static bool Serial(const char* text) {
        for (int n = 0; n < 14; ++n) {
            char c = text[n];
            if (!(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9')) return false;
        }
        return true;
    }
    struct Device {
        TouchBattery battery;
        ULONGLONG identityDue = 0, voltageDue = 0;
        TouchReader reader;
        FactoryText factory;
        unsigned arg = 0;
        bool sent = false;
    } device[kReceiverSlots];

    ReceiverSession(TouchLink* owner, freetouch_port* port, const char* name) : link(owner), usb(port) {
        strncpy_s(info.port, name, _TRUNCATE);
    }
    void Note(const char* note) { strncpy_s(info.note, note, _TRUNCATE); }
    void Save() {
        if (file.empty() || !writable) return;
        std::wstring tmp = file + L".new";
        std::ofstream out(tmp.c_str());
        for (auto side : info.side) out << unsigned(side) << '\n';
        for (const auto& id : info.serial) out << (id[0] ? id : "-") << '\n';
        out.close();
        if (!out || !MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            writable = false;
            Note("Could not save FreeTouch slots");
        }
    }
    void Identify(unsigned chip) {
        if (identified) return;
        identified = true;
        info.chip = chip;
        const auto path = SettingsPath();
        file = path.substr(0, path.find_last_of(L'\\') + 1) + L"freetouch-" + std::to_wstring(chip) + L".txt";
        std::ifstream in(file.c_str());
        if (in) {
            unsigned savedSide[kReceiverSlots]{};
            for (int i = 0; i < kReceiverSlots; ++i) {
                auto& side = info.side[i];
                unsigned saved;
                if (!(in >> saved) || saved > 3) { writable = false; Note("Check FreeTouch slot file"); return; }
                savedSide[i] = saved;
                if (!side) side = (BYTE)saved;
            }
            // Older files contain only the four hand assignments.
            for (int i = 0; i < kReceiverSlots; ++i) {
                std::string id;
                if (!(in >> id)) break;
                if (info.side[i] >= 2 && savedSide[i] == info.side[i] && id.size() == 14 && Serial(id.c_str()))
                    strcpy_s(info.serial[i], id.c_str());
            }
        } else if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES) {
            writable = false; Note("Cannot read FreeTouch slots"); return;
        }
        if (std::any_of(std::begin(last), std::end(last), [](auto t){return t != 0;})) Save();
    }
    void Pair(ULONGLONG now) {
        if (info.pairing || !info.ready || !writable) return;
        pending = FreeSlot(info);
        if (pending < 0) { Note("All four FreeTouch slots are occupied"); return; }
        constexpr uint16_t offset[] = {1000, 1250, 1500, 750};
        uint8_t cmd[4];
        const int size = (int)freetouch_cmd_pair(cmd, offset[pending]);
        if (freetouch_port_write(usb, cmd, size) != size) {
            pending = -1; Note("FreeTouch pairing request failed"); return;
        }
        info.pairing = true;
        deadline = now + 70000;
        Note("FreeTouch: hold Menu + Y (left) or Oculus + B (right)");
    }
    void Result(unsigned result) {
        if (!info.pairing || result == FREETOUCH_PAIRING_STARTED) return;
        info.pairing = false;
        if (result == FREETOUCH_PAIRING_PAIRED) {
            Note("Paired with FreeTouch. Press a button to connect");
            if (!info.side[pending]) info.side[pending] = 1; // reserved until the first input identifies the hand
            Save();
        } else Note(result == FREETOUCH_PAIRING_TIMED_OUT ? "FreeTouch pairing timed out" : "FreeTouch pairing failed");
        pending = -1;
    }
    void Clear(int i) {
        if (!last[i]) return;
        if (shutdownSlot == i) { shutdownSlot = -1; sleepUntil = 0; Note(""); }
        last[i] = 0;
        info.live[i] = false;
        info.mv[i] = 0;
        device[i] = {};
        if (!link) return;
        int t = 2 * i + info.side[i];
        { std::lock_guard<std::mutex> l(link->lock_); link->now_[t] = {}; link->input_[t] = {}; }
        if (link->on_input) link->on_input(t);
        link->headset_.tracker().HandGone(t);
    }
    void Input(const freetouch_input& in, ULONGLONG now) {
        if (!in.slot || in.slot > kReceiverSlots || (in.session != 2 && in.session != 3)) return;
        uint32_t tick;
        memcpy(&tick, in.report, sizeof(tick));
        if (!tick) return;
        const int i = in.slot - 1;
        if (info.side[i] != in.session) {
            Clear(i);
            if (info.side[i] == 1) Note("Paired with FreeTouch");
            info.serial[i][0] = 0;
            info.side[i] = in.session;
            Save();
        }
        info.live[i] = true;
        last[i] = now;
        if (!link || !identified) return;
        int t = i * 2 + in.session;
        BYTE msg[28] = { in.session };
        memcpy(msg + 1, in.report, sizeof(in.report));
        auto& d = device[i];
        d.reader.Take(msg);
        bool changed;
        {
            std::lock_guard<std::mutex> l(link->lock_);
            auto& state = link->now_[t];
            if (state.serial.empty()) state.serial = "FreeTouch-" + std::to_string(info.chip) + "-" + std::to_string(in.slot) + (in.session == 2 ? "-L" : "-R");
            state.state = shutdownSlot == i ? CV1_TOUCH_ENDING : CV1_TOUCH_AWAKE;
            state.mv = info.mv[i];
            state.receiver = info.chip;
            if (d.reader.moving) state.moved = now;
            changed = !(d.reader.now == link->input_[t]);
            if (changed) link->input_[t] = d.reader.now;
        }
        if (changed && link->on_input) link->on_input(t);
        if (d.factory.done) {
            link->headset_.tracker().HandSays(t, msg);
            if (link->on_move) link->on_move(t);
        }
    }
    void Poll(ULONGLONG now) {
        if (!identified || info.pairing || now < sleepUntil || now < nextAsk) return;
        for (int n = 0; n < kReceiverSlots; ++n) {
            int i = cursor++ % kReceiverSlots;
            auto& d = device[i];
            if (!last[i]) continue;
            // Interleave identity and voltage reads with factory blocks. These also run
            // in the standalone app, where there is no SteamVR tracking link.
            if (now >= d.identityDue || (now >= d.voltageDue && d.battery.Due(now, true, false, last[i]))) {
                const bool identity = now >= d.identityDue;
                BYTE cmd[11];
                const auto size = freetouch_cmd_read(cmd, identity ? 0x88 : 0x0e, info.side[i], 0);
                freetouch_port_write(usb, cmd, size);
                if (identity) d.identityDue = now + 1500;
                else d.voltageDue = now + 1000;
                nextAsk = now + 35;
                break;
            }
            if (!link || d.factory.done) continue;
            if (!d.sent) {
                // Request the next factory block. Only the matching reply advances the reader.
                const int at = d.factory.file.empty() ? 0x1bf0 : !d.factory.size ? 0 : (int)d.factory.text.size() + 4;
                int count = at == 0x1bf0 ? 16 : at == 0 ? 20 : (std::min)(20, d.factory.size - at + 4);
                d.arg = unsigned(at) | unsigned(count) << 16;
            }
            BYTE cmd[11];
            const auto size = freetouch_cmd_read(cmd, 0x0a, info.side[i], d.arg);
            d.sent = freetouch_port_write(usb, cmd, size) == (int)size;
            nextAsk = now + 35;
            break;
        }
    }
    void Reply(const freetouch_reply& r, ULONGLONG now) {
        if (!r.slot || r.slot > kReceiverSlots || r.length < 9 || r.length > sizeof(r.frame)) return;
        const int i = r.slot - 1;
        auto& d = device[i];
        if (!last[i] || r.frame[2] != info.side[i] || now - last[i] > 600) return;
        // FreeTouch keeps the five-byte radio header. The same data starts at
        // offset three in the headset HID reply (TouchSerial and TouchVoltage).
        if (r.frame[3] == 0x88) {
            if (r.length < 28 || r.frame[9] != info.side[i]) return;
            const char* id = (const char*)r.frame + 14;
            if (!Serial(id)) return;
            d.identityDue = now + 60000;
            // Re-pairing may move the same serial to another reply slot.
            // Only a fresh device reply can retire an offline duplicate.
            bool changed = memcmp(info.serial[i], id, 14) != 0;
            for (int j = 0; j < kReceiverSlots; ++j) {
                if (j == i || info.live[j] || info.side[j] != info.side[i] || memcmp(info.serial[j], id, 14)) continue;
                info.side[j] = 0;
                info.serial[j][0] = 0;
                changed = true;
            }
            if (changed) {
                memcpy(info.serial[i], id, 14);
                info.serial[i][14] = 0;
                Save();
            }
            return;
        }
        if (r.frame[3] == 0x0e) {
            if (r.frame[7] || r.frame[8]) return;
            const int mv = r.frame[5] | r.frame[6] << 8;
            d.battery.Said(now, mv, true);
            info.mv[i] = d.battery.mv;
            return;
        }
        if (!link || r.frame[3] != 0x0a || !d.sent || memcmp(&d.arg, r.frame+5, 4) || r.length < 9 + (d.arg >> 16)) return;
        d.sent = false;
        TouchScale scale;
        if (!d.factory.Step(now, scale, [&](int at, int count, char* out) {
            if ((unsigned(at) | unsigned(count) << 16) != d.arg) return false;
            memcpy(out, r.frame + 9, count);
            return true;
        })) return;
        TouchBody body;
        if (body.Read(d.factory.text)) link->headset_.tracker().HandHere(i*2 + info.side[i], body);
        d.reader.Use(scale);
    }
    void StepShutdown(ULONGLONG now) {
        if (shutdownSlot < 0) return;
        if (!info.live[shutdownSlot] || !info.CanTurnOff(shutdownSlot) || now >= sleepUntil) {
            Note(!info.live[shutdownSlot] ? "" : "FreeTouch shutdown not confirmed");
            shutdownSlot = -1;
            sleepUntil = 0;
            return;
        }
        if (now < sendAt || attempts >= 2) return;
        uint8_t cmd[2];
        const int size = (int)freetouch_cmd_sleep(cmd);
        if (freetouch_port_write(usb, cmd, size) != size) {
            Note("FreeTouch power-off request failed");
            shutdownSlot = -1;
            sleepUntil = 0;
            return;
        }
        ++attempts;
        sendAt = now + 4000;
    }
    void Update(ULONGLONG now) {
        for (int i = 0; i < kReceiverSlots; ++i) if (last[i] && now - last[i] > 600) Clear(i);
        StepShutdown(now);
        if (info.pairing && now >= deadline) Result(FREETOUCH_PAIRING_TIMED_OUT);
        if (!LockReceiver()) return;
        const bool requested = page->request && GetTickCount64() - page->request < 1000 &&
                               page->target == info.chip && now >= sleepUntil;
        const int touch = page->offTouch;
        page->request = 0;
        page->updated = now;
        page->info = info;
        page->info.turningOff = shutdownSlot >= 0;
        if (now < sleepUntil || requested) page->info.ready = false;
        ReleaseMutex(guard);
        if (requested && !touch) Pair(now);
        if (requested && touch >= 2 && touch < kTrackedTouches) {
            const int slot = (touch - 2) / 2;
            if (info.CanTurnOff(slot) && touch == 2 * slot + info.side[slot]) {
                // Let outstanding radio reads drain. Keep receiving input throughout
                // shutdown and stop requesting identity, voltage and calibration.
                shutdownSlot = slot;
                attempts = 0;
                sendAt = now + 600;
                sleepUntil = now + 100000;
                Note("Turning off FreeTouch controller...");
            }
        }
        if (link) {
            std::lock_guard<std::mutex> l(link->lock_);
            for (int i = 0; i < kReceiverSlots; ++i) if (info.live[i])
                link->now_[2 * i + info.side[i]].canPowerOff = now >= sleepUntil && info.CanTurnOff(i);
        }
    }
};

namespace {
void RunReceiver(TouchLink* link) {
    do {
        if (!link && DriverOwnsReceiver()) continue;
        std::string name = ReceiverPort();
        if (name.empty()) continue;
        std::unique_ptr<freetouch_port, decltype(&freetouch_port_close)> usb(freetouch_port_open(name.c_str()), freetouch_port_close);
        if (!usb) continue;
        auto session = std::make_unique<ReceiverSession>(link, usb.get(), name.c_str());
        auto& s = *session;
        freetouch_parser parser{};
        freetouch_parser_init(&parser);
        ULONGLONG check = 0, update = 0, heard = GetTickCount64(), clock = 0;
        bool identity = false;
        while (WaitForSingleObject(finish, 0) == WAIT_TIMEOUT) {
            size_t room;
            auto* bytes = freetouch_parser_space(&parser, &room);
            int got = freetouch_port_read(usb.get(), bytes, room, 30);
            if (got < 0) break;
            freetouch_parser_filled(&parser, got);
            ULONGLONG now = GetTickCount64();
            for (;;) {
                freetouch_input input{};
                freetouch_status status{};
                freetouch_reply reply{};
                auto kind = freetouch_parser_next(&parser, &input, &status, &reply);
                if (kind == FREETOUCH_RECORD_NONE) break;
                if (kind == FREETOUCH_RECORD_STATUS) {
                    heard = now;
                    if (status.code == FREETOUCH_STATUS_FIRMWARE && (status.a & 65535) >= 0x301) s.Identify(status.b);
                    if (status.code == FREETOUCH_STATUS_IDENTITY) identity = parser.have_key;
                    if (status.code == FREETOUCH_STATUS_POLL_CLOCK) clock = now;
                    if (status.code == FREETOUCH_STATUS_PAIRING) s.Result(status.a);
                }
                if (kind == FREETOUCH_RECORD_INPUT) { heard = now; s.Input(input, now); }
                if (kind == FREETOUCH_RECORD_REPLY) s.Reply(reply, now);
            }
            if (!s.info.pairing && now - heard > 7000) break;
            if (now >= check && !s.info.pairing) {
                if (!link && DriverOwnsReceiver()) break;
                check = now + 250;
            }
            s.info.ready = identity && s.identified && clock && now - clock < 1200 && s.writable;
            if (now >= update) { s.Update(now); update = now + 35; }
            s.Poll(now);
        }
        for (int i = 0; i < kReceiverSlots; ++i) s.Clear(i);
        if (LockReceiver()) { *page = {}; ReleaseMutex(guard); }
    } while (WaitForSingleObject(finish, 500) == WAIT_TIMEOUT);
}
}

void StartReceiver(TouchLink* link) {
    if (!kFreeTouchEnabled || finish) return;
    guard = CreateMutexW(nullptr, FALSE, L"Local\\CV1RedoneReceiverLock3");
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(ReceiverPage), L"Local\\CV1RedoneReceiver3");
    if (mapping) page = (ReceiverPage*)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ReceiverPage));
    finish = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!guard || !page || !finish) { StopReceiver(); return; }
    if (link) priority = CreateEventW(nullptr, TRUE, TRUE, kPriority);
    service = std::thread(RunReceiver, link);
}
void StopReceiver() {
    if (finish) SetEvent(finish);
    if (service.joinable()) service.join();
    if (page) UnmapViewOfFile(page);
    page = nullptr;
    for (HANDLE* h : {&priority, &finish, &mapping, &guard}) if (*h) { CloseHandle(*h); *h = nullptr; }
}
