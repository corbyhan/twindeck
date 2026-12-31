// Context menus: the row of icon buttons, submenus, and the items of Windows' own menu inside them
#include "app.h"

static const u64 kHoverOpenMs = 220;    // long enough to cross other items on the way to a submenu
static const u64 kSlowMenuMs = 8000;

// ------------------------------------------------------------------ Windows' items
MenuItem App::FromShellItem(const ShellMenuItem &it, ShellMenuKind kind, ShellMenuSlot &slot) {
    MenuItem m;
    m.label = it.label;
    m.separator = it.separator;
    m.enabled = it.enabled;
    m.checked = it.checked;
    if (!it.icon.empty()) {
        std::vector<u8> px = it.icon;
        // a plain black symbol cannot be seen on a dark menu: it takes the color of the text
        if (theme.popupBg.r + theme.popupBg.g + theme.popupBg.b < 1.5f) {
            bool black = true;
            for (size_t i = 0; i < px.size() && black; i += 4) black = std::max({px[i], px[i + 1], px[i + 2]}) * 4 <= px[i + 3];
            for (size_t i = 0; i < px.size() && black; i += 4) {
                px[i] = (u8)(px[i + 3] * theme.text.b);
                px[i + 1] = (u8)(px[i + 3] * theme.text.g);
                px[i + 2] = (u8)(px[i + 3] * theme.text.r);
            }
        }
        m.icon = r.CreateBitmapBGRA(px.data(), it.iconW, it.iconH, it.iconW * 4);
        if (m.icon) slot.icons.push_back(m.icon);
    }
    for (auto &c : it.children) m.sub.push_back(FromShellItem(c, kind, slot));
    if (it.id >= 0) {
        ShellMenuPtr menu = slot.menu;
        int id = it.id, tabId = popup.shellTabId;
        std::wstring folder = popup.shellFolder;
        m.action = [this, menu, id, kind, tabId, folder] {
            POINT pt;
            GetCursorPos(&pt);
            ShellMenuInvoke(menu, id, pt, [this, kind, tabId, folder](const std::wstring &created) {
                Tab *t = FindTab(tabId);
                if (kind != SHELLMENU_NEW || created.empty() || !t || t->path != folder) return;
                t->pendingSelect = created; // name it right away, as with a new folder
                t->pendingRename = popup.kind == POPUP_NONE && CurTab() == t && focus == FOCUS_LIST;
                Reload(t);
            });
        };
    }
    return m;
}

void App::StartShellMenu(ShellMenuKind kind) {
    auto &slot = popup.shell[kind];
    if (!slot) slot = std::make_shared<ShellMenuSlot>();
    if (slot->started) return;
    slot->started = true;
    slot->startTick = GetTickCount64();
    u64 id = popup.menuId;
    slot->menu = ShellMenuLoad(kind, hwnd, popup.shellFolder, popup.shellItems, popup.shellExtended,
        [this, kind, id](std::vector<ShellMenuItem> &&items) {
            if (popup.kind != POPUP_MENU || popup.menuId != id) return; // closed in the meantime
            auto slot = popup.shell[kind];
            // what the app's own menu already has
            if (kind == SHELLMENU_ALL) {
                DropMenuVerbs(items, {L"open", L"cut", L"copy", L"paste", L"delete", L"rename", L"properties", L"copyaspath", L"Windows.ModernShare",
                                      L"OpenInTwinDeck", L"TwinDeckHere"});
                items.erase(std::remove_if(items.begin(), items.end(), [](const ShellMenuItem &it) {
                    for (auto &c : it.children)
                        if (_wcsicmp(c.verb.c_str(), L"openas") == 0 || _wcsicmp(c.verb.c_str(), L"NewFolder") == 0) return true;
                    return false;
                }), items.end());
                TrimMenuSeparators(items);
            }
            if (kind == SHELLMENU_NEW) DropMenuVerbs(items, {L"NewFolder"});
            if (kind == SHELLMENU_OPENWITH) DropMenuVerbs(items, {L"openas"});
            for (auto &it : items) slot->items.push_back(FromShellItem(it, kind, *slot));
            slot->loaded = true;
            for (int i = 0; i < (int)popup.levels.size(); i++) {
                MenuLevel &l = popup.levels[i];
                if (l.lazy != kind) continue;
                const MenuItem parent = MenuItemsAt(i)[l.parentItem];
                std::wstring keep = l.sel >= 0 ? l.items[l.sel].label : L"";
                popup.levels.resize(i + 1);
                FillSubMenu(popup.levels[i], parent);
                MenuLevel &n = popup.levels[i];
                n.sel = -1;
                for (int k = 0; k < (int)n.items.size(); k++) if (!keep.empty() && n.items[k].label == keep) n.sel = k;
                if (n.selectFirst) n.sel = NextMenuSel(n.items, -1, 1);
                break;
            }
            Invalidate();
        });
    if (!slot->menu) slot->startTick = 0; // too many still waiting: say so at once
}

