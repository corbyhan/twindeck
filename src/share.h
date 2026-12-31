// Windows' share window for files and folders
#pragma once
#include "common.h"

// Call on the thread of `owner`. The files are looked up in the background, then the window opens over `owner`.
// `failed` runs on the UI thread when Windows cannot share them.
void ShareFiles(HWND owner, const std::vector<std::wstring> &paths, const std::wstring &title, std::function<void()> failed);
