#include "shellmenu.h"
#include "shell.h"
#include "jobs.h"
#include "fs.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <psapi.h>
#include <thread>
#include <deque>
#include <set>

// ============================================================ pure helpers
std::wstring CleanMenuLabel(const std::wstring &raw) {
    std::wstring s = raw.substr(0, raw.find(L'\t')), out;
    for (size_t i = 0; i < s.size(); i++) {
        // Korean, Japanese and Chinese menus carry the access key as "(&O)"
        if (s[i] == L'(' && i + 3 < s.size() && s[i + 1] == L'&' && s[i + 2] != L'&' && s[i + 3] == L')') { i += 3; continue; }
        if (s[i] == L'&') {
            if (i + 1 < s.size() && s[i + 1] == L'&') { out += L'&'; i++; }
            continue;
        }
        out += s[i];
    }
    while (!out.empty() && iswspace(out.back())) out.pop_back();
    size_t b = 0;
    while (b < out.size() && iswspace(out[b])) b++;
    return out.substr(b);
}

void TrimMenuSeparators(std::vector<ShellMenuItem> &items) {
    std::vector<ShellMenuItem> out;
    for (auto &it : items) {
        if (it.separator && (out.empty() || out.back().separator)) continue;
        out.push_back(std::move(it));
    }
    if (!out.empty() && out.back().separator) out.pop_back();
    items = std::move(out);
}

void DropMenuVerbs(std::vector<ShellMenuItem> &items, std::initializer_list<const wchar_t *> verbs) {
    items.erase(std::remove_if(items.begin(), items.end(), [&](const ShellMenuItem &it) {
        for (auto v : verbs) if (!it.verb.empty() && _wcsicmp(it.verb.c_str(), v) == 0) return true;
        return false;
    }), items.end());
    TrimMenuSeparators(items);
}

// ============================================================ reading a menu
static const UINT kFirst = 1, kLast = 0x7FFF;
static const int kMaxItems = 400, kMaxDepth = 4;
static const CLSID kClsidNewMenu = {0xD969A300, 0xE7FF, 0x11d0, {0xA9, 0x3B, 0x00, 0xA0, 0xC9, 0x0F, 0x27, 0x19}};
static const CLSID kClsidOpenWith = {0x09799AFB, 0xAD67, 0x11d1, {0xAB, 0xCD, 0x00, 0xC0, 0x4F, 0xC3, 0x09, 0x36}};

namespace {
struct Reader {
    IContextMenu *cm = nullptr;
    IContextMenu2 *cm2 = nullptr;
    IContextMenu3 *cm3 = nullptr;
    int count = 0;

    void Message(UINT msg, WPARAM wp, LPARAM lp) {
        LRESULT res = 0;
        if (cm3) cm3->HandleMenuMsg2(msg, wp, lp, &res);
        else if (cm2) cm2->HandleMenuMsg(msg, wp, lp);
    }
    void Read(HMENU menu, int depth, std::vector<ShellMenuItem> &out);
    void Icon(HMENU menu, const MENUITEMINFOW &mi, ShellMenuItem &it);
};
} // namespace

