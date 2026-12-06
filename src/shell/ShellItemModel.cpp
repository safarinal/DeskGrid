#include "shell/ShellItemModel.h"
#include "util/WinUtil.h"

#include <shlwapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <filesystem>

namespace deskgrid::shell {

using Microsoft::WRL::ComPtr;

namespace {

std::atomic<uint64_t> g_nextRuntimeId{ 1 };

uint64_t NextRuntimeId() {
    return g_nextRuntimeId.fetch_add(1, std::memory_order_relaxed);
}

// Pick a collision-free name in destDir while strictly preserving original extension (for files) or folder name (for directories).
std::wstring ChooseUniqueDestName(const std::wstring& destDir, const std::wstring& srcPath, bool isDir) {
    std::filesystem::path src(srcPath);
    std::wstring baseName = src.filename().wstring();
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(destDir) / baseName, ec)) {
        return baseName;
    }

    std::wstring stem = isDir ? baseName : src.stem().wstring();
    std::wstring ext = isDir ? L"" : src.extension().wstring();
    for (int i = 2; i < 10000; ++i) {
        std::wstring candidate = stem + L" (" + std::to_wstring(i) + L")" + ext;
        if (!std::filesystem::exists(std::filesystem::path(destDir) / candidate, ec)) {
            return candidate;
        }
    }
    return baseName;
}

// Helper: move a file OR folder cleanly using Windows IFileOperation while strictly preserving
// exact file format / extension / folder directory structure (immune to recursive child PostMoveItem callbacks!).
// When allowInteractiveElevation == true (used for C:\Users\Public\Desktop), allows Windows's native UAC prompt
// if standard non-elevated move fails with access denied.
bool ShellMoveFileToDir(
    const std::wstring& srcPath,
    const std::wstring& destDir,
    std::wstring& outMovedPath,
    HWND ownerHwnd = nullptr,
    bool allowInteractiveElevation = false)
{
    std::error_code ec;
    if (!std::filesystem::exists(srcPath, ec)) {
        return false;
    }
    const bool srcWasDir = std::filesystem::is_directory(srcPath, ec);
    std::filesystem::create_directories(destDir, ec);

    const std::wstring targetName = ChooseUniqueDestName(destDir, srcPath, srcWasDir);
    const std::filesystem::path expectedFinal = std::filesystem::path(destDir) / targetName;

    auto tryOnce = [&](bool interactive) -> bool {
        ComPtr<IFileOperation> op;
        if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) {
            return false;
        }
        if (ownerHwnd) {
            if (interactive) SetForegroundWindow(ownerHwnd);
            op->SetOwnerWindow(ownerHwnd);
        }
        DWORD flags = FOF_NOCONFIRMATION | FOF_RENAMEONCOLLISION | FOFX_NOMINIMIZEBOX;
        if (!interactive) {
            flags |= FOF_SILENT | FOF_NOERRORUI;
        }
        op->SetOperationFlags(flags);

        ComPtr<IShellItem> srcItem;
        ComPtr<IShellItem> dstFolder;
        if (FAILED(SHCreateItemFromParsingName(srcPath.c_str(), nullptr, IID_PPV_ARGS(&srcItem)))) {
            return false;
        }
        if (FAILED(SHCreateItemFromParsingName(destDir.c_str(), nullptr, IID_PPV_ARGS(&dstFolder)))) {
            return false;
        }

        // Sink strictly filters for the ROOT srcItem only (ignores nested child file callbacks during folder moves!)
        class RootMoveSink final : public IFileOperationProgressSink {
        public:
            ComPtr<IShellItem> rootSrc;
            std::wstring rootFinalPath;
            bool rootMatched = false;

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
                if (!ppv) return E_POINTER;
                if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
                    *ppv = static_cast<IFileOperationProgressSink*>(this);
                    return S_OK;
                }
                *ppv = nullptr;
                return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
            ULONG STDMETHODCALLTYPE Release() override { return 1; }
            HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem* psiItem, IShellItem*, LPCWSTR, HRESULT hrMove, IShellItem* psiNewlyCreated) override {
                if (rootMatched || FAILED(hrMove) || !psiItem || !psiNewlyCreated || !rootSrc) return S_OK;
                int order = -1;
                if (SUCCEEDED(psiItem->Compare(rootSrc.Get(), SICHINT_CANONICAL, &order)) && order == 0) {
                    PWSTR p = nullptr;
                    if (SUCCEEDED(psiNewlyCreated->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                        rootFinalPath = p;
                        CoTaskMemFree(p);
                        rootMatched = true;
                    }
                }
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
        };

        RootMoveSink sink;
        sink.rootSrc = srcItem;
        DWORD cookie = 0;
        op->Advise(&sink, &cookie);
        HRESULT hr = op->MoveItem(srcItem.Get(), dstFolder.Get(), targetName.c_str(), nullptr);
        if (SUCCEEDED(hr)) {
            hr = op->PerformOperations();
        }
        op->Unadvise(cookie);

        if (FAILED(hr)) {
            return false;
        }

        // Verify source is actually GONE (single occurrence — never leave a clone on Desktop!)
        if (std::filesystem::exists(srcPath, ec)) {
            return false;
        }

        std::wstring candidatePath;
        if (sink.rootMatched && !sink.rootFinalPath.empty() &&
            std::filesystem::exists(sink.rootFinalPath, ec) &&
            std::filesystem::is_directory(sink.rootFinalPath, ec) == srcWasDir) {
            candidatePath = sink.rootFinalPath;
        } else if (std::filesystem::exists(expectedFinal, ec) &&
                   std::filesystem::is_directory(expectedFinal, ec) == srcWasDir) {
            candidatePath = expectedFinal.wstring();
        } else {
            return false;
        }

        // Guarantee exact type/format invariant: directory must stay directory, file must keep original extension!
        if (!srcWasDir) {
            std::wstring oldExt = std::filesystem::path(srcPath).extension().wstring();
            std::wstring newExt = std::filesystem::path(candidatePath).extension().wstring();
            if (_wcsicmp(oldExt.c_str(), newExt.c_str()) != 0) {
                return false;
            }
        }

        outMovedPath = candidatePath;
        return true;
    };

    if (tryOnce(false)) {
        return true;
    }
    if (allowInteractiveElevation && std::filesystem::exists(srcPath, ec)) {
        return tryOnce(true);
    }
    return false;
}

