// Network locations: the folders under "Network Shortcuts" that Explorer shows in This PC next to the drives
#include "fs.h"
#include <shlobj.h>

// the shortcut's stored path only: no Resolve(), which would contact the server
static std::wstring LinkRawTarget(const std::wstring &lnk) {
    std::wstring r;
    IShellLinkW *sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return r;
    IPersistFile *pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH * 4] = {};
            if (SUCCEEDED(sl->GetPath(buf, _countof(buf), nullptr, SLGP_RAWPATH))) r = buf;
        }
        pf->Release();
    }
    sl->Release();
    return r;
}

void ListNetworkLocations(const std::wstring &netHood, std::vector<FileEntry> &out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((netHood + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchLimitToDirectories, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        std::wstring target = LinkRawTarget(netHood + L"\\" + fd.cFileName + L"\\target.lnk");
        if (target.empty()) continue;
        FileEntry e;
        e.isDrive = true;
        e.isDir = true;
        e.driveType = DRIVE_REMOTE;
        e.name = fd.cFileName;
        e.label = fd.cFileName;
        e.target = target;
        out.push_back(std::move(e));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
