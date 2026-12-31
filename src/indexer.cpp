#include "indexer.h"
#include "nameindex.h"
#include "i18n.h"
#include <shlobj.h>
#include <winioctl.h>
#include <condition_variable>
#include <map>
#include <thread>

static const u64 kReleaseAfter = 5 * 60 * 1000;
static const i64 kSaveAfter = 4 << 20; // journal bytes behind; Windows keeps some 32 MB before it drops the oldest

namespace {
struct Volume {
    std::mutex m; // guards idx and used
    std::unique_ptr<NameIndex> idx;
    u64 used = 0;
    std::wstring root, file;
    std::atomic<bool> building{false}, failed{false};
    std::atomic<u64> count{0};
};
struct Service {
    std::mutex m; // guards volumes and dir, and goes with cv
    std::condition_variable cv;
    std::map<wchar_t, std::unique_ptr<Volume>> volumes; // never removed while running
    std::wstring dir;
    std::atomic<bool> enabled{false}, quit{false}, stop{false}; // stop: quit or switched off, ends work under way
    HANDLE thread = nullptr;
};
}

static Service &S() {
    static Service *s = new Service; // never freed: the thread may outlive main()
    return *s;
}

static bool OnUsb(wchar_t letter) {
    wchar_t vol[] = {L'\\', L'\\', L'.', L'\\', letter, L':', 0};
    HANDLE h = CreateFileW(vol, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY q = {};
    q.PropertyId = StorageDeviceProperty;
    BYTE buf[1024] = {};
    DWORD n = 0;
    bool usb = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf, sizeof(buf), &n, nullptr) &&
               ((STORAGE_DEVICE_DESCRIPTOR *)buf)->BusType == BusTypeUsb;
    CloseHandle(h);
    return usb;
}

static bool WorthIndexing(wchar_t letter) {
    std::wstring root = std::wstring(1, letter) + L":\\";
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) return false;
    wchar_t target[MAX_PATH] = {}, fs[32] = {};
    if (QueryDosDeviceW(root.substr(0, 2).c_str(), target, MAX_PATH) && wcsncmp(target, L"\\??\\", 4) == 0) return false; // subst
    return GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, 32) && _wcsicmp(fs, L"NTFS") == 0 &&
           IsSSD(root) && !OnUsb(letter);
}

// whether the saved index can still be brought up to date; behind: how far it is, in journal bytes
static bool SavedUsable(const Volume &v, i64 *behind) {
    u64 id, savedId;
    i64 first, next, at;
    if (!QueryJournal(v.root, id, first, next) || !NameIndex::ReadPosition(v.file, savedId, at)) return false;
    *behind = next - at;
    return id == savedId && at >= first && at <= next;
}

// v.m held. The index, loaded and up to date, or null.
static NameIndex *Ready(Volume &v, const std::atomic<bool> &stop) {
    u64 t = GetTickCount64();
    bool loaded = false;
    if (!v.idx) {
        i64 behind;
        if (!SavedUsable(v, &behind)) return nullptr;
        auto x = std::make_unique<NameIndex>();
        if (!x->Load(v.file)) { DeleteFileW(v.file.c_str()); return nullptr; }
        v.idx = std::move(x);
        loaded = true;
    }
    if (!v.idx->CatchUp(stop)) { v.idx.reset(); return nullptr; }
    if (loaded) Log(L"Index %s loaded in %llu ms: %llu entries, %llu MB", v.root.c_str(), GetTickCount64() - t, (u64)v.idx->Count(), (u64)v.idx->Memory() >> 20);
    v.count = v.idx->Count();
    v.used = GetTickCount64();
    return v.idx.get();
}

