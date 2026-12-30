// pack.cpp - the one-file CV1 Redone. "Pack.bat" lets it put all files behind a copy of itself; started like that, it unpacks
// them to %LOCALAPPDATA%\CV1 Redone and starts the app there. They have to stay in a folder: SteamVR loads the driver from it.
// Settings, pairing, sensor places and recordings are never packed, and are left alone when a newer one is unpacked.
#include <windows.h>
#include <compressapi.h>
#include <shellapi.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace {
constexpr char kMagic[8] = { 'C', 'V', '1', 'P', 'A', 'C', 'K', '1' };
struct Tail { uint64_t packed, full, sum; char magic[8]; };   // the last bytes of the file

// What goes in; a folder means everything in it.
const wchar_t* const kFiles[] = {
    L"CV1 Redone.exe",
    L"driver\\redone\\cv1.dll",
    L"driver\\redone\\third_party\\freetouch\\LICENSE",
    L"driver\\redone\\sensortrackingcheck.dll",
    L"driver\\redone\\steamvr\\driver.vrdrivermanifest",
    L"driver\\redone\\steamvr\\bin\\win64\\driver_cv1.dll",
    L"driver\\redone\\steamvr\\resources\\driver.vrresources",
    L"driver\\redone\\steamvr\\resources\\rendermodels",
    L"driver\\meta\\sensor",
};

std::string Read(const fs::path& p) { std::ifstream f(p, std::ios::binary); return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() }; }
bool Write(const fs::path& p, const char* data, size_t size) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data, (std::streamsize)size);
    f.close();
    return !f.fail();
}
uint64_t Sum(const std::string& s) { uint64_t h = 14695981039346656037ull; for (const unsigned char c : s) h = (h ^ c) * 1099511628211ull; return h; }
fs::path Self() { wchar_t p[2048]{}; GetModuleFileNameW(nullptr, p, 2048); return p; }
void Put(std::string& s, uint32_t v) { s.append((const char*)&v, 4); }
int Say(const std::wstring& text) { MessageBoxW(nullptr, text.c_str(), L"CV1 Redone", MB_ICONWARNING | MB_SETFOREGROUND); return 1; }

int Pack(const fs::path& from, const fs::path& to) {
    std::string all;
    int count = 0;
    auto add = [&](const fs::path& p) {
        const std::string name = fs::relative(p, from).u8string(), data = Read(p);
        if (data.empty() || data.size() != fs::file_size(p)) return false;
        Put(all, (uint32_t)name.size()); all += name;
        Put(all, (uint32_t)data.size()); all += data;
        ++count;
        return true;
    };
    for (const wchar_t* name : kFiles) {
        const fs::path p = from / name;
        bool good = fs::exists(p);
        if (good && fs::is_directory(p)) { for (const auto& f : fs::recursive_directory_iterator(p)) if (f.is_regular_file()) good = add(f.path()) && good; }
        else if (good) good = add(p);
        if (!good) { wprintf(L"Missing or not readable: %ls\n", p.c_str()); return 1; }
    }
    COMPRESSOR_HANDLE c = nullptr;
    SIZE_T size = 0;
    std::string packed;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &c)) return 1;
    Compress(c, all.data(), all.size(), nullptr, 0, &size);
    packed.resize(size);
    const bool good = Compress(c, all.data(), all.size(), packed.data(), packed.size(), &size) != FALSE;
    CloseCompressor(c);
    if (!good) { wprintf(L"Could not compress (error %lu)\n", GetLastError()); return 1; }
    packed.resize(size);
    Tail t{ packed.size(), all.size(), Sum(packed) };
    std::memcpy(t.magic, kMagic, 8);
    std::string out = Read(Self()) + packed;
    out.append((const char*)&t, sizeof(t));
    if (!Write(to, out.data(), out.size())) { wprintf(L"Could not write %ls\n", to.c_str()); return 1; }
    wprintf(L"%d files, %.1f MB -> %ls, %.1f MB\n", count, all.size() / 1e6, to.filename().c_str(), out.size() / 1e6);
    return 0;
}