std::wstring SanitizeFileName(std::wstring name) {
    for (wchar_t& c : name) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|' || c < 0x20) {
            c = L'_';
        }
    }
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) {
        name.pop_back();
    }
    if (name.empty()) name = L"WebLink";
    if (name.size() > 64) name.resize(64);
    return name;
}

// Subclass proc to forward WM_INITMENUPOPUP / WM_DRAWITEM / WM_MEASUREITEM / WM_MENUCHAR
// to IContextMenu2 / IContextMenu3 so Shell extension submenus (7-Zip, Open With, etc.) render cleanly.
struct ContextMenuHook {
    IContextMenu2* cm2 = nullptr;
    IContextMenu3* cm3 = nullptr;
    WNDPROC prevProc = nullptr;
};

static ContextMenuHook* g_activeMenuHook = nullptr;

LRESULT CALLBACK ContextMenuSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_activeMenuHook) {
        if (g_activeMenuHook->cm3) {
            LRESULT res = 0;
            if (SUCCEEDED(g_activeMenuHook->cm3->HandleMenuMsg2(msg, wParam, lParam, &res))) {
                return res;
            }
        } else if (g_activeMenuHook->cm2) {
            if (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM) {
                if (SUCCEEDED(g_activeMenuHook->cm2->HandleMenuMsg(msg, wParam, lParam))) {
                    return 0;
                }
            }
        }
        if (g_activeMenuHook->prevProc) {
            return CallWindowProcW(g_activeMenuHook->prevProc, hwnd, msg, wParam, lParam);
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

deskgrid::json::Value GridItem::ToJson() const {
    deskgrid::json::Object obj;
    obj["displayName"] = util::WideToUtf8(displayName);
    obj["filePath"] = util::WideToUtf8(filePath);
    obj["pidlBase64"] = pidlBase64;
    obj["originalDesktopPath"] = util::WideToUtf8(originalDesktopPath);
    obj["isVaulted"] = isVaulted;
    obj["isVirtual"] = isVirtual;
    return deskgrid::json::Value(std::move(obj));
}

std::optional<GridItem> GridItem::FromJson(const deskgrid::json::Value& v) {
    if (!v.IsObject()) return std::nullopt;
    GridItem item;
    item.runtimeId = NextRuntimeId();
    if (auto* p = v.Find("displayName")) item.displayName = util::Utf8ToWide(p->AsString());
    if (auto* p = v.Find("filePath")) item.filePath = util::Utf8ToWide(p->AsString());
    if (auto* p = v.Find("pidlBase64")) item.pidlBase64 = p->AsString();
    if (auto* p = v.Find("originalDesktopPath")) item.originalDesktopPath = util::Utf8ToWide(p->AsString());
    if (auto* p = v.Find("isVaulted")) item.isVaulted = p->AsBool(false);
    if (auto* p = v.Find("isVirtual")) item.isVirtual = p->AsBool(false);
    if (item.filePath.empty() && item.pidlBase64.empty()) {
        return std::nullopt;
    }
    if (item.displayName.empty() && !item.filePath.empty()) {
        item.displayName = std::filesystem::path(item.filePath).stem().wstring();
    }
    return item;
}

std::string SerializePidlToBase64(LPCITEMIDLIST pidl) {
    if (!pidl) return {};
    ComPtr<IStream> stm;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stm))) return {};
    if (FAILED(ILSaveToStream(stm.Get(), pidl))) return {};

    HGLOBAL hMem = nullptr;
    if (FAILED(GetHGlobalFromStream(stm.Get(), &hMem)) || !hMem) return {};
    STATSTG st{};
    if (FAILED(stm->Stat(&st, STATFLAG_NONAME))) return {};
    const size_t len = static_cast<size_t>(st.cbSize.QuadPart);
    void* ptr = GlobalLock(hMem);
    if (!ptr) return {};
    std::string b64 = util::Base64Encode(static_cast<const uint8_t*>(ptr), len);
    GlobalUnlock(hMem);
    return b64;
}

