#include "ui/AppManager.h"
#include "shell/DesktopHost.h"
#include "util/JsonLite.h"
#include "util/WinUtil.h"

#include <shellapi.h>
#include <algorithm>
#include <filesystem>

namespace deskgrid::ui {

AppManager* AppManager::s_instance_ = nullptr;

namespace {

constexpr wchar_t kTrayClassName[] = L"DeskGrid_TrayHost_Class";
constexpr UINT kTrayIconUid = 1001;

constexpr UINT kTrayNewWindow = 3001;
constexpr UINT kTrayShowAll = 3002;
constexpr UINT kTrayHideAll = 3003;
constexpr UINT kTrayReattachDesktop = 3004;
constexpr UINT kTrayToggleDock = 3005;
constexpr UINT kTrayDockAutoHide = 3006;
constexpr UINT kTrayDockAlwaysTop = 3007;
constexpr UINT kTrayDockDesktopOnly = 3008;
constexpr UINT kTrayDockToggleRunning = 3009;
constexpr UINT kTrayDockToggleHideTaskbarDup = 3013;
constexpr UINT kTrayThemeAuto = 3010;
constexpr UINT kTrayThemeDark = 3011;
constexpr UINT kTrayThemeLight = 3012;
constexpr UINT kTrayToggleAutoStart = 3020;
constexpr UINT kTrayRestoreAllDesktop = 3030;
constexpr UINT kTrayOpenDataDir = 3031;
constexpr UINT kTrayExit = 3099;
constexpr UINT kTrayWinBase = 3200;
constexpr UINT_PTR kDockAutoHidePollTimerId = 9101;

} // namespace

AppManager::AppManager() {
    s_instance_ = this;
}

AppManager::~AppManager() {
    Shutdown();
    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
}

bool AppManager::Initialize(HINSTANCE hInst, const std::wstring& customDataDir) {
    hInst_ = hInst;
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    // Store all config & vaults cleanly next to the executable (strictly under E:\)
    if (!customDataDir.empty()) {
        dataRootDir_ = customDataDir;
    } else {
        std::filesystem::path exeDir(util::GetExeDirectory());
        if (exeDir.filename() == L"Release" || exeDir.filename() == L"Debug") {
            auto parent = exeDir.parent_path();
            if (parent.filename() == L"build") {
                dataRootDir_ = (parent.parent_path() / L"data").wstring();
            } else {
                dataRootDir_ = (exeDir / L"data").wstring();
            }
        } else {
            dataRootDir_ = (exeDir / L"data").wstring();
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(dataRootDir_, ec);

    if (!d2d_.Initialize()) {
        util::AtomicWriteUtf8File((std::filesystem::path(dataRootDir_) / L"init_error.log").wstring(), "D2D: " + d2d_.LastError() + "\n");
        return false;
    }
    iconCache_.Start();

    if (!GridWindow::RegisterWindowClass(hInst_) || !DockWindow::RegisterWindowClass(hInst_)) {
        util::AtomicWriteUtf8File((std::filesystem::path(dataRootDir_) / L"init_error.log").wstring(), "RegisterWindowClass failed\n");
        return false;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &AppManager::TrayWndProc;
    wc.hInstance = hInst_;
    wc.lpszClassName = kTrayClassName;
    RegisterClassExW(&wc);

    trayHwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kTrayClassName, L"DeskGridHost", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hInst_, this);
    if (!trayHwnd_) {
        util::AtomicWriteUtf8File((std::filesystem::path(dataRootDir_) / L"init_error.log").wstring(), "CreateWindowExW(tray) failed\n");
        return false;
    }

    SetupTrayIcon();

    // Lightweight out-of-context WinEventHook to detect Win+D / desktop host changes cleanly (zero polling!)
    foregroundHook_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        &AppManager::WinEventCallback,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    LoadLayoutOrCreateDefault();
    // Lightweight 45ms auto-hide hotzone probe (~0.2us CPU, zero click blocking when Dock is hidden)
    SetTimer(trayHwnd_, kDockAutoHidePollTimerId, 45, nullptr);
    return true;
}

void AppManager::Shutdown() {
    if (quitting_) return;
    quitting_ = true;

    SaveLayout();

    if (trayHwnd_) {
        KillTimer(trayHwnd_, kDockAutoHidePollTimerId);
    }

    if (foregroundHook_) {
        UnhookWinEvent(foregroundHook_);
        foregroundHook_ = nullptr;
    }

    if (dock_) {
        dock_->Destroy();
        dock_.reset();
    }

    for (auto& w : windows_) {
        if (w) w->Destroy();
    }
    windows_.clear();

    RemoveTrayIcon();
    if (trayHwnd_) {
        DestroyWindow(trayHwnd_);
        trayHwnd_ = nullptr;
    }
    if (trayIcon_) {
        DestroyIcon(trayIcon_);
        trayIcon_ = nullptr;
    }

    iconCache_.Stop();
    d2d_.Shutdown();
}

std::wstring AppManager::GetVaultDirForWindow(const std::string& windowId) const {
    return (std::filesystem::path(dataRootDir_) / L"vault" / util::Utf8ToWide(windowId)).wstring();
}

std::string AppManager::GenerateUniqueWindowId() const {
    for (int i = 1; i < 10000; ++i) {
        std::string candidate = "grid_" + std::to_string(i);
        bool exists = false;
        for (const auto& w : windows_) {
            if (w && w->Id() == candidate) {
                exists = true;
                break;
            }
        }
        if (!exists) return candidate;
    }
    return "grid_x";
}

GridWindow* AppManager::CreateNewWindow(const std::wstring& title, int x, int y) {
    WindowConfig cfg;
    cfg.id = GenerateUniqueWindowId();
    cfg.title = title.empty() ? (L"桌面分组 " + std::to_wstring(windows_.size() + 1)) : title;
    if (x < 0 || y < 0) {
        const int offset = static_cast<int>(windows_.size()) * 36;
        cfg.x = 120 + (offset % 420);
        cfg.y = 100 + (offset % 260);
    } else {
        cfg.x = x;
        cfg.y = y;
    }

    auto win = std::make_unique<GridWindow>(this, &d2d_, &iconCache_, std::move(cfg));
    if (!win->Create()) {
        return nullptr;
    }
    GridWindow* ptr = win.get();
    windows_.push_back(std::move(win));
    SaveLayout();
    return ptr;
}

GridWindow* AppManager::CreateNewWindowNear(HWND refHwnd) {
    int nx = 140, ny = 120;
    if (refHwnd && IsWindow(refHwnd)) {
        RECT rc{};
        if (GetWindowRect(refHwnd, &rc)) {
            RECT wa = util::GetWorkAreaForWindow(refHwnd);
            const int w = rc.right - rc.left;
            if (rc.right + 12 + w <= wa.right) {
                nx = rc.right + 12;
                ny = rc.top;
            } else if (rc.left - 12 - w >= wa.left) {
                nx = rc.left - 12 - w;
                ny = rc.top;
            } else {
                nx = rc.left + 32;
                ny = rc.top + 32;
            }
        }
    }
    return CreateNewWindow(L"", nx, ny);
}

void AppManager::RequestCloseWindow(GridWindow* win) {
    if (!win) return;

    const int vaulted = win->CountVaultedItems();
    if (vaulted > 0) {
        std::wstring msg = L"此 4×4 窗口内收纳了 " + std::to_wstring(vaulted) +
            L" 个来自桌面的文件/快捷方式。\n\n"
            L"• 点击「是」：自动将这些文件还原回 Windows 桌面，并关闭此窗口。\n"
            L"• 点击「否」：仅隐藏此窗口（文件保留，可随时在托盘菜单重新显示）。\n"
            L"• 点击「取消」：不关闭。";
        int r = MessageBoxW(win->Hwnd(), msg.c_str(), L"DeskGrid - 安全确认", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDCANCEL) return;
        if (r == IDNO) {
            win->SetVisible(false);
            SaveLayout();
            return;
        }
        int restored = 0;
        win->RestoreAllVaultedItemsToDesktop(restored);
    }

    auto it = std::find_if(windows_.begin(), windows_.end(), [win](const auto& p) { return p.get() == win; });
    if (it != windows_.end()) {
        (*it)->Destroy();
        windows_.erase(it);
        SaveLayout();
    }
}

void AppManager::ShowAllWindows(bool show) {
    for (auto& w : windows_) {
        if (w) w->SetVisible(show);
    }
    SaveLayout();
}

void AppManager::ReattachAllToDesktop() {
    for (auto& w : windows_) {
        if (w && w->IsVisible()) {
            w->ReattachToDesktop();
        }
    }
    if (dock_ && dock_->IsEnabled()) {
        dock_->ReattachLayer();
    }
}

void AppManager::HandleGpuDeviceLost() {
    for (auto& w : windows_) {
        if (w) w->OnDeviceLost();
    }
    if (dock_) dock_->OnDeviceLost();
    iconCache_.InvalidateAllBitmaps();
    if (d2d_.RecreateDeviceResources()) {
        for (auto& w : windows_) {
            if (w) w->OnDeviceRestored();
        }
        if (dock_) dock_->OnDeviceRestored();
    }
}

bool AppManager::AnyAnimating() const {
    if (dock_ && dock_->IsAnimating()) {
        return true;
    }
    for (const auto& w : windows_) {
        if (w && w->IsVisible() && w->IsAnimating()) {
            return true;
        }
    }
    return false;
}

void AppManager::StepAllWindows(double nowSec, double dtSec) {
    if (dock_ && dock_->IsEnabled()) {
        dock_->StepAndRender(nowSec, dtSec);
    }
    for (auto& w : windows_) {
        if (w && w->IsVisible()) {
            w->StepAndRender(nowSec, dtSec);
        }
    }
}

void AppManager::OnIdleTrim(bool deepTrimWorkingSet) {
    d2d_.TrimGpuMemory();
    if (deepTrimWorkingSet) {
        // Release cold one-time init pages from the active working set after sustained idle
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    }
}

GridWindow* AppManager::FindWindowByHwnd(HWND hwnd) const {
    for (const auto& w : windows_) {
        if (w && w->Hwnd() == hwnd) return w.get();
    }
    return nullptr;
}

std::vector<HWND> AppManager::GetAllWindowHwnds() const {
    std::vector<HWND> list;
    list.reserve(windows_.size() + 1);
    for (const auto& w : windows_) {
        if (w && w->Hwnd() && !w->Config().alwaysOnTop) list.push_back(w->Hwnd());
    }
    if (dock_ && dock_->Hwnd() && dock_->Config().displayMode != DockDisplayMode::AlwaysTop) {
        list.push_back(dock_->Hwnd());
    }
    return list;
}

bool AppManager::ExtractItemFromAnyWindow(HWND sourceHwnd, uint64_t runtimeId, shell::GridItem& outItem) {
    if (dock_ && dock_->Hwnd() == sourceHwnd) {
        return dock_->ExtractItemByRuntimeId(runtimeId, outItem);
    }
    if (GridWindow* srcWin = FindWindowByHwnd(sourceHwnd)) {
        return srcWin->ExtractItemByRuntimeId(runtimeId, outItem);
    }
    return false;
}

bool AppManager::HasDuplicateItem(const shell::GridItem& candidate) const {
    auto matches = [&](const shell::GridItem& existing) {
        if (!candidate.filePath.empty() && !existing.filePath.empty() &&
            util::PathsEqualCaseInsensitive(candidate.filePath, existing.filePath)) {
            return true;
        }
        if (candidate.isVirtual && existing.isVirtual &&
            !candidate.pidlBase64.empty() && candidate.pidlBase64 == existing.pidlBase64) {
            return true;
        }
        return false;
    };

    for (const auto& w : windows_) {
        if (!w) continue;
        for (const auto& existing : w->Config().items) {
            if (matches(existing)) return true;
        }
    }
    if (dock_) {
        for (const auto& existing : dock_->Config().items) {
            if (matches(existing)) return true;
        }
    }
    return false;
}

bool AppManager::CanHoverExpandGrid(const GridWindow* requester) const {
    if (!requester) return false;
    for (const auto& w : windows_) {
        if (!w || w.get() == requester || !w->IsVisible()) continue;
        // If ANY sibling auto-fold window is currently expanded or still folding down (>0.20),
        // block passive hover-expansion of other 1x1 tiles so the user never triggers neighbors by mistake!
        if (w->IsAutoFoldExpanded()) {
            return false;
        }
    }
    return true;
}

void AppManager::NotifyGridExpanding(GridWindow* requester, bool forceSwitch) {
    if (!requester) return;
    if (forceSwitch) {
        // Explicit click or OLE drag-over onto a sibling 1x1 tile: collapse any other expanded window immediately!
        for (const auto& w : windows_) {
            if (w && w.get() != requester && w->IsVisible() && w->IsAutoFoldExpanded()) {
                w->ForceCollapseNow();
            }
        }
    }
    // Always raise the expanding 4x4 window strictly ABOVE all sibling 1x1 tiles (still below normal apps!)
    shell::RaiseGridAboveSiblings(requester->Hwnd(), GetAllWindowHwnds(), requester->Config().alwaysOnTop);
}

void AppManager::NotifyGridCollapsed(GridWindow* collapsed) {
    // Once the active 4x4 window finishes folding back to 1x1, if the cursor is intentionally resting
    // over a sibling 1x1 tile, hand off smoothly and expand that tile!
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    HWND hUnder = WindowFromPoint(pt);
    if (!hUnder) return;
    HWND root = GetAncestor(hUnder, GA_ROOT);
    GridWindow* target = FindWindowByHwnd(root);
    if (target && target != collapsed && target->IsVisible()) {
        target->TryHoverExpandFromCursor();
    }
}

void AppManager::SaveLayout() {
    deskgrid::json::Object root;
    root["version"] = 2;
    deskgrid::json::Array arr;
    arr.reserve(windows_.size());
    for (const auto& w : windows_) {
        if (w) arr.push_back(w->CaptureConfig().ToJson());
    }
    root["windows"] = std::move(arr);
    if (dock_) {
        root["dock"] = dock_->CaptureConfig().ToJson();
    }

    std::wstring path = (std::filesystem::path(dataRootDir_) / L"layout.json").wstring();
    util::AtomicWriteUtf8File(path, deskgrid::json::Dump(deskgrid::json::Value(std::move(root)), 2));
}

void AppManager::LoadLayoutOrCreateDefault() {
    std::wstring path = (std::filesystem::path(dataRootDir_) / L"layout.json").wstring();
    std::string raw;
    deskgrid::json::Value root;
    bool reconciledAny = false;
    DockConfig dockCfg;

    auto reconcileVault = [&](const std::wstring& vaultDir, std::vector<shell::GridItem>& items) {
        std::error_code ec;
        for (auto it = items.begin(); it != items.end(); ) {
            if (!it->isVaulted && !it->filePath.empty() &&
                util::IsDirectChildOfAnyDesktop(it->filePath) &&
                std::filesystem::exists(it->filePath, ec)) {
                it = items.erase(it);
                reconciledAny = true;
            } else {
                ++it;
            }
        }
        if (std::filesystem::exists(vaultDir, ec) && std::filesystem::is_directory(vaultDir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(vaultDir, ec)) {
                std::wstring entryPath = entry.path().wstring();
                bool alreadyTracked = false;
                for (const auto& existing : items) {
                    if (!existing.filePath.empty() && util::PathsEqualCaseInsensitive(existing.filePath, entryPath)) {
                        alreadyTracked = true;
                        break;
                    }
                }
                if (!alreadyTracked) {
                    if (auto recovered = shell::CreateItemFromPath(entryPath, vaultDir, false)) {
                        recovered->isVaulted = true;
                        std::wstring deskDir = util::GetUserDesktopPath();
                        if (!deskDir.empty()) {
                            recovered->originalDesktopPath = (std::filesystem::path(deskDir) / entry.path().filename()).wstring();
                        }
                        items.push_back(std::move(*recovered));
                        reconciledAny = true;
                    }
                }
            }
        }
    };

    if (util::ReadUtf8File(path, raw) && deskgrid::json::Parse(raw, root) && root.IsObject()) {
        if (auto* arr = root.Find("windows"); arr && arr->IsArray() && !arr->AsArray().empty()) {
            for (const auto& wv : arr->AsArray()) {
                WindowConfig cfg = WindowConfig::FromJson(wv);
                if (cfg.id.empty()) cfg.id = GenerateUniqueWindowId();
                reconcileVault(GetVaultDirForWindow(cfg.id), cfg.items);

                auto win = std::make_unique<GridWindow>(this, &d2d_, &iconCache_, std::move(cfg));
                if (win->Create()) {
                    windows_.push_back(std::move(win));
                }
            }
        }
        if (auto* dv = root.Find("dock"); dv && dv->IsObject()) {
            dockCfg = DockConfig::FromJson(*dv);
        }
    }

    reconcileVault(GetVaultDirForWindow("dock_main"), dockCfg.items);
    dock_ = std::make_unique<DockWindow>(this, &d2d_, &iconCache_, std::move(dockCfg));
    dock_->Create();

    if (windows_.empty()) {
        CreateNewWindow(L"常用收纳", 100, 90);
    } else if (reconciledAny) {
        SaveLayout();
    }
}

HICON AppManager::CreateGridTrayIcon() {
    // Programmatically render a crisp 32x32 4x4 grid icon (zero external icon file dependencies!)
    constexpr int S = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = S;
    bi.bV5Height = -S;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!colorBmp || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* px = static_cast<uint32_t*>(bits);
    memset(px, 0, S * S * 4);

    // Draw rounded dark-blue backing + 4x4 bright cyan-white cells
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            bool inCard = (x >= 2 && x < S - 2 && y >= 2 && y < S - 2);
            if (!inCard) continue;
            // Corner trim
            int dx = std::min(x - 2, S - 3 - x);
            int dy = std::min(y - 2, S - 3 - y);
            if (dx + dy < 2) continue;
            px[y * S + x] = 0xE81C2434u;
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            int x0 = 5 + c * 6;
            int y0 = 5 + r * 6;
            uint32_t col = ((r + c) % 2 == 0) ? 0xFF56B8FFu : 0xFFEAF4FFu;
            for (int y = y0; y < y0 + 4; ++y) {
                for (int x = x0; x < x0 + 4; ++x) {
                    px[y * S + x] = col;
                }
            }
        }
    }

    HBITMAP maskBmp = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = colorBmp;
    ii.hbmMask = maskBmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(colorBmp);
    DeleteObject(maskBmp);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

void AppManager::SetupTrayIcon() {
    if (!trayHwnd_) return;
    if (!trayIcon_) trayIcon_ = CreateGridTrayIcon();

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = trayHwnd_;
    nid.uID = kTrayIconUid;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_DESKGRID_TRAY;
    nid.hIcon = trayIcon_;
    wcscpy_s(nid.szTip, L"DeskGrid - 轻量 4×4 桌面收纳（双击新建窗口）");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void AppManager::RemoveTrayIcon() {
    if (!trayHwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = trayHwnd_;
    nid.uID = kTrayIconUid;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

bool AppManager::IsAutoStartEnabled() const {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD sz = sizeof(buf);
    return RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"DeskGrid",
        RRF_RT_REG_SZ,
        nullptr,
        buf,
        &sz) == ERROR_SUCCESS;
}

void AppManager::SetAutoStartEnabled(bool enable) const {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        wchar_t exePath[MAX_PATH * 2]{};
        GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
        std::wstring cmd = std::wstring(L"\"") + exePath + L"\"";
        RegSetValueExW(hKey, L"DeskGrid", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(hKey, L"DeskGrid");
    }
    RegCloseKey(hKey);
}

void AppManager::RestoreAllWindowsVaultToDesktop() {
    int total = 0;
    for (auto& w : windows_) {
        if (w) {
            int n = 0;
            w->RestoreAllVaultedItemsToDesktop(n);
            total += n;
        }
    }
    if (dock_) {
        int n = 0;
        dock_->RestoreAllVaultedItemsToDesktop(n);
        total += n;
    }
    std::wstring msg = L"已将 " + std::to_wstring(total) + L" 个收纳项安全还原到 Windows 桌面。";
    MessageBoxW(nullptr, msg.c_str(), L"DeskGrid", MB_OK | MB_ICONINFORMATION);
}

void AppManager::ShowTrayContextMenu() {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING, kTrayNewWindow, L"＋ 新建 4×4 窗口（桌面多开）");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    if (dock_) {
        HMENU hDock = CreatePopupMenu();
        AppendMenuW(hDock, MF_STRING | (dock_->IsEnabled() ? MF_CHECKED : 0), kTrayToggleDock, L"启用 Mac 悬浮任务栏 / 常用栏");
        AppendMenuW(hDock, MF_STRING | (dock_->Config().showRunningApps ? MF_CHECKED : 0), kTrayDockToggleRunning, L"显示正在运行的应用");
        AppendMenuW(hDock, MF_STRING | (dock_->Config().hideTaskbarDuplicates ? MF_CHECKED : 0) | (dock_->Config().showRunningApps ? 0 : MF_GRAYED),
            kTrayDockToggleHideTaskbarDup, L"隐藏系统任务栏重复图标");
        AppendMenuW(hDock, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(hDock, MF_STRING | (dock_->Config().displayMode == DockDisplayMode::DesktopOnly ? MF_CHECKED : 0), kTrayDockDesktopOnly, L"贴桌面常驻显示（推荐）");
        AppendMenuW(hDock, MF_STRING | (dock_->Config().displayMode == DockDisplayMode::AutoHide ? MF_CHECKED : 0), kTrayDockAutoHide, L"桌面自动隐藏（碰到即显）");
        AppendMenuW(hDock, MF_STRING | (dock_->Config().displayMode == DockDisplayMode::AlwaysTop ? MF_CHECKED : 0), kTrayDockAlwaysTop, L"全局始终置顶");
        AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hDock), L"Mac 悬浮任务栏 / 常用栏");
    }

    AppendMenuW(hMenu, MF_STRING, kTrayShowAll, L"显示全部 4×4 窗口");
    AppendMenuW(hMenu, MF_STRING, kTrayHideAll, L"隐藏全部 4×4 窗口");
    AppendMenuW(hMenu, MF_STRING, kTrayReattachDesktop, L"重新贴合桌面底层");

    if (!windows_.empty()) {
        HMENU hWins = CreatePopupMenu();
        for (size_t i = 0; i < windows_.size() && i < 64; ++i) {
            const auto& w = windows_[i];
            std::wstring label = w->Title() + L" (" + std::to_wstring(w->Config().items.size()) + L" 项)";
            AppendMenuW(hWins, MF_STRING | (w->IsVisible() ? MF_CHECKED : 0), kTrayWinBase + static_cast<UINT>(i), label.c_str());
        }
        AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hWins), L"窗口列表（点击切换显隐）");
    }