// some extensions fault when asked for the verb of a command they do not name
static bool VerbOf(IContextMenu *cm, UINT id, wchar_t *buf, UINT cch) {
    __try {
        return SUCCEEDED(cm->GetCommandString(id, GCS_VERBW, nullptr, (LPSTR)buf, cch));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ReadBitmap(HBITMAP bmp, ShellMenuItem &it) {
    BITMAP b = {};
    if (!GetObjectW(bmp, sizeof(b), &b) || b.bmBitsPixel < 8 || b.bmWidth < 1 || b.bmHeight == 0) return false;
    int w = b.bmWidth, h = std::abs(b.bmHeight);
    if (w > 256 || h > 256) return false;
    BITMAPINFO bi = {};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    std::vector<u8> px((size_t)w * h * 4);
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, bmp, 0, h, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines != h) return false;
    bool alpha = false;
    for (size_t i = 3; i < px.size(); i += 4) if (px[i]) { alpha = true; break; }
    for (size_t i = 0; i < px.size(); i += 4) {
        if (!alpha) px[i + 3] = 255;
        else for (int k = 0; k < 3; k++) px[i + k] = std::min(px[i + k], px[i + 3]); // not every one is premultiplied
    }
    it.icon = std::move(px);
    it.iconW = w;
    it.iconH = h;
    return true;
}

void Reader::Icon(HMENU menu, const MENUITEMINFOW &mi, ShellMenuItem &it) {
    if (mi.hbmpItem != HBMMENU_CALLBACK) {
        if ((UINT_PTR)mi.hbmpItem > 16) ReadBitmap(mi.hbmpItem, it); // below that: the predefined HBMMENU_ values
        else if (!mi.hbmpItem && mi.hbmpUnchecked) ReadBitmap(mi.hbmpUnchecked, it);
        return;
    }
    // the extension paints it: once on black and once on white, which gives the transparency
    MEASUREITEMSTRUCT ms = {ODT_MENU, 0, mi.wID, 0, 0, mi.dwItemData};
    Message(WM_MEASUREITEM, 0, (LPARAM)&ms);
    int w = (int)ms.itemWidth, h = (int)ms.itemHeight;
    if (w < 8 || h < 8 || w > 64 || h > 64) w = h = GetSystemMetrics(SM_CXSMICON);
    BITMAPINFO bi = {};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    std::vector<u8> px[2];
    HDC dc = CreateCompatibleDC(nullptr);
    for (int pass = 0; pass < 2; pass++) {
        void *bits = nullptr;
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib) break;
        HGDIOBJ old = SelectObject(dc, dib);
        RECT rc = {0, 0, w, h};
        FillRect(dc, &rc, (HBRUSH)GetStockObject(pass ? WHITE_BRUSH : BLACK_BRUSH));
        DRAWITEMSTRUCT ds = {ODT_MENU, 0, mi.wID, ODA_DRAWENTIRE, 0, (HWND)menu, dc, rc, mi.dwItemData};
        Message(WM_DRAWITEM, 0, (LPARAM)&ds);
        GdiFlush();
        px[pass].assign((u8 *)bits, (u8 *)bits + (size_t)w * h * 4);
        SelectObject(dc, old);
        DeleteObject(dib);
    }
    DeleteDC(dc);
    if (px[1].empty()) return;
    bool any = false;
    for (size_t i = 0; i < px[0].size(); i += 4) {
        int a = 255 - Clamp((int)px[1][i + 1] - (int)px[0][i + 1], 0, 255);
        for (int k = 0; k < 3; k++) px[0][i + k] = (u8)std::min<int>(px[0][i + k], a);
        px[0][i + 3] = (u8)a;
        any |= a != 0;
    }
    if (!any) return;
    it.icon = std::move(px[0]);
    it.iconW = w;
    it.iconH = h;
}

static void Pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
}

static bool IsPlaceholder(HMENU menu) {
    if (GetMenuItemCount(menu) != 1) return false;
    wchar_t text[8] = {};
    return GetMenuStringW(menu, 0, text, (int)std::size(text), MF_BYPOSITION) == 0 || (GetMenuState(menu, 0, MF_BYPOSITION) & MF_DISABLED);
}

void Reader::Read(HMENU menu, int depth, std::vector<ShellMenuItem> &out) {
    int n = GetMenuItemCount(menu);
    for (int i = 0; i < n && count < kMaxItems; i++) {
        wchar_t text[512] = {};
        MENUITEMINFOW mi = {sizeof(mi)};
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING | MIIM_BITMAP | MIIM_DATA | MIIM_CHECKMARKS;
        mi.dwTypeData = text;
        mi.cch = (UINT)std::size(text) - 1;
        if (!GetMenuItemInfoW(menu, i, TRUE, &mi)) continue;
        ShellMenuItem it;
        if (mi.fType & MFT_SEPARATOR) {
            it.separator = true;
            out.push_back(std::move(it));
            continue;
        }
        it.label = CleanMenuLabel(text);
        it.enabled = !(mi.fState & MFS_DISABLED);
        it.checked = (mi.fState & MFS_CHECKED) != 0;
        if (mi.hSubMenu) {
            if (it.label.empty() || depth >= kMaxDepth) continue;
            count++;
            Icon(menu, mi, it);
            if (it.enabled) {
                Message(WM_INITMENUPOPUP, (WPARAM)mi.hSubMenu, MAKELPARAM(i, 0)); // many fill themselves only now
                // "Send to" and others put in a placeholder first and the real items a moment later
                if (GetMenuItemCount(mi.hSubMenu) <= 1) {
                    int last = GetMenuItemCount(mi.hSubMenu);
                    u64 start = GetTickCount64(), changed = start;
                    for (u64 now = start; now - start < 2000 && (now - changed < 300 || IsPlaceholder(mi.hSubMenu)); now = GetTickCount64()) {
                        MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                        Pump();
                        int n2 = GetMenuItemCount(mi.hSubMenu);
                        if (n2 != last) { last = n2; changed = GetTickCount64(); }
                    }
                }
                Read(mi.hSubMenu, depth + 1, it.children);
            }
            TrimMenuSeparators(it.children);
            bool usable = false;
            for (auto &c : it.children) usable |= c.enabled && !c.separator;
            if (!usable) continue;
        } else {
            if (mi.wID < kFirst || mi.wID > kLast) continue;
            it.id = (int)(mi.wID - kFirst);
            wchar_t verb[256] = {};
            if (VerbOf(cm, it.id, verb, (UINT)std::size(verb) - 1)) it.verb = verb;
            if (it.label.empty()) continue; // painted by the extension itself: only the Windows menu can show it
            count++;
            Icon(menu, mi, it);
        }
        out.push_back(std::move(it));
    }
}

