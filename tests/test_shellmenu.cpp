// The parts of shellmenu.cpp without the shell, then the menus of this PC (Windows' own "New" and "Open with").
// "test_shellmenu.exe <path>" lists everything the menu has for that file or folder.
#include "../src/shellmenu.h"
#include "../src/jobs.h"
#include "../src/fs.h"
#include <cstdio>
#include <io.h>
#include <fcntl.h>

void Log(const wchar_t *f, ...) { va_list a; va_start(a, f); vwprintf(f, a); va_end(a); wprintf(L"\n"); }
static int g_failed = 0;
static HWND g_owner; // owner of the windows the commands open
#define CHECK(x) do { if (!(x)) { wprintf(L"FAIL line %d: %hs\n", __LINE__, #x); g_failed = 1; } } while (0)

static void Print(const std::vector<ShellMenuItem> &v, int depth = 0) {
    for (auto &i : v) {
        if (i.separator) { wprintf(L"%*ls----\n", depth * 4, L""); continue; }
        wprintf(L"%*ls%ls  [verb=%ls id=%d icon=%ux%u%ls]\n", depth * 4, L"", i.label.c_str(), i.verb.c_str(), i.id, i.iconW, i.iconH, i.enabled ? L"" : L" off");
        Print(i.children, depth + 1);
    }
}

static bool Wait(const std::function<bool()> &done, DWORD ms = 15000) {
    for (u64 end = GetTickCount64() + ms; !done() && GetTickCount64() < end; Sleep(10)) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        MainDrain();
    }
    return done();
}

static std::vector<ShellMenuItem> Load(ShellMenuKind kind, const std::wstring &folder, const std::vector<std::wstring> &items, ShellMenuPtr *keep = nullptr) {
    std::vector<ShellMenuItem> out;
    bool done = false;
    u64 t = GetTickCount64();
    auto m = ShellMenuLoad(kind, g_owner, folder, items, false, [&](std::vector<ShellMenuItem> &&v) { out = std::move(v); done = true; });
    CHECK(Wait([&] { return done; }, 60000));
    wprintf(L"== kind %d %ls: %zu rows in %llu ms\n", kind, folder.c_str(), out.size(), GetTickCount64() - t);
    if (keep) *keep = m;
    return out;
}

int wmain(int argc, wchar_t **argv) {
    _setmode(_fileno(stdout), _O_U8TEXT);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_owner = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
    if (argc > 1) {
        std::wstring p = argv[1];
        bool dir = IsDirectory(p);
        Print(Load(SHELLMENU_ALL, dir ? p : PathParent(p), {p}));
        if (dir) Print(Load(SHELLMENU_ALL, p, {}));
        return g_failed;
    }
    CHECK(CleanMenuLabel(L"Open wit&h\tCtrl+H") == L"Open with");
    CHECK(CleanMenuLabel(L"\xC5F4\xAE30(&O)") == L"\xC5F4\xAE30");
    CHECK(CleanMenuLabel(L"R&&D (&&) ") == L"R&D (&)");
    CHECK(CleanMenuLabel(L"") == L"" && CleanMenuLabel(L"&") == L"" && CleanMenuLabel(L"(&") == L"(");
    auto sep = [] { ShellMenuItem i; i.separator = true; return i; };
    auto cmd = [](const wchar_t *v) { ShellMenuItem i; i.label = i.verb = v; i.id = 1; return i; };
    std::vector<ShellMenuItem> v = {sep(), cmd(L"open"), sep(), cmd(L"cut"), cmd(L"Copy"), sep(), cmd(L"runas"), sep(), cmd(L"delete"), sep()};
    DropMenuVerbs(v, {L"open", L"cut", L"copy", L"delete"});
    CHECK(v.size() == 1 && v[0].verb == L"runas");

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"twindeck_menu_" + std::to_wstring(GetCurrentProcessId()), file = dir + L"\\a.txt";
    CreateDirectoryW(dir.c_str(), nullptr);
    CloseHandle(CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr));
    ShellMenuPtr menu;
    auto apps = Load(SHELLMENU_OPENWITH, dir, {file});
    Print(apps);
    CHECK(!apps.empty());
    auto types = Load(SHELLMENU_NEW, dir, {}, &menu);
    Print(types);
    CHECK(!types.empty());
    // "New > folder" makes one and reports its name
    int id = -1;
    for (auto &i : types) if (_wcsicmp(i.verb.c_str(), L"NewFolder") == 0) id = i.id;
    CHECK(id >= 0);
    std::wstring created;
    bool done = false;
    ShellMenuInvoke(menu, id, {0, 0}, [&](const std::wstring &n) { created = n; done = true; });
    menu.reset(); // the command still runs when the menu is let go of right after
    CHECK(Wait([&] { return done; }));
    wprintf(L"created: %ls\n", created.c_str());
    CHECK(!created.empty() && IsDirectory(dir + L"\\" + created));
    if (!created.empty()) RemoveDirectoryW((dir + L"\\" + created).c_str());
    DeleteFileW(file.c_str());
    RemoveDirectoryW(dir.c_str());
    CHECK(Wait([] { return !ShellMenusRunning(); }, 20000)); // the threads end by themselves
    wprintf(g_failed ? L"FAILED\n" : L"All tests passed\n");
    return g_failed;
}
