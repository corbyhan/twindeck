#include "nameindex.h"
#include "fs.h"
#include <winioctl.h>
#include <condition_variable>
#include <thread>
#include <unordered_set>

static const u32 NONE = 0xFFFFFFFF;

struct NameIndex::Listed {
    std::wstring name;
    u64 id = 0;
    u32 attrs = 0, tag = 0;
    bool Enters() const { return ShouldDescend(attrs, tag); }
    // a cloud folder that was never opened: listing it would make the sync client download the listing
    bool NotHere() const { return (attrs & FILE_ATTRIBUTE_RECALL_ON_OPEN) != 0; }
};

// ---------------------------------------------------------------- names: UTF-8 that also carries lone surrogates
static void Encode(const std::wstring &s, std::string &out) {
    for (size_t i = 0; i < s.size(); i++) {
        u32 c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 63)); out += (char)(0x80 | (c & 63)); }
        else {
            out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 63));
            out += (char)(0x80 | (c >> 6 & 63)); out += (char)(0x80 | (c & 63));
        }
    }
}

static void Decode(const char *p, size_t n, std::wstring &out) {
    out.clear();
    for (size_t i = 0; i < n;) {
        u8 b = (u8)p[i];
        size_t len = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        if (i + len > n) return;
        u32 c = len == 1 ? b : b & (0xFF >> (len + 1));
        for (size_t k = 1; k < len; k++) c = c << 6 | ((u8)p[i + k] & 63);
        if (c < 0x10000) out += (wchar_t)c;
        else { c -= 0x10000; out += (wchar_t)(0xD800 + (c >> 10 & 0x3FF)); out += (wchar_t)(0xDC00 + (c & 0x3FF)); }
        i += len;
    }
}