PIDLIST_ABSOLUTE DeserializePidlFromBase64(const std::string& b64) {
    if (b64.empty()) return nullptr;
    std::vector<uint8_t> bytes = util::Base64Decode(b64);
    if (bytes.empty()) return nullptr;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!hMem) return nullptr;
    void* ptr = GlobalLock(hMem);
    if (!ptr) {
        GlobalFree(hMem);
        return nullptr;
    }
    memcpy(ptr, bytes.data(), bytes.size());
    GlobalUnlock(hMem);

    ComPtr<IStream> stm;
    if (FAILED(CreateStreamOnHGlobal(hMem, TRUE, &stm))) {
        GlobalFree(hMem);
        return nullptr;
    }
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(ILLoadFromStreamEx(stm.Get(), &pidl))) {
        return nullptr;
    }
    return pidl;
}

PIDLIST_ABSOLUTE ResolveItemPidl(const GridItem& item) {
    if (!item.filePath.empty()) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(item.filePath.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            return pidl;
        }
    }
    return DeserializePidlFromBase64(item.pidlBase64);
}

std::optional<GridItem> CreateItemFromPidl(
    LPCITEMIDLIST pidl,
    const std::wstring& vaultDir,
    bool allowVaultDesktopMove,
    HWND ownerHwnd)
{
    if (!pidl) return std::nullopt;

    ComPtr<IShellItem> shItem;
    if (FAILED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&shItem)))) {
        return std::nullopt;
    }

    GridItem item;
    item.runtimeId = NextRuntimeId();

    PWSTR normalName = nullptr;
    if (SUCCEEDED(shItem->GetDisplayName(SIGDN_NORMALDISPLAY, &normalName)) && normalName) {
        item.displayName = normalName;
        CoTaskMemFree(normalName);
    }

    PWSTR fsPath = nullptr;
    if (SUCCEEDED(shItem->GetDisplayName(SIGDN_FILESYSPATH, &fsPath)) && fsPath && fsPath[0] != L'\0') {
        std::wstring origPath(fsPath);
        CoTaskMemFree(fsPath);
        item.isVirtual = false;

        // STRICT SINGLE-OCCURRENCE RULE:
        // Any item residing on User Desktop OR Public Desktop MUST actually move off the Desktop into vaultDir.
        // If moving off Desktop fails or UAC is cancelled, return std::nullopt so it NEVER creates a duplicate "分身"!
        const bool onUserDesktop = util::IsDirectChildOfDesktop(origPath);
        const bool onPublicDesktop = util::IsDirectChildOfPublicDesktop(origPath);
        if (allowVaultDesktopMove && !vaultDir.empty() && (onUserDesktop || onPublicDesktop)) {
            std::wstring movedPath;
            if (ShellMoveFileToDir(origPath, vaultDir, movedPath, ownerHwnd, onPublicDesktop)) {
                item.isVaulted = true;
                item.originalDesktopPath = origPath;
                item.filePath = movedPath;

                PIDLIST_ABSOLUTE newPidl = nullptr;
                if (SUCCEEDED(SHParseDisplayName(movedPath.c_str(), nullptr, &newPidl, 0, nullptr)) && newPidl) {
                    item.pidlBase64 = SerializePidlToBase64(newPidl);
                    ComPtr<IShellItem> movedShell;
                    if (SUCCEEDED(SHCreateItemFromIDList(newPidl, IID_PPV_ARGS(&movedShell)))) {
                        PWSTR mn = nullptr;
                        if (SUCCEEDED(movedShell->GetDisplayName(SIGDN_NORMALDISPLAY, &mn)) && mn) {
                            item.displayName = mn;
                            CoTaskMemFree(mn);
                        }
                    }
                    ILFree(newPidl);
                }
                return item;
            }
            // Move failed or user cancelled UAC -> refuse to create a duplicate clone!
            return std::nullopt;
        }

        // Non-desktop path (e.g. D:\ or E:\ project folder): not shown on Desktop, so keep as safe reference!
        item.filePath = origPath;
        item.pidlBase64 = SerializePidlToBase64(pidl);
    } else {
        // Pure virtual Shell object (This PC, Recycle Bin, Control Panel, Network, UWP AppsFolder, etc.)
        if (fsPath) CoTaskMemFree(fsPath);
        item.isVirtual = true;
        item.isVaulted = false;
        item.pidlBase64 = SerializePidlToBase64(pidl);
    }

    if (item.displayName.empty()) {
        item.displayName = L"Item";
    }
    return item;
}

