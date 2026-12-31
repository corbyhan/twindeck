#include "netprobe.h"
#include <condition_variable>
#include <thread>

static bool AskShare(const std::wstring &root) {
    if (GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    switch (GetLastError()) { // the server answered, even if it said no
    case ERROR_ACCESS_DENIED:
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return true;
    }
    return false;
}

namespace {
struct Share {
    bool asking = false, ok = false;
    u64 answered = 0; // tick of the last answer, 0 = none yet
};
struct Probes {
    std::mutex m;
    std::condition_variable cv;
    std::unordered_map<std::wstring, Share> shares;
    bool (*ask)(const std::wstring &) = AskShare;
};
}

static Probes &P() {
    static Probes *p = new Probes; // never freed: a probe can outlive main()
    return *p;
}

void NetProbeSetForTest(bool (*probe)(const std::wstring &)) { P().ask = probe; }

std::wstring RemoteRoot(const std::wstring &path) {
    std::wstring p = path;
    if (p.compare(0, 4, L"\\\\?\\") == 0) {
        if (_wcsnicmp(p.c_str() + 4, L"UNC\\", 4) == 0) p = L"\\\\" + p.substr(8);
        else p = p.substr(4);
    }
    if (p.compare(0, 4, L"\\\\.\\") == 0) return L"";
    if (p.compare(0, 2, L"\\\\") == 0) {
        size_t share = p.find(L'\\', 2);
        size_t end = share == std::wstring::npos ? share : p.find(L'\\', share + 1);
        std::wstring root = ToLower(p.substr(0, end));
        if (root.back() != L'\\') root += L'\\';
        return root;
    }
    if (p.size() >= 2 && p[1] == L':') {
        wchar_t root[4] = {p[0], L':', L'\\', 0};
        if (GetDriveTypeW(root) == DRIVE_REMOTE) return ToLower(root);
    }
    return L"";
}

bool PathReady(const std::wstring &path, DWORD waitMs) {
    std::wstring root = RemoteRoot(path);
    if (root.empty()) return true;
    const u64 kFresh = 3000;
    Probes &p = P();
    std::unique_lock<std::mutex> lk(p.m);
    Share &s = p.shares[root]; // stays valid: entries are never removed
    if (s.asking) return false;
    if (s.answered && GetTickCount64() - s.answered < kFresh) return s.ok;
    s.asking = true;
    // a thread of its own: a dead share would hold a pool thread for the whole time-out
    std::thread([&p, &s, root] {
        bool ok = p.ask(root);
        std::lock_guard<std::mutex> g(p.m);
        s.ok = ok;
        s.answered = GetTickCount64();
        s.asking = false;
        p.cv.notify_all();
    }).detach();
    p.cv.wait_for(lk, std::chrono::milliseconds(waitMs), [&] { return !s.asking; });
    return !s.asking && s.ok;
}