static u64 Mix(u64 h, const void *data, size_t n) {
    const u8 *p = (const u8 *)data;
    for (; n >= 8; n -= 8, p += 8) { u64 v; memcpy(&v, p, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    u64 v = n;
    for (size_t i = 0; i < n; i++) v = v << 8 | p[i];
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 32;
}

void NameIndex::RehashNames(size_t slots) {
    nameSlots.assign(slots, NONE);
    for (u32 i = 0; i < nameEnd.size(); i++) {
        u32 a = i ? nameEnd[i - 1] : 0;
        size_t at = Mix(0, names.data() + a, nameEnd[i] - a) & (slots - 1);
        while (nameSlots[at] != NONE) at = (at + 1) & (slots - 1);
        nameSlots[at] = i;
    }
}

u32 NameIndex::InternName(const std::wstring &name) {
    std::string s;
    Encode(name, s);
    if (nameSlots.empty() || (nameEnd.size() + 1) * 4 > nameSlots.size() * 3) RehashNames(std::max<size_t>(1024, nameSlots.size() * 2));
    size_t mask = nameSlots.size() - 1, at = Mix(0, s.data(), s.size()) & mask;
    for (; nameSlots[at] != NONE; at = (at + 1) & mask) {
        u32 i = nameSlots[at], a = i ? nameEnd[i - 1] : 0;
        if (nameEnd[i] - a == s.size() && memcmp(names.data() + a, s.data(), s.size()) == 0) return i;
    }
    names += s;
    nameEnd.push_back((u32)names.size());
    return nameSlots[at] = (u32)nameEnd.size() - 1;
}

std::wstring NameIndex::Name(u32 i) const {
    std::wstring s;
    u32 a = i ? nameEnd[i - 1] : 0;
    Decode(names.data() + a, nameEnd[i] - a, s);
    return s;
}

std::wstring NameIndex::PathOf(u32 node) const {
    std::vector<u32> up;
    for (; node; node = parent[node]) up.push_back(node);
    std::wstring p = root;
    for (size_t i = up.size(); i-- > 0;) p = PathJoin(p, Name(nameOf[up[i]]));
    return p;
}

// ---------------------------------------------------------------- folders by NTFS file id
void NameIndex::SetDirId(u64 id, u32 node) {
    if (!id) return;
    if (dirIds.empty() || (dirCount + 1) * 4 > dirIds.size() * 3) {
        std::vector<u64> ids = std::move(dirIds);
        std::vector<u32> nodes = std::move(dirNodes);
        size_t n = std::max<size_t>(1024, ids.size() * 2);
        dirIds.assign(n, 0);
        dirNodes.assign(n, NONE);
        dirCount = 0;
        for (size_t i = 0; i < ids.size(); i++) if (ids[i]) SetDirId(ids[i], nodes[i]);
    }
    size_t mask = dirIds.size() - 1, at = Mix(0, &id, 8) & mask;
    while (dirIds[at] && dirIds[at] != id) at = (at + 1) & mask;
    if (!dirIds[at]) dirCount++;
    dirIds[at] = id;
    dirNodes[at] = node;
}

u32 NameIndex::FindDirId(u64 id) const {
    if (dirIds.empty() || !id) return NONE;
    size_t mask = dirIds.size() - 1, at = Mix(0, &id, 8) & mask;
    for (; dirIds[at]; at = (at + 1) & mask) if (dirIds[at] == id) return dirNodes[at];
    return NONE;
}

// ---------------------------------------------------------------- reading the disk
static HANDLE OpenDir(const std::wstring &path, DWORD access) {
    return CreateFileW(LongPathPrefix(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

static u64 FileId(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION bi;
    return GetFileInformationByHandle(h, &bi) ? (u64)bi.nFileIndexHigh << 32 | bi.nFileIndexLow : 0;
}

template <typename T> static bool ListIds(const std::wstring &dir, std::vector<T> &out) {
    out.clear();
    HANDLE h = OpenDir(dir, FILE_LIST_DIRECTORY);
    if (h == INVALID_HANDLE_VALUE) return false;
    thread_local std::vector<u64> buf(8192);
    while (GetFileInformationByHandleEx(h, FileIdBothDirectoryInfo, buf.data(), (DWORD)buf.size() * 8)) {
        for (BYTE *p = (BYTE *)buf.data();;) {
            auto *d = (FILE_ID_BOTH_DIR_INFO *)p;
            T e;
            e.name.assign(d->FileName, d->FileNameLength / 2);
            if (e.name != L"." && e.name != L"..") {
                e.id = (u64)d->FileId.QuadPart;
                e.attrs = d->FileAttributes;
                if (e.attrs & FILE_ATTRIBUTE_REPARSE_POINT) e.tag = d->EaSize;
                out.push_back(std::move(e));
            }
            if (!d->NextEntryOffset) break;
            p += d->NextEntryOffset;
        }
    }
    bool ok = GetLastError() == ERROR_NO_MORE_FILES;
    CloseHandle(h);
    return ok;
}

u32 NameIndex::Append(u32 up, const Listed &e) {
    u32 node = (u32)parent.size();
    u8 f = e.Enters() ? DIR : 0;
    if (f) {
        bool skip = false;
        for (auto &s : skipDirs)
            if (_wcsicmp(PathFileName(s).c_str(), e.name.c_str()) == 0 && _wcsicmp(PathJoin(PathOf(up), e.name).c_str(), s.c_str()) == 0) skip = true;
        if (skip || e.NotHere()) f |= UNLISTED;
        if (!skip) SetDirId(e.id, node);
    }
    parent.push_back(up);
    nameOf.push_back(InternName(e.name));
    flags.push_back(f);
    return node;
}

bool NameIndex::Walk(std::vector<u32> dirs, int threads, const std::atomic<bool> &cancel) {
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::pair<u32, std::wstring>> todo;
    for (u32 d : dirs) if (!(flags[d] & UNLISTED)) todo.push_back({d, PathOf(d)});
    int busy = 0;
    auto work = [&] {
        std::vector<Listed> list;
        std::unique_lock<std::mutex> lk(m);
        for (;;) {
            cv.wait(lk, [&] { return !todo.empty() || !busy || cancel; });
            if (todo.empty() || cancel) break;
            auto d = std::move(todo.back());
            todo.pop_back();
            busy++;
            lk.unlock();
            ListIds(d.second, list); // a folder we may not read has no entries, as in a walk
            lk.lock();
            for (auto &e : list) {
                u32 n = Append(d.first, e);
                if ((flags[n] & (DIR | UNLISTED)) == DIR) todo.push_back({n, PathJoin(d.second, e.name)});
            }
            busy--;
            cv.notify_all();
        }
        cv.notify_all();
    };
    std::vector<std::thread> pool;
    if (todo.size() < 8 && dirs.size() && dirs[0] != 0) threads = 1; // a few new folders
    for (int i = 1; i < threads; i++)
        pool.emplace_back([&] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); work(); });
    work();
    for (auto &t : pool) t.join();
    return !cancel;
}

bool NameIndex::Build(const std::wstring &rootIn, const std::vector<std::wstring> &skip, int threads, const std::atomic<bool> &cancel) {
    *this = NameIndex();
    root = rootIn;
    skipDirs = skip;
    i64 first;
    if (!QueryJournal(root, journal, first, position)) return false; // taken before the walk: later changes are seen again
    HANDLE h = OpenDir(root, FILE_READ_ATTRIBUTES);
    if (h == INVALID_HANDLE_VALUE) return false;
    u64 id = FileId(h);
    CloseHandle(h);
    parent.push_back(0);
    nameOf.push_back(InternName(L""));
    flags.push_back(DIR);
    SetDirId(id, 0);
    return Walk({0}, threads, cancel);
}

// ---------------------------------------------------------------- following the change journal
bool QueryJournal(const std::wstring &path, u64 &id, i64 &first, i64 &next) {
    HANDLE h = OpenDir(path, FILE_READ_ATTRIBUTES);
    if (h == INVALID_HANDLE_VALUE) return false;
    USN_JOURNAL_DATA_V0 j = {};
    DWORD n = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &j, sizeof(j), &n, nullptr);
    CloseHandle(h);
    id = j.UsnJournalID;
    first = j.FirstUsn;
    next = j.NextUsn;
    return ok != 0;
}

// file ids of the folders in which entries came, went or were renamed since `at`, which moves on
static bool ChangedFolders(const std::wstring &path, u64 journal, i64 &at, std::unordered_set<u64> &out) {
    u64 id;
    i64 first, end;
    if (!QueryJournal(path, id, first, end) || id != journal || at < first || at > end) return false;
    HANDLE h = OpenDir(path, FILE_READ_ATTRIBUTES);
    if (h == INVALID_HANDLE_VALUE) return false;
    // reads must start at a record: the position saved from an earlier read is one
    READ_USN_JOURNAL_DATA_V0 r = {at, USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_OLD_NAME |
                                          USN_REASON_RENAME_NEW_NAME | USN_REASON_HARD_LINK_CHANGE | USN_REASON_REPARSE_POINT_CHANGE,
                                  FALSE, 0, 0, journal};
    std::vector<u64> buf(8192);
    bool ok = true;
    while (r.StartUsn < end) {
        DWORD n = 0;
        if (!DeviceIoControl(h, FSCTL_READ_UNPRIVILEGED_USN_JOURNAL, &r, sizeof(r), buf.data(), (DWORD)buf.size() * 8, &n, nullptr) || n < 8) {
            ok = false;
            break;
        }
        BYTE *b = (BYTE *)buf.data();
        for (DWORD o = 8; o + sizeof(USN_RECORD_V2) <= n;) {
            auto *u = (USN_RECORD_V2 *)(b + o);
            if (!u->RecordLength) break;
            if (u->MajorVersion == 2) out.insert(u->ParentFileReferenceNumber);
            o += u->RecordLength;
        }
        i64 next = *(i64 *)b;
        if (next <= r.StartUsn) break;
        r.StartUsn = next;
    }
    CloseHandle(h);
    if (ok) at = r.StartUsn;
    return ok;
}

bool NameIndex::CatchUp(const std::atomic<bool> &cancel) {
    i64 at = position;
    std::unordered_set<u64> ids;
    if (parent.empty() || !ChangedFolders(root, journal, at, ids)) return false;

    // the changed folders we know, with the entries they had. Others are below new folders, which are walked whole.
    std::unordered_map<u32, std::vector<u32>> had;
    for (u64 id : ids) {
        u32 n = FindDirId(id);
        if (n != NONE) had[n];
    }
    if (!had.empty())
        for (u32 i = 1; i < parent.size(); i++) {
            if (flags[i] & REMOVED) continue;
            auto it = had.find(parent[i]);
            if (it != had.end()) it->second.push_back(i);
        }
    // a folder comes before what is in it: when it moved away its old contents are dead and must not be looked at
    std::vector<u32> order;
    for (auto &kv : had) order.push_back(kv.first);
    std::sort(order.begin(), order.end());
    std::vector<Listed> list;
    for (u32 dir : order) {
        if (cancel) return false; // half applied: the caller drops the index, the saved one is untouched
        bool dead = false;
        for (u32 n = dir; n && !dead; n = parent[n]) dead = (flags[n] & REMOVED) != 0;
        if (dead) continue;
        std::wstring path = PathOf(dir);
        if (flags[dir] & UNLISTED) {
            DWORD a = GetFileAttributesW(LongPathPrefix(path).c_str());
            if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_RECALL_ON_OPEN)) continue;
            flags[dir] &= ~UNLISTED;
        }
        if (!ListIds(path, list)) continue; // gone (its parent's listing says so) or not readable any more
        std::unordered_map<std::wstring, u32> old;
        for (u32 n : had[dir]) old[Name(nameOf[n])] = n;
        std::vector<u32> fresh;
        for (auto &e : list) {
            auto it = old.find(e.name);
            if (it != old.end()) {
                u32 n = it->second;
                bool same = e.Enters() == ((flags[n] & DIR) != 0);
                if (same && e.Enters() && !(flags[n] & UNLISTED)) same = FindDirId(e.id) == n; // another folder with the old name
                else if (same && e.Enters()) same = e.NotHere() || FindDirId(e.id) != n;       // listable now, or left out for good
                if (same) { old.erase(it); continue; }
            }
            u32 n = Append(dir, e);
            if (flags[n] & DIR) fresh.push_back(n);
        }
        for (auto &kv : old) flags[kv.second] |= REMOVED;
        if (!fresh.empty() && !Walk(fresh, 4, cancel)) return false;
    }
    position = at;
    return true;
}

