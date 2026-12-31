// Unit tests for src/nameindex.cpp, on a scratch folder of the NTFS temp drive. Run: test.bat
#include "../src/nameindex.h"
#include "../src/fs.h"
#include <shlobj.h>
#include <stdio.h>

// what fs.cpp needs from the program
void Log(const wchar_t *, ...) {}
void JobSubmit(std::function<void()> f) { f(); }
void MainPost(std::function<void()> f) { f(); }

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); g_failed++; } } while (0)

static std::atomic<bool> g_no{false};
static std::wstring g_root;

static void Touch(const std::wstring &rel) {
    CloseHandle(CreateFileW((g_root + L"\\" + rel).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
}
static void Dir(const std::wstring &rel) { SHCreateDirectoryExW(nullptr, (g_root + L"\\" + rel).c_str(), nullptr); }
static void Move(const std::wstring &a, const std::wstring &b) {
    CHECK(MoveFileExW((g_root + L"\\" + a).c_str(), (g_root + L"\\" + b).c_str(), 0));
}
static void DeleteTree(const std::wstring &dir) {
    std::vector<FileEntry> list;
    ListDirectory(dir, list);
    for (auto &e : list) {
        std::wstring p = dir + L"\\" + e.name;
        if (e.isDir) DeleteTree(p); else DeleteFileW(p.c_str());
    }
    RemoveDirectoryW(dir.c_str());
}

// sorted "dir\name" of the hits, joined with '|'
static std::wstring Find(const NameIndex &x, const std::wstring &pat, const std::wstring &below = L"", std::vector<std::wstring> *unlisted = nullptr) {
    std::vector<NameIndex::Hit> hits;
    std::vector<std::wstring> un;
    std::wstring dir = below.empty() ? g_root : g_root + L"\\" + below;
    if (!x.Search(dir, [&](const std::wstring &n) { return FuzzyMatch(n, pat); }, 100000, g_no, hits, un)) return L"<not covered>";
    if (unlisted) *unlisted = un;
    std::vector<std::wstring> v;
    for (auto &h : hits) v.push_back(h.relDir.empty() ? h.name : h.relDir + L"\\" + h.name);
    std::sort(v.begin(), v.end());
    std::wstring s;
    for (auto &p : v) s += (s.empty() ? L"" : L"|") + p;
    return s;
}

// the index must say exactly what a walk of the disk says
static void CheckSameAsWalk(const NameIndex &x) {
    std::vector<std::wstring> v;
    EnumerateRecursive(g_root, g_no, [](const FileEntry &) { return true; }, [&](std::vector<FileEntry> &&c) {
        for (auto &e : c) v.push_back(e.relDir.empty() ? e.name : e.relDir + L"\\" + e.name);
    }, 1000000);
    std::sort(v.begin(), v.end());
    std::wstring s;
    for (auto &p : v) s += (s.empty() ? L"" : L"|") + p;
    CHECK(Find(x, L"*") == s);
}

static void TestSearch(NameIndex &x) {
    CHECK(x.Build(g_root, {g_root + L"\\skipped"}, 4, g_no));
    CHECK(Find(x, L"ㅎㅇㄹ") == L"문서\\회의록_10월.txt");
    CHECK(Find(x, L"*.md") == L"docs\\a.md|docs\\deep\\b.md");
    CHECK(Find(x, L"*.md", L"DOCS") == L"a.md|deep\\b.md");     // the case of the folder does not matter
    CHECK(Find(x, L"*.md", L"docs\\deep") == L"b.md");
    CHECK(Find(x, L"*", L"no such folder") == L"<not covered>");
    std::vector<std::wstring> un;
    CHECK(Find(x, L"skipped", L"", &un) == L"skipped");         // the folder itself is found, its contents reported
    CHECK(un.size() == 1 && un[0] == L"skipped");
    CHECK(Find(x, L"*", L"skipped") == L"<not covered>");
    un.clear();
    Find(x, L"*", L"docs", &un);
    CHECK(un.empty());
    std::vector<NameIndex::Hit> hits;
    CHECK(x.Search(g_root, [](const std::wstring &) { return true; }, 2, g_no, hits, un) && hits.size() == 2);
}

static void TestFollowsChanges() {
    NameIndex x;
    CHECK(x.Build(g_root, {}, 4, g_no));
    CheckSameAsWalk(x);
    Touch(L"docs\\new.md");
    Dir(L"made\\sub"); Touch(L"made\\sub\\c.md");
    CHECK(x.CatchUp(g_no));
    CHECK(Find(x, L"*.md") == L"docs\\a.md|docs\\deep\\b.md|docs\\new.md|made\\sub\\c.md");

    DeleteFileW((g_root + L"\\docs\\new.md").c_str());
    Move(L"docs", L"papers");                     // the contents move along without records of their own
    Touch(L"papers\\deep\\later.md");             // a change below a renamed folder
    CHECK(x.CatchUp(g_no));
    CheckSameAsWalk(x);
    Move(L"papers", L"made\\sub\\papers");        // into a deeper folder
    Move(L"made\\sub\\papers\\deep", L"deep");    // and part of it back up
    Dir(L"papers"); Touch(L"papers\\other.txt");  // another folder takes the old name
    CHECK(x.CatchUp(g_no));
    CheckSameAsWalk(x);
    Touch(L"deep\\again.md");                     // still followed after moving
    DeleteTree(g_root + L"\\papers");
    Dir(L"papers"); Touch(L"papers\\fresh.txt");  // deleted and made again between two looks
    CHECK(x.CatchUp(g_no));
    CheckSameAsWalk(x);

    // saved, changed while "closed", loaded
    std::wstring file = g_root + L".index";
    CHECK(x.Save(file));
    CheckSameAsWalk(x);
    Touch(L"deep\\while closed.md");
    Move(L"made", L"made2");
    u64 id = 0; i64 usn = 0;
    CHECK(NameIndex::ReadPosition(file, id, usn) && id && usn);
    NameIndex y;
    CHECK(y.Load(file));
    CHECK(y.CatchUp(g_no));
    CheckSameAsWalk(y);

    // a damaged file is refused, not read
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER at; at.QuadPart = 200;
    SetFilePointerEx(h, at, nullptr, FILE_BEGIN);
    DWORD n; WriteFile(h, "\xff\xff\xff\xff\xff\xff\xff\xff", 8, &n, nullptr);
    CloseHandle(h);
    NameIndex z;
    CHECK(!z.Load(file));
    HANDLE cut = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    at.QuadPart = 90; SetFilePointerEx(cut, at, nullptr, FILE_BEGIN); SetEndOfFile(cut); CloseHandle(cut);
    CHECK(!z.Load(file));
    DeleteFileW(file.c_str());
}

static void TestCancel() {
    std::atomic<bool> yes{true};
    NameIndex x;
    CHECK(!x.Build(g_root, {}, 4, yes));
}

int main() {
    FsInit();
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    GetLongPathNameW(tmp, tmp, MAX_PATH);
    g_root = std::wstring(tmp) + L"twindeck-index-test-" + std::to_wstring(GetCurrentProcessId());
    Dir(L"docs\\deep"); Dir(L"문서"); Dir(L"skipped\\in"); Dir(L"empty");
    Touch(L"docs\\a.md"); Touch(L"docs\\deep\\b.md"); Touch(L"문서\\회의록_10월.txt"); Touch(L"skipped\\in\\x.txt");
    Touch(std::wstring(L"lone ") + (wchar_t)0xD800 + L" surrogate"); // NTFS allows names that are not valid UTF-16
    Touch(L"emoji \U0001F600.txt");
    { NameIndex x; TestSearch(x); }
    TestFollowsChanges();
    TestCancel();
    DeleteTree(g_root);
    if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
    printf("All tests passed\n");
    return 0;
}