std::optional<GridItem> CreateItemFromPath(
    const std::wstring& path,
    const std::wstring& vaultDir,
    bool allowVaultDesktopMove,
    HWND ownerHwnd)
{
    if (path.empty()) return std::nullopt;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) {
        return std::nullopt;
    }
    auto item = CreateItemFromPidl(pidl, vaultDir, allowVaultDesktopMove, ownerHwnd);
    ILFree(pidl);
    return item;
}

std::vector<GridItem> BatchVaultPublicDesktopItems(
    HWND ownerHwnd,
    const std::vector<std::wstring>& publicDesktopPaths,
    const std::wstring& vaultDir)
{
    std::vector<GridItem> results;
    if (publicDesktopPaths.empty() || vaultDir.empty()) return results;

    std::error_code ec;
    std::filesystem::create_directories(vaultDir, ec);

    struct PlannedMove {
        std::wstring origPath;
        std::wstring targetName;
        std::filesystem::path expectedFinal;
        bool wasDir = false;
    };

    std::vector<PlannedMove> plan;
    plan.reserve(publicDesktopPaths.size());
    for (const auto& orig : publicDesktopPaths) {
        if (!std::filesystem::exists(orig, ec)) continue;
        bool isDir = std::filesystem::is_directory(orig, ec);
        std::wstring tname = ChooseUniqueDestName(vaultDir, orig, isDir);
        plan.push_back(PlannedMove{ orig, tname, std::filesystem::path(vaultDir) / tname, isDir });
    }
    if (plan.empty()) return results;

    auto runBatch = [&](bool interactive) {
        ComPtr<IFileOperation> op;
        if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op) {
            return;
        }
        if (ownerHwnd) {
            if (interactive) SetForegroundWindow(ownerHwnd);
            op->SetOwnerWindow(ownerHwnd);
        }
        DWORD flags = FOF_NOCONFIRMATION | FOF_RENAMEONCOLLISION | FOFX_NOMINIMIZEBOX;
        if (!interactive) flags |= FOF_SILENT | FOF_NOERRORUI;
        op->SetOperationFlags(flags);

        ComPtr<IShellItem> dstFolder;
        if (FAILED(SHCreateItemFromParsingName(vaultDir.c_str(), nullptr, IID_PPV_ARGS(&dstFolder))) || !dstFolder) {
            return;
        }

        bool queuedAny = false;
        for (const auto& pm : plan) {
            if (!std::filesystem::exists(pm.origPath, ec)) continue;
            ComPtr<IShellItem> srcItem;
            if (SUCCEEDED(SHCreateItemFromParsingName(pm.origPath.c_str(), nullptr, IID_PPV_ARGS(&srcItem))) && srcItem) {
                if (SUCCEEDED(op->MoveItem(srcItem.Get(), dstFolder.Get(), pm.targetName.c_str(), nullptr))) {
                    queuedAny = true;
                }
            }
        }
        if (queuedAny) {
            op->PerformOperations();
        }
    };

    // Try silent first; if standard non-elevated permission kept any Public Desktop items in place,
    // invoke ONE single interactive UAC batch for all remaining Public Desktop items together!
    runBatch(false);
    bool anyRemaining = false;
    for (const auto& pm : plan) {
        if (std::filesystem::exists(pm.origPath, ec)) {
            anyRemaining = true;
            break;
        }
    }
    if (anyRemaining) {
        runBatch(true);
    }

    // Collect ONLY items that genuinely moved off Public Desktop into vaultDir (zero clones!)
    for (const auto& pm : plan) {
        if (std::filesystem::exists(pm.origPath, ec)) {
            continue; // Still on Desktop (e.g. user clicked Cancel on UAC) -> NEVER duplicate!
        }
        if (!std::filesystem::exists(pm.expectedFinal, ec) ||
            std::filesystem::is_directory(pm.expectedFinal, ec) != pm.wasDir) {
            continue;
        }
        if (auto item = CreateItemFromPath(pm.expectedFinal.wstring(), vaultDir, false, ownerHwnd)) {
            item->isVaulted = true;
            item->originalDesktopPath = pm.origPath;
            results.push_back(std::move(*item));
        }
    }

    return results;
}