static void Tend(Volume &v, const std::atomic<bool> &stop) {
    // one TwinDeck at a time writes a volume's file
    HANDLE mtx = CreateMutexW(nullptr, FALSE, (L"TwinDeck_Index_" + v.root.substr(0, 1)).c_str());
    DWORD got = mtx ? WaitForSingleObject(mtx, 0) : WAIT_FAILED;
    bool mine = got == WAIT_OBJECT_0 || got == WAIT_ABANDONED;
    i64 behind = 0;
    if (mine && !v.failed) {
        if (!SavedUsable(v, &behind)) {
            u64 t = GetTickCount64();
            v.building = true;
            wchar_t win[MAX_PATH] = {};
            GetWindowsDirectoryW(win, MAX_PATH); // slow to walk and seldom searched: a search walks it after the index
            auto x = std::make_unique<NameIndex>();
            bool ok = x->Build(v.root, {win}, Clamp<int>(std::thread::hardware_concurrency() / 2, 1, 4), stop) && x->Save(v.file);
            v.building = false;
            if (ok) {
                Log(L"Index %s built in %llu ms: %llu entries, %llu MB", v.root.c_str(), GetTickCount64() - t, (u64)x->Count(), (u64)x->Memory() >> 20);
                std::lock_guard<std::mutex> lk(v.m);
                v.count = x->Count();
                v.idx = std::move(x);
                v.used = GetTickCount64();
            } else if (!stop) {
                Log(L"Index %s could not be built", v.root.c_str());
                v.failed = true; // not again before the next start
            }
        } else if (behind > kSaveAfter) {
            std::lock_guard<std::mutex> lk(v.m);
            u64 used = v.used;
            NameIndex *x = Ready(v, stop);
            if (x) x->Save(v.file);
            v.used = used; // tending is not using
        }
    }
    if (mine) ReleaseMutex(mtx);
    if (mtx) CloseHandle(mtx);
    std::lock_guard<std::mutex> lk(v.m);
    if (v.idx && GetTickCount64() - v.used > kReleaseAfter) v.idx.reset();
}

static DWORD WINAPI Run(void *) {
    Service &s = S();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_lock<std::mutex> lk(s.m);
    s.cv.wait_for(lk, std::chrono::seconds(10), [&] { return s.quit.load(); }); // let the program start first
    while (!s.quit) {
        const bool on = s.enabled;
        if (on) {
            s.stop = false;
            SHCreateDirectoryExW(nullptr, s.dir.c_str(), nullptr);
            std::vector<Volume *> all;
            for (wchar_t c = L'A'; c <= L'Z'; c++) {
                if (!(GetLogicalDrives() >> (c - L'A') & 1) || !WorthIndexing(c)) continue;
                auto &v = s.volumes[c];
                if (!v) {
                    v = std::make_unique<Volume>();
                    v->root = std::wstring(1, c) + L":\\";
                    v->file = PathJoin(s.dir, std::wstring(L"names-") + c + L".idx");
                }
                all.push_back(v.get());
            }
            lk.unlock();
            for (Volume *v : all) if (!s.stop) Tend(*v, s.stop);
            lk.lock();
        } else {
            for (auto &kv : s.volumes) {
                std::lock_guard<std::mutex> g(kv.second->m);
                kv.second->idx.reset();
                kv.second->count = 0;
            }
            for (wchar_t c = L'A'; c <= L'Z'; c++) DeleteFileW(PathJoin(s.dir, std::wstring(L"names-") + c + L".idx").c_str());
        }
        s.cv.wait_for(lk, std::chrono::seconds(30), [&] { return s.quit || s.enabled != on; });
    }
    return 0;
}

void IndexerStart(const std::wstring &dir, bool enabled) {
    Service &s = S();
    // a portable copy on a stick must not carry the names on this PC away
    if (DriveTypeOf(dir) != DRIVE_FIXED || OnUsb(dir[0])) return;
    s.dir = dir;
    s.enabled = enabled;
    s.thread = CreateThread(nullptr, 0, Run, nullptr, 0, nullptr);
}

void IndexerEnable(bool enabled) {
    Service &s = S();
    if (s.enabled == enabled) return;
    {
        std::lock_guard<std::mutex> lk(s.m);
        s.enabled = enabled;
        if (!enabled) s.stop = true;
    }
    s.cv.notify_all();
}

void IndexerStop() {
    Service &s = S();
    if (!s.thread) return;
    {
        std::lock_guard<std::mutex> lk(s.m);
        s.quit = true;
        s.stop = true;
    }
    s.cv.notify_all();
    WaitForSingleObject(s.thread, 3000);
    CloseHandle(s.thread);
    s.thread = nullptr;
}

std::wstring IndexerStatus() {
    Service &s = S();
    std::unique_lock<std::mutex> lk(s.m, std::try_to_lock);
    if (!lk || !s.enabled) return TL(L"Off", L"꺼짐");
    std::wstring r;
    for (auto &kv : s.volumes) {
        if (!r.empty()) r += L"  ·  ";
        r += kv.second->root.substr(0, 2) + L" ";
        i64 behind;
        if (kv.second->building) r += TL(L"building…", L"만드는 중…");
        else if (kv.second->failed) r += TL(L"unavailable", L"사용할 수 없음");
        else r += SavedUsable(*kv.second, &behind) ? TL(L"ready", L"준비됨") : TL(L"waiting", L"대기 중");
    }
    return r.empty() ? TL(L"Waiting", L"대기 중") : r;
}

