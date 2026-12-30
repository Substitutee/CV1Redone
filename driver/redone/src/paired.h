// paired.h - which Touch are paired with which headset. The headset has no list of them; the Touch keep the headset's
// address. But only those paired with it are heard, so each one that is heard is asked for its serial number, and that is
// written down here, for each headset. There can be any number of them, but only one left and one right work at a time:
// which hand a Touch is for was set in the factory, and the headset hears two that are the same as one.
#pragma once
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

struct PairedList {
    struct Headset {
        std::string serial;
        std::vector<std::string> touch[2];   // left, right: serial numbers, the one used last first. "?" while none is known
    };
    std::wstring path;
    std::vector<Headset> headsets;      // the last one used first

    void Load(const std::wstring& file) {
        path = file;
        headsets.clear();
        std::ifstream f(path.c_str());
        for (std::string line; std::getline(f, line);) {
            std::istringstream words(line);
            Headset h;
            std::string side[2];             // such as A,B or - for none
            if (!(words >> h.serial >> side[0] >> side[1])) continue;
            for (int t = 0; t < 2; ++t) {
                std::istringstream all(side[t]);
                for (std::string one; std::getline(all, one, ',');) if (!one.empty() && one != "-") h.touch[t].push_back(one);
            }
            headsets.push_back(h);
        }
    }
    // This headset is the one in use now.
    void Use(const std::string& serial) {
        if (serial.empty() || (!headsets.empty() && headsets[0].serial == serial)) return;
        Headset now{ serial, {} };
        for (size_t i = 0; i < headsets.size(); ++i) if (headsets[i].serial == serial) { now = headsets[i]; headsets.erase(headsets.begin() + i); break; }
        headsets.insert(headsets.begin(), now);
        Save();
    }
    std::vector<std::string> Get(int touch) const { return headsets.empty() ? std::vector<std::string>() : headsets[0].touch[touch]; }
    // Without a serial number: there is one, whichever it is.
    void Add(int touch, const std::string& serial = {}) {
        if (headsets.empty()) return;
        std::vector<std::string>& known = headsets[0].touch[touch];
        if (serial.empty() ? !known.empty() : !known.empty() && known[0] == serial) return;
        if (!serial.empty())   // it belongs to one headset at a time
            for (Headset& h : headsets) h.touch[touch].erase(std::remove_if(h.touch[touch].begin(), h.touch[touch].end(),
                [&](const std::string& s) { return s == serial || (&h == &headsets[0] && s == "?"); }), h.touch[touch].end());
        known.insert(known.begin(), serial.empty() ? "?" : serial);
        Save();
    }

    void Save() const {
        const std::wstring fresh = path + L".new";   // so a crash cannot leave half a file
        {
            std::ofstream f(fresh.c_str());
            for (const Headset& h : headsets) {
                f << h.serial;
                for (const auto& side : h.touch) {
                    f << ' ' << (side.empty() ? "-" : side[0]);
                    for (size_t i = 1; i < side.size(); ++i) f << ',' << side[i];
                }
                f << '\n';
            }
            if (!f.good()) return;
        }
        MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
};