std::optional<GridItem> CreateItemFromUrl(
    const std::wstring& url,
    const std::wstring& titleHint,
    const std::wstring& vaultDir)
{
    if (url.empty() || vaultDir.empty()) return std::nullopt;
    std::error_code ec;
    std::filesystem::create_directories(vaultDir, ec);

    std::wstring base = titleHint.empty() ? url : titleHint;
    if (base.rfind(L"https://", 0) == 0) base.erase(0, 8);
    else if (base.rfind(L"http://", 0) == 0) base.erase(0, 7);
    base = SanitizeFileName(base);

    std::filesystem::path urlPath = std::filesystem::path(vaultDir) / (base + L".url");
    int suffix = 1;
    while (std::filesystem::exists(urlPath, ec)) {
        urlPath = std::filesystem::path(vaultDir) / (base + L" (" + std::to_wstring(suffix++) + L").url");
    }

    std::string content = "[InternetShortcut]\r\nURL=" + util::WideToUtf8(url) + "\r\n";
    if (!util::AtomicWriteUtf8File(urlPath.wstring(), content)) {
        return std::nullopt;
    }

    auto item = CreateItemFromPath(urlPath.wstring(), vaultDir, false);
    if (item) {
        item->isVaulted = true;
        item->originalDesktopPath = (std::filesystem::path(util::GetUserDesktopPath()) / urlPath.filename()).wstring();
    }
    return item;
}

bool MoveVaultedItemToFolder(GridItem& item, const std::wstring& destVaultDir) {
    if (!item.isVaulted || item.filePath.empty() || destVaultDir.empty()) {
        return true;
    }
    std::filesystem::path curParent = std::filesystem::path(item.filePath).parent_path();
    if (util::PathsEqualCaseInsensitive(curParent.wstring(), destVaultDir)) {
        return true;
    }
    std::wstring movedPath;
    if (!ShellMoveFileToDir(item.filePath, destVaultDir, movedPath)) {
        return false;
    }
    item.filePath = movedPath;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(movedPath.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
        item.pidlBase64 = SerializePidlToBase64(pidl);
        ILFree(pidl);
    }
    return true;
}