// ---------------------------------------------------------------- searching
bool NameIndex::Search(const std::wstring &folder, const std::function<bool(const std::wstring &)> &match, size_t max,
                       const std::atomic<bool> &cancel, std::vector<Hit> &hits, std::vector<std::wstring> &unlisted) const {
    hits.clear();
    unlisted.clear();
    const u32 n = (u32)parent.size();
    std::wstring base = root, want = folder;
    if (base.empty() || !n) return false;
    if (base.back() != L'\\') base += L'\\';
    if (want.empty() || want.back() != L'\\') want += L'\\';
    if (want.size() < base.size() || _wcsnicmp(want.c_str(), base.c_str(), base.size()) != 0) return false;

    // find the folder, part by part; children come after their parent, so one pass does it
    std::vector<std::wstring> parts;
    for (size_t a = base.size(); a < want.size();) {
        size_t b = want.find(L'\\', a);
        parts.push_back(want.substr(a, b - a));
        a = b + 1;
    }
    u32 top = 0;
    size_t k = 0;
    for (u32 i = 1; i < n && k < parts.size(); i++)
        if (parent[i] == top && (flags[i] & (DIR | REMOVED)) == DIR && _wcsicmp(Name(nameOf[i]).c_str(), parts[k].c_str()) == 0) { top = i; k++; }
    if (k < parts.size() || (flags[top] & UNLISTED)) return false;

    // each different name is looked at once, on several threads
    std::vector<u8> good(nameEnd.size());
    std::atomic<size_t> next{0};
    auto look = [&] {
        std::wstring s;
        const size_t step = 4096;
        for (size_t a; !cancel && (a = next.fetch_add(step)) < good.size();)
            for (size_t i = a; i < std::min(a + step, good.size()); i++) {
                u32 from = i ? nameEnd[i - 1] : 0;
                Decode(names.data() + from, nameEnd[i] - from, s);
                good[i] = !s.empty() && match(s);
            }
    };
    std::vector<std::thread> pool;
    for (u32 i = 1; i < Clamp<u32>(std::thread::hardware_concurrency(), 1, 8); i++) pool.emplace_back(look);
    look();
    for (auto &t : pool) t.join();
    if (cancel) return true;

    auto rel = [&](u32 node) {
        std::vector<u32> up;
        for (; node != top; node = parent[node]) up.push_back(node);
        std::wstring p;
        for (size_t i = up.size(); i-- > 0;) { if (!p.empty()) p += L'\\'; p += Name(nameOf[up[i]]); }
        return p;
    };
    std::vector<u8> inside(n); // 1 = below the folder and there
    inside[top] = 1;
    for (u32 i = top + 1; i < n && hits.size() < max; i++) {
        if (!inside[parent[i]] || (flags[i] & REMOVED)) continue;
        inside[i] = 1;
        if (flags[i] & UNLISTED) unlisted.push_back(rel(i));
        if (good[nameOf[i]]) hits.push_back({rel(parent[i]), Name(nameOf[i])});
    }
    return true;
}