void App::FillSubMenu(MenuLevel &l, const MenuItem &parent) {
    l.items.clear();
    l.lazy = parent.lazy;
    std::vector<MenuItem> shell;
    if (parent.lazy != SHELLMENU_NONE) {
        StartShellMenu(parent.lazy);
        auto slot = popup.shell[parent.lazy];
        if (slot->loaded) shell = slot->items;
        else {
            MenuItem w;
            w.enabled = false;
            w.label = GetTickCount64() - slot->startTick > kSlowMenuMs ? TL(L"A program is not answering", L"응답하지 않는 프로그램이 있습니다")
                                                                       : TL(L"Loading…", L"불러오는 중…");
            shell.push_back(w);
        }
    }
    MenuItem sep;
    sep.separator = true;
    // "New" starts with the app's own items; the others end with them
    bool ownFirst = parent.lazy == SHELLMENU_NEW;
    const std::vector<MenuItem> &a = ownFirst ? parent.sub : shell, &b = ownFirst ? shell : parent.sub;
    l.items = a;
    if (!a.empty() && !b.empty()) l.items.push_back(sep);
    l.items.insert(l.items.end(), b.begin(), b.end());
    if (l.items.empty()) {
        MenuItem none;
        none.enabled = false;
        none.label = TL(L"Nothing else here", L"추가 항목이 없습니다");
        l.items.push_back(none);
    }
}

void App::OpenSubMenu(int level, int item, bool keyboard) {
    const MenuItem parent = MenuItemsAt(level)[item]; // a copy: the levels below are about to change
    popup.levels.resize(level);
    MenuLevel l;
    l.parentItem = item;
    FillSubMenu(l, parent);
    if (keyboard) {
        // while Windows' items are still to come above the app's own, nothing is chosen yet: Enter must not hit a moving list
        l.selectFirst = parent.lazy != SHELLMENU_NONE && parent.lazy != SHELLMENU_NEW && !popup.shell[parent.lazy]->loaded;
        if (!l.selectFirst) l.sel = NextMenuSel(l.items, -1, 1);
        l.ensureSel = true;
    }
    popup.levels.push_back(std::move(l));
    MenuSelAt(level) = item;
    popup.quickSel = -1;
    popup.hoverTick = 0;
    Invalidate();
}

// ------------------------------------------------------------------ keyboard
void App::MenuKey(const KeyEvent &k) {
    int level = (int)popup.levels.size();
    auto &items = MenuItemsAt(level);
    int &sel = MenuSelAt(level);
    auto run = [&](const MenuItem &m) {
        auto fn = m.action;
        ClosePopup();
        if (fn) fn();
    };
    popup.hoverTick = 0;
    if (level) popup.levels.back().selectFirst = false;
    if (popup.quickSel >= 0 && !level) {
        if (k.vk == VK_LEFT) popup.quickSel = NextMenuSel(popup.quick, popup.quickSel, -1);
        else if (k.vk == VK_RIGHT) popup.quickSel = NextMenuSel(popup.quick, popup.quickSel, 1);
        else if (k.vk == VK_DOWN) { popup.quickSel = -1; sel = NextMenuSel(items, -1, 1); popup.menuEnsureSel = true; }
        else if (k.vk == VK_UP) { popup.quickSel = -1; sel = NextMenuSel(items, 0, -1); popup.menuEnsureSel = true; }
        else if (k.vk == VK_ESCAPE) ClosePopup();
        else if (k.vk == VK_RETURN) run(MenuItem(popup.quick[popup.quickSel]));
        Invalidate();
        return;
    }
    if (k.vk == VK_ESCAPE || (k.vk == VK_LEFT && level)) {
        if (level) popup.levels.pop_back();
        else ClosePopup();
    } else if (k.vk == VK_DOWN || k.vk == VK_UP) {
        bool down = k.vk == VK_DOWN;
        int first = NextMenuSel(items, -1, 1), quick = NextMenuSel(popup.quick, -1, 1);
        if (!down && !level && sel == first && quick >= 0 && popup.quick[quick].enabled) {
            popup.quickSel = quick;
            sel = -1;
        } else sel = NextMenuSel(items, sel < 0 ? (down ? -1 : 0) : sel, down ? 1 : -1);
        if (level) popup.levels.back().ensureSel = true;
        else popup.menuEnsureSel = true;
    } else if ((k.vk == VK_RETURN || k.vk == VK_RIGHT) && sel >= 0 && sel < (int)items.size() && items[sel].enabled) {
        if (items[sel].HasSub()) OpenSubMenu(level, sel, true);
        else if (k.vk == VK_RETURN) run(MenuItem(items[sel]));
    } else if (k.vk == VK_RIGHT && level && sel < 0) {
        sel = NextMenuSel(items, -1, 1);
    }
    Invalidate();
}

