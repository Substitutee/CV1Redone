// video.cpp - asks NVIDIA's driver (nvapi64.dll, part of the graphics driver) for everything on its outputs.
#include "video.h"
#include <windows.h>
#include <map>
#include <vector>

namespace {

struct Output { UINT version, connector, id, flags; };                 // NV_GPU_DISPLAYIDS
struct Edid { UINT version; BYTE data[256]; UINT size, id, offset; };  // NV_EDID
constexpr UINT kOutput = sizeof(Output) | 3 << 16, kEdid = sizeof(Edid) | 3 << 16, kConnected = 1 << 6;

int (*g_outputs)(void*, Output*, UINT*) = nullptr;
int (*g_edid)(void*, UINT, Edid*) = nullptr;
void* g_cards[64]{};
UINT g_count = 0;

bool Start() {
    const HMODULE dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return false;
    const auto get = (void* (*)(UINT))GetProcAddress(dll, "nvapi_QueryInterface");
    if (!get) return false;
    const auto start = (int (*)())get(0x0150E828);
    const auto cards = (int (*)(void**, UINT*))get(0xE5AC921F);
    g_outputs = (decltype(g_outputs))get(0x785210A2);
    g_edid = (decltype(g_edid))get(0x37D32E69);
    return start && cards && g_outputs && g_edid && !start() && !cards(g_cards, &g_count) && g_count;
}

}  // namespace

int SeesHeadsetScreen() {
    static const bool ready = Start();
    if (!ready) return -1;
    static std::map<UINT, bool> known;   // reading who a screen is takes long, so once each time it is connected
    std::map<UINT, bool> now;
    bool found = false;
    for (UINT c = 0; c < g_count; ++c) {
        UINT n = 0;
        if (g_outputs(g_cards[c], nullptr, &n)) return -1;
        std::vector<Output> all(n, Output{ kOutput });
        if (n && g_outputs(g_cards[c], all.data(), &n)) return -1;
        for (UINT i = 0; i < n && i < all.size(); ++i) {
            if (!(all[i].flags & kConnected)) continue;
            const auto old = known.find(all[i].id);
            bool ours = old != known.end() && old->second;
            if (old == known.end()) {
                Edid e{ kEdid };
                if (g_edid(g_cards[c], all[i].id, &e)) continue;   // asked again next time
                ours = e.data[8] == 0x3E && e.data[9] == 0xD2;     // "OVR"
            }
            now[all[i].id] = ours;
            found |= ours;
        }
    }
    known = std::move(now);
    return found;
}