// ============================================================ the menu's thread
struct ShellMenu {
    struct Call { int id; POINT pt; std::function<void(const std::wstring &)> done; };
    struct State {
        ShellMenuKind kind = SHELLMENU_ALL;
        HWND owner = nullptr;
        std::wstring folder;
        std::vector<std::wstring> items;
        bool extended = false;
        std::function<void(std::vector<ShellMenuItem> &&)> loaded;
        HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        std::mutex mutex;
        std::deque<Call> calls;
        bool quit = false;
        ~State() { CloseHandle(wake); }
    };
    std::shared_ptr<State> st;
    ~ShellMenu() {
        { std::lock_guard<std::mutex> lk(st->mutex); st->quit = true; }
        SetEvent(st->wake);
    }
};

static std::atomic<int> g_threads{0}, g_loading{0};

static IContextMenu *CreateFor(ShellMenu::State &s) {
    if (s.kind == SHELLMENU_ALL) return CreateShellContextMenu(s.owner, s.folder, s.items);
    // Windows' own "New" and "Open with" on their own: quick, and no other program's extension is loaded for them
    IShellExtInit *init = nullptr;
    IContextMenu *cm = nullptr;
    HRESULT hr = CoCreateInstance(s.kind == SHELLMENU_NEW ? kClsidNewMenu : kClsidOpenWith, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&init));
    if (FAILED(hr)) return nullptr;
    PIDLIST_ABSOLUTE pidl = nullptr;
    IDataObject *data = nullptr;
    if (s.kind == SHELLMENU_NEW) hr = SHParseDisplayName(s.folder.c_str(), nullptr, &pidl, 0, nullptr);
    else {
        IShellItem *item = nullptr;
        hr = s.items.empty() ? E_FAIL : SHCreateItemFromParsingName(s.items[0].c_str(), nullptr, IID_PPV_ARGS(&item));
        if (SUCCEEDED(hr)) { hr = item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)); item->Release(); }
    }
    if (SUCCEEDED(hr)) hr = init->Initialize(pidl, data, nullptr);
    if (SUCCEEDED(hr)) init->QueryInterface(IID_PPV_ARGS(&cm));
    if (data) data->Release();
    CoTaskMemFree(pidl);
    init->Release();
    return cm;
}

// An extension's DLL must not be unloaded with this thread's COM apartment: it may have threads of its own running.
static void PinModules() {
    std::vector<HMODULE> mods(1024);
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods.data(), (DWORD)(mods.size() * sizeof(HMODULE)), &need)) return;
    mods.resize(std::min<size_t>(mods.size(), need / sizeof(HMODULE)));
    HMODULE pinned;
    for (HMODULE m : mods) GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)m, &pinned);
}

static bool ThreadHasWindow() {
    bool any = false;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM p) -> BOOL {
        if (!IsWindowVisible(h)) return TRUE;
        *(bool *)p = true;
        return FALSE;
    }, (LPARAM)&any);
    return any;
}

static std::set<std::wstring> NamesIn(const std::wstring &dir) {
    std::vector<FileEntry> list;
    ListDirectory(dir, list);
    std::set<std::wstring> names;
    for (auto &e : list) names.insert(e.name);
    return names;
}

static void Run(ShellMenu::State &s, IContextMenu *cm, const ShellMenu::Call &c) {
    std::set<std::wstring> before;
    if (s.kind == SHELLMENU_NEW) before = NamesIn(s.folder);
    // a single folder runs in itself, as in Explorer; everything else in the folder that holds it
    std::wstring dir = s.items.size() == 1 ? (IsDirectory(s.items[0]) ? s.items[0] : PathParent(s.items[0]))
                       : s.items.empty() ? s.folder : PathParent(s.items[0]);
    char dirA[MAX_PATH] = {};
    WideCharToMultiByte(CP_ACP, 0, dir.c_str(), -1, dirA, MAX_PATH, nullptr, nullptr);
    CMINVOKECOMMANDINFOEX ici = {sizeof(ici)};
    ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_NOASYNC;
    if (s.extended) ici.fMask |= CMIC_MASK_SHIFT_DOWN;
    ici.hwnd = s.owner;
    ici.lpVerb = MAKEINTRESOURCEA(c.id);
    ici.lpVerbW = MAKEINTRESOURCEW(c.id);
    ici.lpDirectory = dirA[0] ? dirA : nullptr;
    ici.lpDirectoryW = dir.empty() ? nullptr : dir.c_str();
    ici.nShow = SW_SHOWNORMAL;
    ici.ptInvoke = c.pt;
    HRESULT hr = cm->InvokeCommand((CMINVOKECOMMANDINFO *)&ici);
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) Log(L"Shell menu command failed (0x%08X)", hr);
    std::wstring created;
    if (s.kind == SHELLMENU_NEW)
        for (auto &n : NamesIn(s.folder)) if (!before.count(n)) created = n;
    if (c.done) MainPost([done = c.done, created] { done(created); });
}