// A file in use can be moved out of the way, just not written over.
bool Replace(const fs::path& p, const char* data, size_t size) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    const fs::path fresh = p.wstring() + L".new", old = p.wstring() + L".old";
    fs::remove(old, e);
    if (!Write(fresh, data, size)) return false;
    if (MoveFileExW(fresh.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    return MoveFileExW(p.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) && MoveFileExW(fresh.c_str(), p.c_str(), 0);
}

int Start(const fs::path& to, bool open) {
    const std::string self = Read(Self());
    Tail t{};
    if (self.size() < sizeof(t)) return Say(L"This file is damaged.");
    std::memcpy(&t, self.data() + self.size() - sizeof(t), sizeof(t));
    if (std::memcmp(t.magic, kMagic, 8) || t.packed > self.size() - sizeof(t) || t.full > (1u << 30)) return Say(L"This file is damaged. Download or copy it again.");
    const std::string packed = self.substr(self.size() - sizeof(t) - (size_t)t.packed, (size_t)t.packed);
    if (Sum(packed) != t.sum) return Say(L"This file is damaged. Download or copy it again.");
    std::string all((size_t)t.full, '\0');
    DECOMPRESSOR_HANDLE d = nullptr;
    SIZE_T size = 0;
    const bool good = CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &d) && Decompress(d, packed.data(), packed.size(), all.data(), all.size(), &size) && size == all.size();
    if (d) CloseDecompressor(d);
    if (!good) return Say(L"Could not unpack.");

    struct File { fs::path path; const char* data; uint32_t size; };
    std::vector<File> files;
    size_t at = 0;
    auto number = [&](uint32_t& v) { if (at + 4 > all.size()) return false; std::memcpy(&v, all.data() + at, 4); at += 4; return at + v <= all.size(); };
    while (at < all.size()) {
        uint32_t n = 0, s = 0;
        if (!number(n)) return Say(L"This file is damaged.");
        const std::string name = all.substr(at, n); at += n;
        if (!number(s) || name.find("..") != std::string::npos || name.find(':') != std::string::npos) return Say(L"This file is damaged.");
        files.push_back({ to / fs::u8path(name), all.data() + at, s }); at += s;
    }
    bool same = true;   // already unpacked?
    for (const File& f : files) { std::error_code e; same = same && fs::file_size(f.path, e) == f.size && !e && !std::memcmp(Read(f.path).data(), f.data, f.size); }
    if (!same) {
        if (const HANDLE open_ = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\CV1RedoneSingleInstance")) {
            CloseHandle(open_);
            if (open) return Say(L"CV1 Redone is open. Close it, then start this again to update it.");
        }
        for (const File& f : files) if (!Replace(f.path, f.data, f.size)) return Say(L"Could not write\n" + f.path.wstring() + L"\n\nClose SteamVR and CV1 Redone and try again.");
    }
    if (open && (INT_PTR)ShellExecuteW(nullptr, L"open", files[0].path.c_str(), nullptr, to.c_str(), SW_SHOWNORMAL) <= 32) return Say(L"Could not start\n" + files[0].path.wstring());
    return 0;
}
}  // namespace

// Without anything: unpack and start. "--pack <main folder> <new file>" packs; "--unpack <folder>" only unpacks, there.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int n = 0;
    wchar_t** a = CommandLineToArgvW(GetCommandLineW(), &n);
    try {
        if (n == 4 && !wcscmp(a[1], L"--pack")) {
            if (AttachConsole(ATTACH_PARENT_PROCESS)) { FILE* f; freopen_s(&f, "CONOUT$", "w", stdout); }
            return Pack(a[2], a[3]);
        }
        if (n == 3 && !wcscmp(a[1], L"--unpack")) return Start(a[2], false);
        wchar_t local[MAX_PATH]{};
        if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) return Say(L"Windows did not say where to put it.");
        return Start(fs::path(local) / L"CV1 Redone", true);
    } catch (const std::exception&) { return Say(L"Something went wrong while unpacking."); }
}