bool IndexerSearch(const std::wstring &rootIn, const std::atomic<bool> &cancel, const std::function<bool(const FileEntry &)> &accept,
                   const std::function<void(std::vector<FileEntry> &&)> &onChunk, u64 maxResults, std::atomic<u64> *scanned) {
    Service &s = S();
    if (!s.enabled || rootIn.size() < 3 || rootIn[1] != L':') return false;
    Volume *v = nullptr;
    {
        std::lock_guard<std::mutex> lk(s.m);
        auto it = s.volumes.find((wchar_t)towupper(rootIn[0]));
        if (it != s.volumes.end()) v = it->second.get();
    }
    if (!v) return false;
    std::vector<NameIndex::Hit> hits;
    std::vector<std::wstring> unlisted;
    {
        std::lock_guard<std::mutex> lk(v->m);
        NameIndex *x = Ready(*v, s.stop);
        if (!x) return false;
        auto byName = [&](const std::wstring &n) { FileEntry e; e.name = n; return accept(e); };
        if (!x->Search(rootIn, byName, (size_t)maxResults, cancel, hits, unlisted)) return false;
        if (scanned) scanned->store(x->Count());
    }

    // the index knows names only; size and dates come from the files found, the first ones right away
    size_t step = 256;
    for (size_t a = 0; a < hits.size() && !cancel; a += step, step = 4096) {
        size_t n = std::min(step, hits.size() - a);
        std::vector<FileEntry> got(n);
        std::vector<u8> there(n);
        std::atomic<size_t> next{0};
        auto look = [&] {
            for (size_t i; !cancel && (i = next++) < n;) {
                NameIndex::Hit &h = hits[a + i];
                FileEntry &e = got[i];
                WIN32_FILE_ATTRIBUTE_DATA d;
                std::wstring path = LongPathPrefix(PathJoin(h.relDir.empty() ? rootIn : PathJoin(rootIn, h.relDir), h.name));
                if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) {
                    // in use without sharing (pagefile.sys): the folder listing still knows it
                    WIN32_FIND_DATAW f;
                    HANDLE ff = FindFirstFileW(path.c_str(), &f);
                    if (ff == INVALID_HANDLE_VALUE) continue;
                    FindClose(ff);
                    memcpy(&d, &f, sizeof(d)); // both start with attributes, three times and the size
                }
                auto u = [](const FILETIME &t) { return (u64)t.dwHighDateTime << 32 | t.dwLowDateTime; };
                e.name = std::move(h.name);
                e.relDir = std::move(h.relDir);
                e.attrs = d.dwFileAttributes;
                e.isDir = (e.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
                e.size = e.isDir ? 0 : (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow;
                e.created = u(d.ftCreationTime);
                e.modified = u(d.ftLastWriteTime);
                e.accessed = u(d.ftLastAccessTime);
                if (e.attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                    WIN32_FIND_DATAW f;
                    HANDLE ff = FindFirstFileW(path.c_str(), &f);
                    if (ff != INVALID_HANDLE_VALUE) { e.reparseTag = f.dwReserved0; FindClose(ff); }
                }
                there[i] = 1;
            }
        };
        std::vector<std::thread> pool;
        for (u32 i = 1; n > 64 && i < Clamp<u32>(std::thread::hardware_concurrency(), 1, 8); i++) pool.emplace_back(look);
        look();
        for (auto &t : pool) t.join();
        std::vector<FileEntry> chunk;
        for (size_t i = 0; i < n; i++) if (there[i] && accept(got[i])) chunk.push_back(std::move(got[i])); // hidden or not is known now
        if (!chunk.empty() && !cancel) onChunk(std::move(chunk));
    }
    u64 left = maxResults - std::min<u64>(maxResults, hits.size());
    for (auto &u : unlisted) {
        if (cancel || !left) break;
        EnumerateRecursive(PathJoin(rootIn, u), cancel, accept, [&](std::vector<FileEntry> &&c) {
            for (auto &e : c) e.relDir = e.relDir.empty() ? u : PathJoin(u, e.relDir);
            left -= std::min<u64>(left, c.size());
            onChunk(std::move(c));
        }, left, scanned);
    }
    return true;
}