    HMENU hTheme = CreatePopupMenu();
    AppendMenuW(hTheme, MF_STRING, kTrayThemeAuto, L"跟随 Windows 主题");
    AppendMenuW(hTheme, MF_STRING, kTrayThemeDark, L"全部切换深色毛玻璃");
    AppendMenuW(hTheme, MF_STRING, kTrayThemeLight, L"全部切换浅色毛玻璃");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hTheme), L"全局主题");

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : 0), kTrayToggleAutoStart, L"开机自动启动");
    AppendMenuW(hMenu, MF_STRING, kTrayRestoreAllDesktop, L"一键还原全部收纳文件到桌面");
    AppendMenuW(hMenu, MF_STRING, kTrayOpenDataDir, L"打开配置与收纳目录 (E:\\)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, kTrayExit, L"退出 DeskGrid");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(trayHwnd_);
    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, trayHwnd_, nullptr);
    DestroyMenu(hMenu);

    if (cmd == kTrayNewWindow) {
        CreateNewWindowNear(windows_.empty() ? nullptr : windows_.back()->Hwnd());
    } else if (cmd == kTrayToggleDock && dock_) {
        dock_->SetEnabled(!dock_->IsEnabled());
    } else if (cmd == kTrayDockToggleRunning && dock_) {
        dock_->SetShowRunningApps(!dock_->Config().showRunningApps);
    } else if (cmd == kTrayDockToggleHideTaskbarDup && dock_) {
        dock_->SetHideTaskbarDuplicates(!dock_->Config().hideTaskbarDuplicates);
    } else if (cmd == kTrayDockAutoHide && dock_) {
        dock_->SetEnabled(true);
        dock_->SetDisplayMode(DockDisplayMode::AutoHide);
    } else if (cmd == kTrayDockAlwaysTop && dock_) {
        dock_->SetEnabled(true);
        dock_->SetDisplayMode(DockDisplayMode::AlwaysTop);
    } else if (cmd == kTrayDockDesktopOnly && dock_) {
        dock_->SetEnabled(true);
        dock_->SetDisplayMode(DockDisplayMode::DesktopOnly);
    } else if (cmd == kTrayShowAll) {
        ShowAllWindows(true);
    } else if (cmd == kTrayHideAll) {
        ShowAllWindows(false);
    } else if (cmd == kTrayReattachDesktop) {
        ReattachAllToDesktop();
    } else if (cmd == kTrayThemeAuto || cmd == kTrayThemeDark || cmd == kTrayThemeLight) {
        int m = (cmd == kTrayThemeAuto) ? 0 : (cmd == kTrayThemeDark ? 1 : 2);
        for (auto& w : windows_) if (w) w->SetGlobalTheme(m);
        if (dock_) dock_->SetGlobalTheme(m);
        SaveLayout();
    } else if (cmd == kTrayToggleAutoStart) {
        SetAutoStartEnabled(!IsAutoStartEnabled());
    } else if (cmd == kTrayRestoreAllDesktop) {
        RestoreAllWindowsVaultToDesktop();
    } else if (cmd == kTrayOpenDataDir) {
        ShellExecuteW(nullptr, L"open", dataRootDir_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (cmd == kTrayExit) {
        PostQuitMessage(0);
    } else if (cmd >= kTrayWinBase && cmd < kTrayWinBase + windows_.size()) {
        auto& w = windows_[cmd - kTrayWinBase];
        if (w) {
            w->SetVisible(!w->IsVisible());
            SaveLayout();
        }
    }
}

void CALLBACK AppManager::WinEventCallback(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG, LONG, DWORD, DWORD) {
    if (event != EVENT_SYSTEM_FOREGROUND || !s_instance_ || !hwnd) return;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) > 0) {
        // When user hits Win+D or clicks Desktop, ensure desktop owner linkage stays synced with Progman/WorkerW
        if (wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Progman") == 0) {
            s_instance_->ReattachAllToDesktop();
        }
    }
}