// ------------------------------------------------------------------ drawing and mouse
void App::DrawMenus() {
    const f32 W = (f32)r.Width(), H = (f32)r.Height(), edge = 8 * S;
    const f32 itemH = std::floor(r.Metrics(FONT_UI).lineH + 12 * S);
    const bool anyPress = in.pressed[0] || in.pressed[1] || in.pressed[2];
    static f32 lastMx = -1, lastMy = -1;
    const bool moved = in.mx != lastMx || in.my != lastMy; // the keyboard's choice stays while the pointer rests
    lastMx = in.mx;
    lastMy = in.my;

    // a "Loading…" row that has been there for long says so
    for (int i = 0; i < (int)popup.levels.size(); i++) {
        MenuLevel &l = popup.levels[i];
        if (l.lazy != SHELLMENU_NONE && !popup.shell[l.lazy]->loaded) FillSubMenu(l, MenuItem(MenuItemsAt(i)[l.parentItem]));
    }

    // the topmost box under the pointer gets it
    int top = Hover(popup.rect) ? 0 : -1;
    for (int i = 0; i < (int)popup.levels.size(); i++) if (Hover(popup.levels[i].rect)) top = i + 1;
    // on the way into a submenu the pointer crosses other items: the open path is highlighted again once it is there
    for (int i = 0; i < top; i++) MenuSelAt(i) = popup.levels[i].parentItem;

    int hitLevel = -1, hitItem = -1, quickHit = -1;
    RectF parentBox, parentItem;
    for (int level = 0; level <= (int)popup.levels.size(); level++) {
        auto &items = MenuItemsAt(level);
        int &sel = MenuSelAt(level);
        f32 &scroll = level ? popup.levels[level - 1].scroll : popup.scroll;
        bool &ensure = level ? popup.levels[level - 1].ensureSel : popup.menuEnsureSel;
        const f32 contentH = MenuContentHeight(items);
        const f32 quickH = !level && !popup.quick.empty() ? itemH + 14 * S : 0, btn = itemH + 6 * S;
        f32 w = MenuWidth(items), h, x, y;
        if (quickH > 0) w = std::max(w, popup.quick.size() * (btn + 2 * S) + 12 * S);
        if (!level) {
            // below the anchor when it fits or has room to scroll, above when that side has clearly more
            f32 all = contentH + quickH, below = H - edge - popup.y, above = popup.y - edge;
            h = std::min(all, H - 2 * edge);
            y = all <= below || below >= above * 0.8f ? popup.y : popup.y - h;
            x = popup.x;
        } else {
            MenuLevel &l = popup.levels[level - 1];
            if (parentItem.w > 0 && MenuSelAt(level - 1) == l.parentItem) l.anchor = parentItem;
            h = std::min(contentH, H - 2 * edge);
            y = l.anchor.y - 4 * S;
            f32 right = parentBox.Right() - 3 * S, left = parentBox.x + 3 * S - w;
            bool fitsRight = right + w <= W - edge, fitsLeft = left >= edge;
            x = fitsRight || (!fitsLeft && W - parentBox.Right() >= parentBox.x) ? right : left;
        }
        x = std::max(edge, std::min(x, W - edge - w));
        y = std::max(edge, std::min(y, H - edge - h));
        RectF pr(x, y, w, h), list(x, y + quickH, w, h - quickH);
        (level ? popup.levels[level - 1].rect : popup.rect) = pr;
        const bool live = level == top;
        const f32 maxScroll = std::max(0.f, contentH - list.h);
        if (live && in.wheel != 0) scroll -= in.wheel * itemH * 3;
        if (ensure && sel >= 0) {
            f32 sy = 4 * S;
            for (int i = 0; i < sel; i++) sy += items[i].separator ? 9 * S : itemH;
            if (sy < scroll) scroll = sy;
            if (sy + itemH > scroll + list.h - 8 * S) scroll = sy + itemH - list.h + 8 * S;
        }
        ensure = false;
        scroll = Clamp(scroll, 0.f, maxScroll);

        r.Shadow(pr, 8 * S, 12 * S, 0.3f);
        r.FillRect(pr, theme.popupBg, 8 * S);
        r.StrokeRect(pr, theme.popupBorder, 1 * S, 8 * S);
        if (quickH > 0) {
            f32 qx = pr.x + 6 * S;
            for (int i = 0; i < (int)popup.quick.size(); i++) {
                MenuItem &q = popup.quick[i];
                RectF qr(qx, pr.y + 4 * S, btn, btn);
                qx += btn + 2 * S;
                bool hov = live && Hover(qr);
                if (hov) SetTooltip(HashId(&popup, 100 + i), q.hotkey.empty() ? q.label : q.label + L" (" + q.hotkey + L")");
                if (q.enabled && (hov || popup.quickSel == i)) r.FillRect(qr, theme.selection, 5 * S);
                TextOpts go; go.align = ALIGN_CENTER; go.ellipsis = false;
                r.Text(FONT_ICON_SMALL, q.glyph, qr, q.enabled ? theme.text : theme.textFaint.WithAlpha(0.6f), go);
                if (hov && q.enabled && in.released[0]) quickHit = i;
            }
            if (live && moved && in.my < list.y) sel = popup.levels.empty() ? -1 : popup.levels[0].parentItem;
            r.Line(pr.x + 10 * S, list.y - 2 * S, pr.Right() - 10 * S, list.y - 2 * S, theme.border);
        }
        int hover = -1;
        RectF selRect;
        r.PushClip(list.Shrink(1 * S));
        DrawMenuItems(items, list, list.y + 4 * S - scroll, sel, live, &hover, &selRect);
        r.PopClip();
        if (maxScroll > 0) DrawScrollbar(RectF(pr.Right() - 9 * S, list.y + 4 * S, 8 * S, list.h - 8 * S), contentH, list.h, scroll, HashId(&popup, 200 + level));
        if (live) {
            if (moved && (hover != popup.hoverItem || level != popup.hoverLevel)) {
                popup.hoverLevel = level;
                popup.hoverItem = hover;
                popup.hoverTick = GetTickCount64();
            }
            if (hover >= 0 && (moved || in.released[0]) && sel != hover) {
                sel = hover;
                popup.quickSel = -1;
                Invalidate(); // the highlight was drawn for the old one
            }
            if (hover >= 0 && in.released[0]) { hitLevel = level; hitItem = hover; }
        }
        parentBox = pr;
        parentItem = selRect;
    }

    // the press that opened the menu may be released over it
    const bool settled = GetTickCount64() - popup.openTick > 150;
    if (settled && quickHit >= 0) {
        auto fn = popup.quick[quickHit].action;
        ClosePopup();
        if (fn) fn();
        return;
    }
    if (settled && hitItem >= 0) {
        if (MenuItemsAt(hitLevel)[hitItem].HasSub()) {
            if ((int)popup.levels.size() <= hitLevel || popup.levels[hitLevel].parentItem != hitItem) OpenSubMenu(hitLevel, hitItem, false);
            return;
        }
        auto fn = MenuItemsAt(hitLevel)[hitItem].action;
        ClosePopup();
        if (fn) fn();
        return;
    }
    if (anyPress && top < 0 && !Hover(popup.rect)) {
        in.pressed[0] = in.pressed[1] = in.pressed[2] = false; // the click only dismisses the menu
        ClosePopup();
        return;
    }
    // resting on an item opens its submenu, or closes the one of another item
    if (popup.hoverTick) {
        if (GetTickCount64() - popup.hoverTick < kHoverOpenMs) { Invalidate(); return; }
        popup.hoverTick = 0;
        int level = popup.hoverLevel, item = popup.hoverItem;
        if (level != top || item < 0 || level > (int)popup.levels.size()) return;
        bool open = (int)popup.levels.size() > level && popup.levels[level].parentItem == item;
        if (open) return;
        if (MenuItemsAt(level)[item].HasSub()) OpenSubMenu(level, item, false);
        else if ((int)popup.levels.size() > level) { popup.levels.resize(level); Invalidate(); }
    }
}