bool LaunchGridItem(HWND hwnd, const GridItem& item) {
    PIDLIST_ABSOLUTE pidl = ResolveItemPidl(item);
    if (!pidl) {
        if (!item.filePath.empty()) {
            HINSTANCE res = ShellExecuteW(hwnd, L"open", item.filePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return reinterpret_cast<INT_PTR>(res) > 32;
        }
        return false;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_LOG_USAGE;
    sei.hwnd = hwnd;
    sei.lpVerb = nullptr; // Use default verb so UWP apps, Control Panel, Recycle Bin, folders, files all open properly
    sei.lpIDList = pidl;
    sei.nShow = SW_SHOWNORMAL;
    BOOL ok = ShellExecuteExW(&sei);
    ILFree(pidl);
    return ok != FALSE;
}

bool RestoreItemToDesktop(GridItem& item) {
    if (!item.isVaulted || item.filePath.empty()) {
        return false;
    }
    std::wstring desktopDir = util::GetUserDesktopPath();
    if (desktopDir.empty()) return false;

    std::wstring restoredPath;
    if (!ShellMoveFileToDir(item.filePath, desktopDir, restoredPath)) {
        return false;
    }
    item.filePath = restoredPath;
    item.isVaulted = false;
    item.originalDesktopPath.clear();
    return true;
}

bool DeleteOrRemoveItem(HWND hwnd, const GridItem& item) {
    if (!item.isVaulted || item.filePath.empty()) {
        // Non-vaulted external references and virtual items are simply removed from the grid
        // without touching the user's original files on D:/E: or system folders.
        return true;
    }

    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) {
        return false;
    }
    op->SetOwnerWindow(hwnd);
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION | FOFX_RECYCLEONDELETE);

    ComPtr<IShellItem> shItem;
    if (FAILED(SHCreateItemFromParsingName(item.filePath.c_str(), nullptr, IID_PPV_ARGS(&shItem)))) {
        // File already missing on disk -> allow removing stale entry cleanly
        return true;
    }
    if (FAILED(op->DeleteItem(shItem.Get(), nullptr))) {
        return false;
    }
    return SUCCEEDED(op->PerformOperations());
}

bool PermanentlyDeleteVaultPath(const std::wstring& vaultFilePath) {
    if (vaultFilePath.empty()) return true;
    std::error_code ec;
    if (!std::filesystem::exists(vaultFilePath, ec)) {
        return true;
    }

    // Use IFileOperation WITHOUT FOF_ALLOWUNDO / FOFX_RECYCLEONDELETE so it deletes permanently
    // (handles read-only attributes & nested folders cleanly without leaving any copy in vault or Recycle Bin).
    ComPtr<IFileOperation> op;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op) {
        op->SetOperationFlags(FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOFX_NOMINIMIZEBOX);
        ComPtr<IShellItem> shItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(vaultFilePath.c_str(), nullptr, IID_PPV_ARGS(&shItem))) && shItem) {
            if (SUCCEEDED(op->DeleteItem(shItem.Get(), nullptr))) {
                op->PerformOperations();
            }
        }
    }

    if (!std::filesystem::exists(vaultFilePath, ec)) {
        return true;
    }
    // Fallback direct Win32/filesystem removal
    SetFileAttributesW(vaultFilePath.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::filesystem::remove_all(vaultFilePath, ec);
    return !std::filesystem::exists(vaultFilePath, ec);
}