LRESULT CALLBACK AppManager::TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppManager* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<AppManager*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) self->trayHwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AppManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleTrayMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT AppManager::HandleTrayMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {
        // Explorer restarted: restore tray icon, re-pin all windows to DesktopHost, and re-sync Taskbar deduplication!
        SetupTrayIcon();
        ReattachAllToDesktop();
        if (dock_) dock_->OnTaskbarRecreated();
        return 0;
    }
    if (msg == WM_ENDSESSION && wParam) {
        // Windows logging off / shutting down: immediately restore all suppressed Taskbar buttons!
        if (dock_) dock_->RestoreAllTaskbarTabs();
        return 0;
    }
    if (msg == WM_CLOSE) {
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_DESKGRID_TRAY) {
        if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            ShowTrayContextMenu();
        } else if (lParam == WM_LBUTTONDBLCLK) {
            CreateNewWindowNear(windows_.empty() ? nullptr : windows_.back()->Hwnd());
        } else if (lParam == WM_LBUTTONUP) {
            ShowAllWindows(true);
        }
        return 0;
    }
    if (msg == WM_DESKGRID_NEW_WINDOW) {
        CreateNewWindowNear(windows_.empty() ? nullptr : windows_.back()->Hwnd());
        return 0;
    }
    if (msg == WM_TIMER && wParam == kDockAutoHidePollTimerId) {
        if (dock_) dock_->PollAutoHideCursor();
        return 0;
    }
    if (msg == WM_DISPLAYCHANGE) {
        ReattachAllToDesktop();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace deskgrid::ui
