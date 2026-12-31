// The Windows context menu as data, so the app can draw it inside its own menu. Every menu is read, kept and invoked on
// an STA thread of its own: a shell extension that is slow (or never answers) holds up that thread and not the window.
#pragma once
#include "common.h"

enum ShellMenuKind {
    SHELLMENU_NONE,
    SHELLMENU_ALL,      // everything Explorer's classic menu has for the items, or for the folder when there are none
    SHELLMENU_NEW,      // "New": the document types of this PC
    SHELLMENU_OPENWITH, // "Open with": the apps for the file
};

struct ShellMenuItem {
    std::wstring label;
    std::wstring verb;              // canonical verb, may be empty
    int id = -1;                    // for ShellMenuInvoke; -1 = opens `children`
    bool separator = false, enabled = true, checked = false;
    std::vector<u8> icon;           // premultiplied BGRA, iconW * iconH * 4 bytes, may be empty
    u32 iconW = 0, iconH = 0;
    std::vector<ShellMenuItem> children;
};

struct ShellMenu;                   // keeps the menu alive so its commands can be invoked
using ShellMenuPtr = std::shared_ptr<ShellMenu>;

// `loaded` runs on the UI thread. nullptr when several earlier menus still have not answered.
ShellMenuPtr ShellMenuLoad(ShellMenuKind kind, HWND owner, const std::wstring &folder, const std::vector<std::wstring> &items,
                           bool extended, std::function<void(std::vector<ShellMenuItem> &&)> loaded);
// `done` runs on the UI thread with the name of the file a "New" command made ("" = none)
void ShellMenuInvoke(const ShellMenuPtr &menu, int id, POINT screen, std::function<void(const std::wstring &created)> done);
bool ShellMenusRunning();           // a menu thread is still alive

// pure helpers
std::wstring CleanMenuLabel(const std::wstring &raw);   // "Open wit&h\tCtrl+H" -> "Open with", "열기(&O)" -> "열기"
void TrimMenuSeparators(std::vector<ShellMenuItem> &items);
// drops the commands with one of these verbs (at the first level) and the separators left over
void DropMenuVerbs(std::vector<ShellMenuItem> &items, std::initializer_list<const wchar_t *> verbs);