bool RenameGridItem(HWND hwnd, GridItem& item, const std::wstring& newDisplayName) {
    std::wstring trimmed = newDisplayName;
    while (!trimmed.empty() && trimmed.front() == L' ') trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && trimmed.back() == L' ') trimmed.pop_back();
    if (trimmed.empty()) return false;

    if (!item.isVaulted || item.filePath.empty()) {
        item.displayName = trimmed;
        return true;
    }

    // Preserve exact original file extension for files if omitted; NEVER touch folder names!
    std::error_code ec;
    std::filesystem::path oldPath(item.filePath);
    const bool isDir = std::filesystem::is_directory(oldPath, ec);
    std::wstring newFileName = trimmed;
    if (!isDir) {
        std::wstring ext = oldPath.extension().wstring();
        if (!ext.empty()) {
            const bool alreadyHasExt = (newFileName.size() >= ext.size() &&
                _wcsicmp(newFileName.c_str() + newFileName.size() - ext.size(), ext.c_str()) == 0);
            if (!alreadyHasExt) {
                newFileName += ext;
            }
        }
    }

    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) {
        return false;
    }
    op->SetOwnerWindow(hwnd);
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOERRORUI | FOF_RENAMEONCOLLISION);

    ComPtr<IShellItem> shItem;
    if (FAILED(SHCreateItemFromParsingName(item.filePath.c_str(), nullptr, IID_PPV_ARGS(&shItem)))) {
        return false;
    }

    if (FAILED(op->RenameItem(shItem.Get(), newFileName.c_str(), nullptr))) {
        return false;
    }
    if (FAILED(op->PerformOperations())) {
        return false;
    }

    std::filesystem::path renamedPath = oldPath.parent_path() / newFileName;
    if (std::filesystem::exists(renamedPath, ec)) {
        item.filePath = renamedPath.wstring();
        PIDLIST_ABSOLUTE newPidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(item.filePath.c_str(), nullptr, &newPidl, 0, nullptr)) && newPidl) {
            item.pidlBase64 = SerializePidlToBase64(newPidl);
            ComPtr<IShellItem> renamedShell;
            if (SUCCEEDED(SHCreateItemFromIDList(newPidl, IID_PPV_ARGS(&renamedShell)))) {
                PWSTR dn = nullptr;
                if (SUCCEEDED(renamedShell->GetDisplayName(SIGDN_NORMALDISPLAY, &dn)) && dn) {
                    item.displayName = dn;
                    CoTaskMemFree(dn);
                }
            }
            ILFree(newPidl);
        }
    } else {
        item.displayName = trimmed;
    }
    return true;
}

bool OpenItemLocation(const GridItem& item) {
    PIDLIST_ABSOLUTE pidl = ResolveItemPidl(item);
    if (!pidl) return false;
    HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
    ILFree(pidl);
    return SUCCEEDED(hr);
}

