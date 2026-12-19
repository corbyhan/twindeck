// Unit tests for src/netlocations.cpp. Run: test.bat
#include "../src/fs.h"
#include <shlobj.h>
#include <stdio.h>

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); g_failed++; } } while (0)

// a network location as Explorer's "Add a network location" makes it: a folder holding target.lnk
static void MakeLink(const std::wstring &lnk, const std::wstring &target) {
    IShellLinkW *sl = nullptr;
    CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl));
    sl->SetPath(target.c_str());
    IPersistFile *pf = nullptr;
    sl->QueryInterface(IID_PPV_ARGS(&pf));
    pf->Save(lnk.c_str(), TRUE);
    pf->Release();
    sl->Release();
}

static void TestListsFoldersWithTargetLink() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring hood = std::wstring(tmp) + L"twindeck-nethood-test";
    std::wstring loc = hood + L"\\share(100.1.2.3)";
    SHCreateDirectoryExW(nullptr, loc.c_str(), nullptr);
    MakeLink(loc + L"\\target.lnk", L"C:\\Windows");      // a local target: the test must not need a network
    SHCreateDirectoryExW(nullptr, (hood + L"\\plain folder").c_str(), nullptr);  // no target.lnk: not a location
    CloseHandle(CreateFileW((hood + L"\\note.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));

    std::vector<FileEntry> out(1);  // appends to what is already there
    ListNetworkLocations(hood, out);
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        const FileEntry &e = out[1];
        CHECK(e.name == L"share(100.1.2.3)");
        CHECK(e.target == L"C:\\Windows");
        CHECK(e.DriveRoot() == L"C:\\Windows");
        CHECK(e.isDrive && e.isDir);
        CHECK(e.driveType == DRIVE_REMOTE);
        CHECK(e.totalBytes == 0);  // never asks the server for its size: it may be offline
    }
}

static void TestMissingFolderListsNothing() {
    std::vector<FileEntry> out;
    ListNetworkLocations(L"C:\\no\\such\\nethood", out);
    CHECK(out.empty());
}

static void TestDriveRootOfLetterDrive() {
    FileEntry e;
    e.isDrive = true;
    e.name = L"C:";
    CHECK(e.DriveRoot() == L"C:\\");
}

int main() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    TestListsFoldersWithTargetLink();
    TestMissingFolderListsNothing();
    TestDriveRootOfLetterDrive();
    if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
    printf("All tests passed\n");
    return 0;
}