size_t NameIndex::Memory() const {
    return parent.capacity() * 4 + nameOf.capacity() * 4 + flags.capacity() + names.capacity() + nameEnd.capacity() * 4 +
           nameSlots.capacity() * 4 + dirIds.capacity() * 8 + dirNodes.capacity() * 4;
}

// ---------------------------------------------------------------- saving
namespace {
struct FileHeader {
    char magic[8];
    u64 journal;
    i64 position;
    u64 nodes, nameCount, nameBytes, dirs, textChars; // text: root and skipped folders, one per line
    u64 check;                                        // over all that follows, started from the fields above
};
const char kMagic[8] = {'T', 'D', 'N', 'A', 'M', 'E', 'S', '1'};
}

void NameIndex::Compact() {
    NameIndex x;
    x.root = root;
    x.skipDirs = skipDirs;
    x.journal = journal;
    x.position = position;
    std::vector<u32> to(parent.size(), NONE), nameTo(nameEnd.size(), NONE);
    for (u32 i = 0; i < parent.size(); i++) {
        if ((flags[i] & REMOVED) || (i && to[parent[i]] == NONE)) continue;
        to[i] = (u32)x.parent.size();
        u32 &nm = nameTo[nameOf[i]];
        if (nm == NONE) nm = x.InternName(Name(nameOf[i]));
        x.parent.push_back(i ? to[parent[i]] : 0);
        x.nameOf.push_back(nm);
        x.flags.push_back(flags[i]);
    }
    for (size_t i = 0; i < dirIds.size(); i++)
        if (dirIds[i] && to[dirNodes[i]] != NONE) x.SetDirId(dirIds[i], to[dirNodes[i]]);
    *this = std::move(x);
}