// ------------------------------------------------------------------ what the menus contain
void App::ShowContextMenu(Tab *t, f32 x, f32 y, bool background) {
    if (!t) return;
    std::vector<MenuItem> m, quick;
    auto make = [&](const wchar_t *glyph, const std::wstring &label, const std::wstring &cmd, std::function<void()> fn = nullptr) {
        MenuItem it;
        it.glyph = glyph;
        it.label = label;
        it.hotkey = cmd.empty() ? L"" : HotkeyText(cmd);
        std::wstring c = cmd;
        it.action = fn ? fn : [this, c] { RunCommand(c); };
        return it;
    };
    auto add = [&](const wchar_t *glyph, const std::wstring &label, const std::wstring &cmd, std::function<void()> fn = nullptr) {
        m.push_back(make(glyph, label, cmd, fn));
    };
    auto sep = [&] { MenuItem it; it.separator = true; if (!m.empty() && !m.back().separator) m.push_back(it); };
    auto submenu = [&](const wchar_t *glyph, const std::wstring &label, std::vector<MenuItem> sub, ShellMenuKind lazy = SHELLMENU_NONE) {
        MenuItem it;
        it.glyph = glyph;
        it.label = label;
        it.sub = std::move(sub);
        it.lazy = lazy;
        m.push_back(std::move(it));
    };
    std::vector<std::wstring> sel = background ? std::vector<std::wstring>() : SelectedPaths(t);
    bool anyDir = false;
    for (auto &p : sel) if (IsDirectoryNoHang(p)) anyDir = true;
    const int id = t->id;
    const bool folderView = t->kind == VIEW_FOLDER;

    if (t->kind == VIEW_RECYCLE) {
        if (!sel.empty()) {
            add(L"\xE7A7", TL(L"Restore", L"복원"), L"RestoreTrashItems");
            add(GLYPH_CLOSE, TL(L"Delete Permanently", L"영구 삭제"), L"DeletePermanently");
            sep();
        }
        add(GLYPH_DELETE, TL(L"Empty Recycle Bin", L"휴지통 비우기"), L"EmptyTrashItems");
        add(GLYPH_REFRESH, TL(L"Refresh", L"새로 고침"), L"Refresh");
    } else if (!sel.empty()) {
        if (folderView) {
            quick.push_back(make(L"\xE8C6", TL(L"Cut", L"잘라내기"), L"Cut"));
            quick.push_back(make(L"\xE8C8", TL(L"Copy", L"복사"), L"Copy"));
            MenuItem paste = make(L"\xE77F", TL(L"Paste", L"붙여넣기"), L"Paste");
            if (anyDir && sel.size() == 1) {
                std::wstring dest = sel[0];
                paste = make(L"\xE77F", TL(L"Paste Into Folder", L"폴더에 붙여넣기"), L"", [this, dest] {
                    std::vector<std::wstring> files; bool cut = false;
                    if (ClipboardGetFiles(hwnd, files, &cut)) FileOperation(hwnd, cut ? FOP_MOVE : FOP_COPY, files, dest, nullptr);
                });
            }
            paste.enabled = ClipboardHasFiles();
            quick.push_back(paste);
            quick.push_back(make(L"\xE8AC", TL(L"Rename", L"이름 바꾸기"), L"Rename"));
            quick.push_back(make(L"\xE72D", TL(L"Share", L"공유"), L"Share"));
            quick.push_back(make(GLYPH_DELETE, TL(L"Move to Recycle Bin", L"휴지통으로 이동"), L"Trash"));
        }
        add(L"\xE8E5", TL(L"Open", L"열기"), L"Open");
        if (t->recursive && sel.size() == 1) { // a subfolder search result: go to where it lives
            std::wstring p = sel[0];
            add(L"\xE8DA", TL(L"Open File Location", L"파일 위치로 이동"), L"", [this, id, p] {
                Tab *tt = FindTab(id);
                if (!tt) return;
                if (CurTab() == tt) EndFilter(true); // leaves the search, also when the file is right in this folder
                Navigate(tt, PathParent(p), true, p);
            });
        }
        if (anyDir) {
            add(L"\xE8A7", TL(L"Open in New Tab", L"새 탭에서 열기"), L"OpenInTab");
            add(GLYPH_SPLIT_R, TL(L"Open in Right Split", L"오른쪽 분할 창에서 열기"), L"OpenInRightSplit");
        } else if (sel.size() == 1) {
            std::wstring p = sel[0];
            submenu(L"\xE7AC", TL(L"Open With", L"연결 프로그램"),
                    {make(GLYPH_MORE, TL(L"Choose Another App…", L"다른 앱 선택…"), L"", [this, p] { ShellOpenWith(hwnd, p); })}, SHELLMENU_OPENWITH);
        }
        sep();
        if (folderView) add(L"\xE7C4", TL(L"Duplicate", L"복제"), L"Duplicate");
        add(L"\xE71B", TL(L"Copy Path", L"경로 복사"), L"CopyPath");
        if (folderView) add(GLYPH_CLOSE, TL(L"Delete Permanently", L"영구 삭제"), L"DeletePermanently");
        sep();
        if (anyDir && sel.size() == 1) {
            std::wstring p = sel[0];
            add(IsBookmarked(p) ? GLYPH_STAR_FILL : GLYPH_STAR, IsBookmarked(p) ? TL(L"Remove Bookmark", L"즐겨찾기 제거") : TL(L"Add Bookmark", L"즐겨찾기 추가"), L"",
                [this, p] { ToggleBookmark(p); });
        }
        add(L"\xE838", TL(L"Show in Explorer", L"탐색기에서 보기"), L"", [this, sel] { OpenExplorerAt(PathParent(sel[0]), sel[0]); });
        add(L"\xE946", TL(L"Properties", L"속성"), L"Properties", [this, sel] { ShellProperties(hwnd, sel); });
    } else {
        if (folderView) {
            MenuItem paste = make(L"\xE77F", TL(L"Paste", L"붙여넣기"), L"Paste");
            paste.enabled = ClipboardHasFiles();
            quick.push_back(paste);
            quick.push_back(make(L"\xE8F4", TL(L"New Folder", L"새 폴더"), L"CreateFolder"));
            quick.push_back(make(GLYPH_REFRESH, TL(L"Refresh", L"새로 고침"), L"Refresh"));
            submenu(L"\xE710", TL(L"New", L"새로 만들기"),
                    {make(L"\xE8F4", TL(L"Folder", L"폴더"), L"CreateFolder"), make(L"\xE7C3", TL(L"Empty File", L"빈 파일"), L"CreateFile")}, SHELLMENU_NEW);
            sep();
        }
        auto ticked = [&](MenuItem it, bool on) { it.checked = on; return it; };
        auto lineTo = [](std::vector<MenuItem> &v) { MenuItem it; it.separator = true; v.push_back(it); };
        bool icons = t->viewMode == LV_ICONS;
        submenu(L"\xE8A9", TL(L"View", L"보기"), {
            ticked(make(nullptr, TL(L"Details", L"자세히"), L"ViewDetails"), t->viewMode == LV_DETAILS),
            ticked(make(nullptr, TL(L"Tree", L"트리"), L"ViewTree"), t->viewMode == LV_TREE),
            ticked(make(nullptr, TL(L"List", L"목록"), L"ViewList"), t->viewMode == LV_LIST),
            ticked(make(nullptr, TL(L"Medium Icons", L"보통 아이콘"), L"ViewIconsMedium"), icons && t->iconSize < 72),
            ticked(make(nullptr, TL(L"Large Icons", L"큰 아이콘"), L"ViewIconsLarge"), icons && t->iconSize >= 72 && t->iconSize < 176),
            ticked(make(nullptr, TL(L"Extra Large Icons", L"아주 큰 아이콘"), L"ViewIconsExtraLarge"), icons && t->iconSize >= 176)});
        struct Key { const wchar_t *label, *cmd; int key; };
        std::vector<Key> sorts, groups;
        if (folderView) {
            sorts = {{TL(L"Name", L"이름"), L"SortByName", SORT_NAME}, {TL(L"Date Modified", L"수정한 날짜"), L"SortByDateModified", SORT_MODIFIED},
                     {TL(L"Type", L"유형"), L"SortByType", SORT_TYPE}, {TL(L"Size", L"크기"), L"SortBySize", SORT_SIZE},
                     {TL(L"Date Created", L"만든 날짜"), L"SortByDateCreated", SORT_CREATED}};
            groups = {{TL(L"None", L"없음"), L"GroupByNone", GROUP_NONE}, {TL(L"Name", L"이름"), L"GroupByName", GROUP_NAME},
                      {TL(L"Type", L"유형"), L"GroupByType", GROUP_TYPE}, {TL(L"Date Modified", L"수정한 날짜"), L"GroupByDateModified", GROUP_MODIFIED},
                      {TL(L"Size", L"크기"), L"GroupBySize", GROUP_SIZE}};
        } else {
            sorts = {{TL(L"Name", L"이름"), L"SortByName", SORT_NAME}, {TL(L"Free Space", L"남은 공간"), L"SortByFreeSpace", SORT_FREE},
                     {TL(L"Percent Full", L"사용률"), L"SortByPercentFull", SORT_PERCENT}};
            groups = {{TL(L"None", L"없음"), L"GroupByNone", GROUP_NONE}, {TL(L"File System", L"파일 시스템"), L"GroupByFileSystem", GROUP_FS},
                      {TL(L"Percent Full", L"사용률"), L"GroupByPercentFull", GROUP_PERCENT}};
        }
        std::vector<MenuItem> v;
        for (auto &k : sorts) v.push_back(ticked(make(nullptr, k.label, k.cmd), t->sort == k.key));
        lineTo(v);
        for (int desc = 0; desc < 2; desc++)
            v.push_back(ticked(make(nullptr, desc ? TL(L"Descending", L"내림차순") : TL(L"Ascending", L"오름차순"), L"", [this, id, desc] {
                if (Tab *tt = FindTab(id)) { tt->desc = desc != 0; tt->rowsDirty = true; sessionDirty = true; Invalidate(); }
            }), t->desc == (desc != 0)));
        submenu(L"\xE8CB", TL(L"Sort By", L"정렬 기준"), std::move(v));
        v.clear();
        for (auto &k : groups) v.push_back(ticked(make(nullptr, k.label, k.cmd), t->group == k.key));
        submenu(L"\xF168", TL(L"Group By", L"그룹 기준"), std::move(v));
        sep();
        if (folderView) {
            std::wstring p = t->path;
            add(IsBookmarked(p) ? GLYPH_STAR_FILL : GLYPH_STAR, IsBookmarked(p) ? TL(L"Remove Bookmark", L"즐겨찾기 제거") : TL(L"Add Bookmark", L"즐겨찾기 추가"), L"BookmarksToggle");
            add(L"\xE756", TL(L"Open Terminal Here", L"여기서 터미널 열기"), L"OpenConsole");
            add(L"\xE838", TL(L"Open in File Explorer", L"파일 탐색기에서 열기"), L"OpenFileExplorer");
            add(L"\xE946", TL(L"Properties", L"속성"), L"", [this, p] { ShellProperties(hwnd, {p}); });
        } else add(GLYPH_REFRESH, TL(L"Refresh", L"새로 고침"), L"Refresh");
    }
    if (t->kind != VIEW_RECYCLE && (folderView || !sel.empty())) {
        sep();
        submenu(GLYPH_MORE, T(S_MoreOptions), {}, SHELLMENU_ALL);
    }
    while (!m.empty() && m.back().separator) m.pop_back();
    OpenMenu(std::move(m), x, y);
    popup.quick = std::move(quick);
    popup.shellFolder = folderView ? t->path : L"";
    popup.shellItems = std::move(sel);
    popup.shellExtended = in.shift;
    popup.shellTabId = id;
}