ContextMenuOutcome ShowItemShellContextMenu(HWND hwnd, POINT screenPt, const GridItem& item) {
    PIDLIST_ABSOLUTE pidl = ResolveItemPidl(item);
    if (!pidl) return ContextMenuOutcome::None;

    ComPtr<IShellFolder> parentFolder;
    PCUITEMID_CHILD childPidl = nullptr;
    HRESULT hr = SHBindToParent(pidl, IID_PPV_ARGS(&parentFolder), &childPidl);
    if (FAILED(hr) || !parentFolder || !childPidl) {
        ILFree(pidl);
        return ContextMenuOutcome::None;
    }

    ComPtr<IContextMenu> cm;
    hr = parentFolder->GetUIObjectOf(hwnd, 1, &childPidl, IID_IContextMenu, nullptr, reinterpret_cast<void**>(cm.ReleaseAndGetAddressOf()));
    if (FAILED(hr) || !cm) {
        ILFree(pidl);
        return ContextMenuOutcome::None;
    }

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) {
        ILFree(pidl);
        return ContextMenuOutcome::None;
    }

    constexpr UINT kIdFirstShell = 1;
    constexpr UINT kIdLastShell = 0x6FFF;
    constexpr UINT kIdRestoreDesktop = 0x7001;
    constexpr UINT kIdRemoveFromGrid = 0x7002;
    constexpr UINT kIdRenameInline = 0x7003;
    constexpr UINT kIdOpenLocation = 0x7004;

    hr = cm->QueryContextMenu(hMenu, 0, kIdFirstShell, kIdLastShell, CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME);
    if (FAILED(hr)) {
        DestroyMenu(hMenu);
        ILFree(pidl);
        return ContextMenuOutcome::None;
    }

    // Prepend DeskGrid-native quick actions clearly separated at the top
    int pos = 0;
    if (item.isVaulted) {
        InsertMenuW(hMenu, pos++, MF_BYPOSITION | MF_STRING, kIdRestoreDesktop, L"移回 Windows 桌面");
    } else {
        InsertMenuW(hMenu, pos++, MF_BYPOSITION | MF_STRING, kIdRemoveFromGrid, L"从当前窗口移除");
    }
    InsertMenuW(hMenu, pos++, MF_BYPOSITION | MF_STRING, kIdRenameInline, L"重命名 (F2)");
    if (!item.isVirtual && !item.filePath.empty()) {
        InsertMenuW(hMenu, pos++, MF_BYPOSITION | MF_STRING, kIdOpenLocation, L"在资源管理器中定位");
    }
    InsertMenuW(hMenu, pos++, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);

    ComPtr<IContextMenu2> cm2;
    ComPtr<IContextMenu3> cm3;
    cm.As(&cm2);
    cm.As(&cm3);

    ContextMenuHook hook{};
    hook.cm2 = cm2.Get();
    hook.cm3 = cm3.Get();
    hook.prevProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ContextMenuSubclassProc)));
    g_activeMenuHook = &hook;

    SetForegroundWindow(hwnd);
    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd, nullptr);

    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hook.prevProc));
    g_activeMenuHook = nullptr;

    ContextMenuOutcome outcome = ContextMenuOutcome::None;
    if (cmd == kIdRestoreDesktop) {
        outcome = ContextMenuOutcome::RequestRestoreToDesktop;
    } else if (cmd == kIdRemoveFromGrid) {
        outcome = ContextMenuOutcome::RequestRemoveFromGrid;
    } else if (cmd == kIdRenameInline) {
        outcome = ContextMenuOutcome::RequestRenameInline;
    } else if (cmd == kIdOpenLocation) {
        outcome = ContextMenuOutcome::RequestOpenLocation;
    } else if (cmd >= kIdFirstShell && cmd <= kIdLastShell) {
        // Intercept Shell "rename" verb so it edits smoothly inside our grid instead of failing silently
        char verb[128]{};
        if (SUCCEEDED(cm->GetCommandString(cmd - kIdFirstShell, GCS_VERBA, nullptr, verb, static_cast<UINT>(sizeof(verb)))) &&
            _stricmp(verb, "rename") == 0) {
            outcome = ContextMenuOutcome::RequestRenameInline;
        } else {
            CMINVOKECOMMANDINFOEX ici{};
            ici.cbSize = sizeof(ici);
            ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
            ici.hwnd = hwnd;
            ici.lpVerb = MAKEINTRESOURCEA(cmd - kIdFirstShell);
            ici.lpVerbW = MAKEINTRESOURCEW(cmd - kIdFirstShell);
            ici.nShow = SW_SHOWNORMAL;
            ici.ptInvoke = screenPt;
            if (SUCCEEDED(cm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici)))) {
                outcome = ContextMenuOutcome::ShellCommandExecuted;
            }
        }
    }

    DestroyMenu(hMenu);
    ILFree(pidl);
    return outcome;
}

bool DropDataObjectOntoItem(const GridItem& targetItem, IDataObject* dataObj, DWORD keyState, POINTL pt) {
    if (!dataObj) return false;
    PIDLIST_ABSOLUTE pidl = ResolveItemPidl(targetItem);
    if (!pidl) return false;

    ComPtr<IShellFolder> parentFolder;
    PCUITEMID_CHILD childPidl = nullptr;
    HRESULT hr = SHBindToParent(pidl, IID_PPV_ARGS(&parentFolder), &childPidl);
    ILFree(pidl);
    if (FAILED(hr) || !parentFolder || !childPidl) return false;

    ComPtr<IDropTarget> targetDrop;
    hr = parentFolder->GetUIObjectOf(nullptr, 1, &childPidl, IID_IDropTarget, nullptr, reinterpret_cast<void**>(targetDrop.ReleaseAndGetAddressOf()));
    if (FAILED(hr) || !targetDrop) return false;

    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
    if (FAILED(targetDrop->DragEnter(dataObj, keyState, pt, &effect))) {
        return false;
    }
    effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
    hr = targetDrop->Drop(dataObj, keyState, pt, &effect);
    return SUCCEEDED(hr);
}

} // namespace deskgrid::shell