static void MenuThread(std::shared_ptr<ShellMenu::State> s) {
    HRESULT ole = OleInitialize(nullptr);
    // commands that go on in a thread of their own hold this reference; it is waited for below
    LONG refs = 0;
    IUnknown *threadRef = nullptr;
    if (SUCCEEDED(SHCreateThreadRef(&refs, &threadRef))) SHSetThreadRef(threadRef);
    u64 t0 = GetTickCount64();
    Reader rd;
    HMENU menu = CreatePopupMenu();
    std::vector<ShellMenuItem> items;
    rd.cm = CreateFor(*s);
    if (rd.cm) {
        rd.cm->QueryInterface(IID_PPV_ARGS(&rd.cm3));
        rd.cm->QueryInterface(IID_PPV_ARGS(&rd.cm2));
        UINT flags = CMF_NORMAL | CMF_EXPLORE | (s->extended ? CMF_EXTENDEDVERBS : 0);
        if (SUCCEEDED(rd.cm->QueryContextMenu(menu, 0, kFirst, kLast, flags))) {
            // ("New" on its own takes this for its list being opened, and then its commands fail)
            if (s->kind == SHELLMENU_ALL) rd.Message(WM_INITMENUPOPUP, (WPARAM)menu, 0);
            rd.Read(menu, 0, items);
        }
        PinModules();
    }
    TrimMenuSeparators(items);
    // "New" and "Open with" come as one row that opens the list
    if (s->kind != SHELLMENU_ALL && items.size() == 1 && !items[0].children.empty()) {
        auto list = std::move(items[0].children);
        items = std::move(list);
    }
    const LONG idleRefs = std::max<LONG>(refs, 1); // "Open with" itself holds one for as long as the menu lives
    u64 ms = GetTickCount64() - t0;
    if (ms > 1500) Log(L"Shell menu took %llu ms: %d items", ms, rd.count);
    g_loading--;
    MainPost([s, items = std::move(items)]() mutable {
        auto fn = std::move(s->loaded);
        s->loaded = nullptr;
        if (fn) fn(std::move(items));
    });
    // wait for commands until the menu is let go of; afterwards stay while something started here still needs the thread
    u64 linger = 0;
    for (;;) {
        ShellMenu::Call call{-1, {}, nullptr};
        bool quit;
        {
            std::lock_guard<std::mutex> lk(s->mutex);
            if (!s->calls.empty()) { call = std::move(s->calls.front()); s->calls.pop_front(); }
            quit = s->quit;
        }
        if (call.id >= 0) {
            if (rd.cm) Run(*s, rd.cm, call);
            linger = GetTickCount64() + 10000;
            continue;
        }
        Pump();
        if (quit && GetTickCount64() >= linger && refs <= idleRefs && !ThreadHasWindow()) break;
        MsgWaitForMultipleObjectsEx(1, &s->wake, quit ? 250 : INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    SafeRelease(rd.cm3);
    SafeRelease(rd.cm2);
    SafeRelease(rd.cm);
    DestroyMenu(menu);
    SHSetThreadRef(nullptr);
    SafeRelease(threadRef);
    if (SUCCEEDED(ole)) OleUninitialize();
    g_threads--;
}

ShellMenuPtr ShellMenuLoad(ShellMenuKind kind, HWND owner, const std::wstring &folder, const std::vector<std::wstring> &items,
                           bool extended, std::function<void(std::vector<ShellMenuItem> &&)> loaded) {
    if (g_loading >= 4) return nullptr; // an extension hangs: do not pile up threads behind it
    auto m = std::make_shared<ShellMenu>();
    m->st = std::make_shared<ShellMenu::State>();
    m->st->kind = kind;
    m->st->owner = owner;
    m->st->folder = folder;
    m->st->items = items;
    m->st->extended = extended;
    m->st->loaded = std::move(loaded);
    g_threads++;
    g_loading++;
    std::thread(MenuThread, m->st).detach();
    return m;
}

void ShellMenuInvoke(const ShellMenuPtr &menu, int id, POINT screen, std::function<void(const std::wstring &)> done) {
    if (!menu || id < 0) return;
    { std::lock_guard<std::mutex> lk(menu->st->mutex); menu->st->calls.push_back({id, screen, std::move(done)}); }
    SetEvent(menu->st->wake);
}

bool ShellMenusRunning() { return g_threads > 0; }