bool NameIndex::Save(const std::wstring &file) {
    if (parent.empty()) return false;
    Compact();
    std::vector<u64> ids;
    std::vector<u32> nodes;
    for (size_t i = 0; i < dirIds.size(); i++) if (dirIds[i]) { ids.push_back(dirIds[i]); nodes.push_back(dirNodes[i]); }
    std::wstring text = root;
    for (auto &s : skipDirs) text += L"\n" + s;
    FileHeader h = {};
    memcpy(h.magic, kMagic, 8);
    h.journal = journal; h.position = position;
    h.nodes = parent.size(); h.nameCount = nameEnd.size(); h.nameBytes = names.size(); h.dirs = ids.size(); h.textChars = text.size();
    std::pair<const void *, size_t> parts[] = {
        {text.data(), text.size() * 2}, {parent.data(), parent.size() * 4}, {nameOf.data(), nameOf.size() * 4}, {flags.data(), flags.size()},
        {nameEnd.data(), nameEnd.size() * 4}, {names.data(), names.size()}, {ids.data(), ids.size() * 8}, {nodes.data(), nodes.size() * 4}};
    u64 c = Mix(0, &h, offsetof(FileHeader, check));
    for (auto &p : parts) c = Mix(c, p.first, p.second);
    h.check = c;
    std::wstring tmp = file + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n;
    bool ok = WriteFile(f, &h, sizeof(h), &n, nullptr) != 0;
    for (auto &p : parts) ok = ok && WriteFile(f, p.first, (DWORD)p.second, &n, nullptr) && n == p.second;
    CloseHandle(f);
    ok = ok && MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

static bool ReadAll(HANDLE f, void *to, size_t n) {
    DWORD got = 0;
    return !n || (n < 0xFFFFFFFF && ReadFile(f, to, (DWORD)n, &got, nullptr) && got == n);
}

bool NameIndex::ReadPosition(const std::wstring &file, u64 &journalId, i64 &usn) {
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    FileHeader h;
    bool ok = ReadAll(f, &h, sizeof(h)) && memcmp(h.magic, kMagic, 8) == 0;
    CloseHandle(f);
    if (ok) { journalId = h.journal; usn = h.position; }
    return ok;
}

bool NameIndex::Load(const std::wstring &file) {
    *this = NameIndex();
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    NameIndex x;
    FileHeader h;
    LARGE_INTEGER size = {};
    GetFileSizeEx(f, &size);
    const u64 most = 0x7FFFFFFF;
    bool ok = ReadAll(f, &h, sizeof(h)) && memcmp(h.magic, kMagic, 8) == 0 && h.nodes && h.nodes < most / 4 && h.nameCount < most / 4 &&
              h.nameBytes < most && h.dirs < most / 8 && h.textChars < 65536 &&
              (u64)size.QuadPart == sizeof(h) + h.textChars * 2 + h.nodes * 9 + h.nameCount * 4 + h.nameBytes + h.dirs * 12;
    if (ok) {
        std::wstring text(h.textChars, 0);
        std::vector<u64> ids(h.dirs);
        std::vector<u32> nodes(h.dirs);
        x.parent.resize(h.nodes); x.nameOf.resize(h.nodes); x.flags.resize(h.nodes);
        x.nameEnd.resize(h.nameCount); x.names.resize(h.nameBytes);
        std::pair<void *, size_t> parts[] = {
            {&text[0], text.size() * 2}, {x.parent.data(), x.parent.size() * 4}, {x.nameOf.data(), x.nameOf.size() * 4},
            {x.flags.data(), x.flags.size()}, {x.nameEnd.data(), x.nameEnd.size() * 4}, {&x.names[0], x.names.size()},
            {ids.data(), ids.size() * 8}, {nodes.data(), nodes.size() * 4}};
        u64 c = Mix(0, &h, offsetof(FileHeader, check));
        for (auto &p : parts) { ok = ok && ReadAll(f, p.first, p.second); if (ok) c = Mix(c, p.first, p.second); }
        ok = ok && c == h.check;
        for (size_t i = 0; ok && i < h.nodes; i++) ok = x.nameOf[i] < h.nameCount && (i ? x.parent[i] < i : x.parent[i] == 0);
        for (size_t i = 0; ok && i < h.nameCount; i++) ok = x.nameEnd[i] <= h.nameBytes && (!i || x.nameEnd[i] >= x.nameEnd[i - 1]);
        for (size_t i = 0; ok && i < h.dirs; i++) { ok = nodes[i] < h.nodes; if (ok) x.SetDirId(ids[i], nodes[i]); }
        if (ok) {
            size_t slots = 1024;
            while (slots * 3 < (h.nameCount + 1) * 4) slots *= 2;
            x.RehashNames(slots);
            x.journal = h.journal;
            x.position = h.position;
            size_t a = text.find(L'\n');
            x.root = text.substr(0, a);
            while (a != std::wstring::npos) {
                size_t b = text.find(L'\n', a + 1);
                x.skipDirs.push_back(text.substr(a + 1, b == std::wstring::npos ? b : b - a - 1));
                a = b;
            }
        }
    }
    CloseHandle(f);
    if (ok) *this = std::move(x);
    return ok;
}
