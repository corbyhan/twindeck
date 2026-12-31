// The "Share" command of Explorer's menu (Windows.ModernShare) fails outside Explorer with "invalid window handle", so this
// asks for the window's own share interface instead, as rustyfiles (MIT) does.
// C++/WinRT includes <experimental/coroutine> in C++17, an error since Visual Studio 2026; no coroutines are used here
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#include "share.h"
#include "fs.h"
#include "jobs.h"
#include <unknwn.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <shobjidl_core.h>

using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::Storage;
using ItemList = winrt::Windows::Foundation::Collections::IVector<IStorageItem>;

static void ShowFor(HWND owner, const ItemList &items, const std::wstring &title) {
    // a window's manager keeps its handlers: the one of the last time is taken off first
    static DataTransferManager last{nullptr};
    static winrt::event_token token;
    auto interop = winrt::get_activation_factory<DataTransferManager, IDataTransferManagerInterop>();
    DataTransferManager manager{nullptr};
    winrt::check_hresult(interop->GetForWindow(owner, winrt::guid_of<DataTransferManager>(), winrt::put_abi(manager)));
    if (last) last.DataRequested(token);
    last = nullptr;
    token = manager.DataRequested([items, title](const DataTransferManager &, const DataRequestedEventArgs &args) {
        DataPackage data = args.Request().Data();
        data.Properties().Title(title);
        data.SetStorageItems(items, true);
        Log(L"Share: %u item(s) handed over", items.Size());
    });
    last = manager;
    winrt::check_hresult(interop->ShowShareUIForWindow(owner));
}

void ShareFiles(HWND owner, const std::vector<std::wstring> &paths, const std::wstring &title, std::function<void()> failed) {
    if (paths.empty()) return;
    JobSubmit([=] {
        auto fail = [failed](const winrt::hresult_error &e) {
            Log(L"Share failed (0x%08X)", (unsigned)e.code());
            if (failed) failed();
        };
        try {
            ItemList items = winrt::single_threaded_vector<IStorageItem>();
            for (auto &p : paths) {
                if (IsDirectory(p)) items.Append(StorageFolder::GetFolderFromPathAsync(p).get());
                else items.Append(StorageFile::GetFileFromPathAsync(p).get());
            }
            MainPost([=] {
                try { ShowFor(owner, items, title); } catch (const winrt::hresult_error &e) { fail(e); }
            });
        } catch (const winrt::hresult_error &e) {
            MainPost([fail, e] { fail(e); });
        }
    });
}
