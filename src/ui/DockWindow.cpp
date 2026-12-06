#include "ui/DockWindow.h"
#include "ui/AppManager.h"
#include "util/WinUtil.h"

#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace deskgrid::ui {

namespace {

constexpr wchar_t kDockWindowClass[] = L"DeskGrid_MacDock_WindowClass";
constexpr double kDragSlopPx = 6.0;
constexpr double kBottomFloatGapDip = 12.0;    // Clean air gap strictly ABOVE the Windows Taskbar
constexpr double kMinTaskbarHeightDip = 48.0;  // Standard Win11 taskbar height when auto-hidden
constexpr UINT_PTR kDockModalAnimTimerId = 4201;
constexpr UINT_PTR kDockAppsDebounceTimerId = 4202;
constexpr UINT_PTR kDockTaskbarReconfirmTimerId = 4203;
constexpr UINT WM_DOCK_PUBLIC_DROP = WM_APP + 175;

// Context menu IDs
constexpr UINT kDockMenuModeAutoHide = 4001;
constexpr UINT kDockMenuModeAlwaysTop = 4002;
constexpr UINT kDockMenuModeDesktopOnly = 4003;
constexpr UINT kDockMenuToggleRunning = 4004;
constexpr UINT kDockMenuToggleHideTaskbarDup = 4005;
constexpr UINT kDockMenuScaleSoft = 4010;
constexpr UINT kDockMenuScaleClassic = 4011;
constexpr UINT kDockMenuScaleStrong = 4012;
constexpr UINT kDockMenuBackdropUltra = 4020;
constexpr UINT kDockMenuBackdropPure = 4021;
constexpr UINT kDockMenuBackdropMist = 4022;
constexpr UINT kDockMenuBackdropFrosted = 4023;
constexpr UINT kDockMenuThemeAuto = 4030;
constexpr UINT kDockMenuThemeDark = 4031;
constexpr UINT kDockMenuThemeLight = 4032;
constexpr UINT kDockMenuResetCenter = 4040;
constexpr UINT kDockMenuNewGrid = 4041;
constexpr UINT kDockMenuRestoreVault = 4042;
constexpr UINT kDockMenuDisableDock = 4043;

// Running-app item menu IDs
constexpr UINT kRunMenuWinBase = 4100;   // 4100..4131: focus specific window
constexpr UINT kRunMenuNewWindow = 4150;
constexpr UINT kRunMenuPinToDock = 4151;
constexpr UINT kRunMenuUnpinDock = 4152;
constexpr UINT kRunMenuRestoreDesktop = 4153;
constexpr UINT kRunMenuShellMenu = 4154;
constexpr UINT kRunMenuCloseAll = 4155;

} // namespace

deskgrid::json::Value DockConfig::ToJson() const {
    deskgrid::json::Object obj;
    obj["configVersion"] = 2;
    obj["enabled"] = enabled;
    obj["showRunningApps"] = showRunningApps;
    obj["hideTaskbarDuplicates"] = hideTaskbarDuplicates;
    obj["displayMode"] = static_cast<int>(displayMode);
    obj["backdrop"] = static_cast<int>(backdrop);
    obj["themeMode"] = themeMode;
    obj["maxScale"] = maxScale;
    obj["xOffsetPx"] = xOffsetPx;
    obj["yOffsetPx"] = yOffsetPx;

    deskgrid::json::Array arr;
    arr.reserve(items.size());
    for (const auto& it : items) {
        arr.push_back(it.ToJson());
    }
    obj["items"] = std::move(arr);
    return deskgrid::json::Value(std::move(obj));
}

DockConfig DockConfig::FromJson(const deskgrid::json::Value& v) {
    DockConfig cfg;
    if (!v.IsObject()) return cfg;
    int ver = 1;
    if (auto* p = v.Find("configVersion")) ver = p->AsInt(1);
    if (auto* p = v.Find("enabled")) cfg.enabled = p->AsBool(true);
    if (auto* p = v.Find("showRunningApps")) cfg.showRunningApps = p->AsBool(true);
    if (auto* p = v.Find("hideTaskbarDuplicates")) cfg.hideTaskbarDuplicates = p->AsBool(true);
    if (auto* p = v.Find("displayMode")) {
        cfg.displayMode = static_cast<DockDisplayMode>(std::clamp(p->AsInt(static_cast<int>(DockDisplayMode::DesktopOnly)), 0, 2));
    }
    // Upgrade legacy v1 AutoHide configs once to the new Desktop-pinned Mac running-apps taskbar default!
    if (ver < 2 && cfg.displayMode == DockDisplayMode::AutoHide) {
        cfg.displayMode = DockDisplayMode::DesktopOnly;
    }
    cfg.configVersion = 2;
    if (auto* p = v.Find("backdrop")) cfg.backdrop = static_cast<shell::BackdropStyle>(std::clamp(p->AsInt(0), 0, 3));
    if (auto* p = v.Find("themeMode")) cfg.themeMode = std::clamp(p->AsInt(0), 0, 2);
    if (auto* p = v.Find("maxScale")) cfg.maxScale = std::clamp(p->AsNumber(1.56), 1.15, 2.0);
    if (auto* p = v.Find("xOffsetPx")) cfg.xOffsetPx = p->AsInt(0);
    if (auto* p = v.Find("yOffsetPx")) cfg.yOffsetPx = std::max(0, p->AsInt(0));
    if (auto* p = v.Find("items"); p && p->IsArray()) {
        for (const auto& iv : p->AsArray()) {
            if (auto item = shell::GridItem::FromJson(iv)) {
                cfg.items.push_back(std::move(*item));
            }
        }
    }
    return cfg;
}

bool DockWindow::RegisterWindowClass(HINSTANCE hInst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &DockWindow::StaticWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kDockWindowClass;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

DockWindow::DockWindow(AppManager* manager, D2DResources* d2d, shell::IconCache* icons, DockConfig cfg)
    : manager_(manager), d2d_(d2d), icons_(icons), cfg_(std::move(cfg))
{
    physics_.metrics.maxScale = cfg_.maxScale;
    physics_.SetItemCount(static_cast<int>(cfg_.items.size()));
    const bool startVisible = cfg_.enabled && (cfg_.displayMode != DockDisplayMode::AutoHide);
    wantRevealed_ = startVisible;
    revealSpring_.SnapTo(startVisible ? 1.0 : 0.0);
    tooltipAlpha_.SnapTo(0.0);
}

DockWindow::~DockWindow() {
    Destroy();
}

std::wstring DockWindow::VaultDir() const {
    return manager_ ? manager_->GetVaultDirForWindow("dock_main") : L"";
}

double DockWindow::CanvasWidthDip() const {
    const double restCap = std::max(physics_.metrics.baseIconSize, physics_.RestContentWidth()) + 2.0 * physics_.metrics.padX;
    const double total = restCap + physics_.MaxDynamicGrowthWidth();
    return std::max(260.0, total);
}

double DockWindow::CanvasHeightDip() const {
    return physics_.metrics.topHeadroom + physics_.CapsuleHeight() + 14.0;
}

double DockWindow::CapsuleBottomDip(double revealProgress) const {
    // Subtle 10 DIP vertical glide strictly inside the floating zone above the taskbar
    // (NEVER slides down into the Windows Taskbar area!)
    const double shownBottom = CanvasHeightDip() - 12.0;
    return shownBottom + (1.0 - revealProgress) * 10.0;
}

int DockWindow::ComputeTaskbarSafeBottomPx(RECT& outMonitorRc) const {
    POINT primaryPt{ 0, 0 };
    HMONITOR hMon = MonitorFromPoint(primaryPt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) {
        mi.rcMonitor = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        mi.rcWork = mi.rcMonitor;
    }
    outMonitorRc = mi.rcMonitor;

    // 1. Work-area taskbar reservation (non-zero when taskbar is always visible)
    int taskbarPx = std::max(0L, mi.rcMonitor.bottom - mi.rcWork.bottom);

    // 2. Query real Shell_TrayWnd / ABM_GETTASKBARPOS height so even when the Windows Taskbar
    //    is set to Auto-Hide (rcWork.bottom == rcMonitor.bottom), we STILL clear the full taskbar height!
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
        if (abd.uEdge == ABE_BOTTOM) {
            int barH = static_cast<int>(abd.rc.bottom - abd.rc.top);
            if (barH > 0 && barH < 200) {
                taskbarPx = std::max(taskbarPx, barH);
            }
        }
    }
    if (HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        RECT tr{};
        if (GetWindowRect(hTray, &tr)) {
            int barH = static_cast<int>(tr.bottom - tr.top);
            if (barH > 0 && barH < 200) {
                taskbarPx = std::max(taskbarPx, barH);
            }
        }
    }

    // 3. Guaranteed minimum Win11 taskbar height floor (48 DIP) so it NEVER touches the bottom edge of the screen!
    taskbarPx = std::max(taskbarPx, DipToPx(kMinTaskbarHeightDip));

    // Return the exact pixel Y for the Dock window bottom: strictly ABOVE the taskbar + safety gap + user offset!
    const int minSafeBottom = static_cast<int>(mi.rcMonitor.bottom) - taskbarPx - DipToPx(kBottomFloatGapDip);
    const int desiredBottom = minSafeBottom - std::max(0, cfg_.yOffsetPx);
    const int minAllowedBottom = static_cast<int>(mi.rcMonitor.top) + DipToPx(CanvasHeightDip()) + DipToPx(24.0);
    return std::max(minAllowedBottom, desiredBottom);
}

bool DockWindow::Create() {
    POINT primaryPt{ 0, 0 };
    HMONITOR hMon = MonitorFromPoint(primaryPt, MONITOR_DEFAULTTOPRIMARY);
    UINT dpiX = 96, dpiY = 96;
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE shcore = LoadLibraryW(L"Shcore.dll")) {
        auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
        if (fn && SUCCEEDED(fn(hMon, 0, &dpiX, &dpiY)) && dpiX >= 96) {
            dpi_ = dpiX;
        }
        FreeLibrary(shcore);
    }

    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    const DWORD style = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;

    hwnd_ = CreateWindowExW(
        exStyle,
        kDockWindowClass,
        L"DeskGridDock",
        style,
        0, 0, DipToPx(CanvasWidthDip()), DipToPx(CanvasHeightDip()),
        nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!hwnd_) return false;

    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ < 96) dpi_ = 96;

    ApplyThemeAndBackdrop();

    // Start event-driven running-apps tracker (0% idle CPU!) and build unified Pinned | Running layout
    runningTracker_.SetSuppressTaskbarDuplicates(EffectiveSuppressTaskbarDuplicates());
    if (cfg_.showRunningApps) {
        runningTracker_.Start([this]() { ScheduleRunningAppsRefresh(); });
        if (EffectiveSuppressTaskbarDuplicates() && hwnd_) {
            SetTimer(hwnd_, kDockTaskbarReconfirmTimerId, 320, nullptr);
        }
    }
    RebuildUnifiedSlots();

    SyncWindowBounds();
    ReattachLayer();

    dropTarget_.Attach(new shell::GridDropTarget(hwnd_, this));
    RegisterDragDrop(hwnd_, dropTarget_.Get());

    EnsureSwapChain();
    RenderFrame();

    if (cfg_.enabled && cfg_.displayMode != DockDisplayMode::AutoHide) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ReattachLayer();
    } else if (cfg_.enabled) {
        // Brief welcoming peek on startup (~2.2s) so user sees the Dock position above taskbar, then auto-hides smoothly!
        wantRevealed_ = true;
        revealSpring_.SnapTo(0.0);
        revealSpring_.SetTarget(1.0);
        leftHotzoneSince_ = util::NowSeconds() + 2.0;
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ReattachLayer();
    } else {
        ShowWindow(hwnd_, SW_HIDE);
    }
    return true;
}

void DockWindow::Destroy() {
    runningTracker_.Stop(); // Guaranteed to restore ALL suppressed Windows Taskbar buttons!
    appsRefreshPending_ = false;
    if (hwnd_) {
        KillTimer(hwnd_, kDockModalAnimTimerId);
        KillTimer(hwnd_, kDockAppsDebounceTimerId);
        KillTimer(hwnd_, kDockTaskbarReconfirmTimerId);
        RevokeDragDrop(hwnd_);
    }
    dropTarget_.Reset();
    DiscardSwapChain();
    if (hwnd_) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
}

void DockWindow::ScheduleRunningAppsRefresh() {
    if (!hwnd_ || !cfg_.showRunningApps) return;
    if (!appsRefreshPending_) {
        appsRefreshPending_ = true;
        // Coalesce bursts of window events (e.g. app launching 3 splash/main windows) into 1 crisp refresh
        SetTimer(hwnd_, kDockAppsDebounceTimerId, 75, nullptr);
    }
}

void DockWindow::RefreshRunningAppsNow() {
    if (!cfg_.showRunningApps) {
        runningTracker_.SetSuppressTaskbarDuplicates(false);
        RebuildUnifiedSlots();
        SyncWindowBounds();
        RequestRepaint();
        return;
    }
    const bool changed = runningTracker_.Refresh();
    const bool sawNew = runningTracker_.SyncTaskbarSuppression(false);
    if (sawNew && EffectiveSuppressTaskbarDuplicates() && hwnd_) {
        // Single one-shot follow-up to cleanly catch Win11 XAML taskbar async tab insertion (0% idle CPU!)
        SetTimer(hwnd_, kDockTaskbarReconfirmTimerId, 320, nullptr);
    }
    if (changed) {
        RebuildUnifiedSlots();
        SyncWindowBounds();
        RequestRepaint();
    }
}

void DockWindow::RebuildUnifiedSlots() {
    renderSlots_.clear();
    const auto& groups = runningTracker_.Groups();
    std::vector<bool> claimed(groups.size(), false);

    // 1. Pinned / Stored items (left zone): merge running state onto matching pinned apps (zero duplicates!)
    for (int i = 0; i < static_cast<int>(cfg_.items.size()); ++i) {
        const auto& item = cfg_.items[static_cast<size_t>(i)];
        DockRenderSlot slot;
        slot.isPinned = true;
        slot.pinnedIndex = i;
        slot.label = item.displayName;

        if (cfg_.showRunningApps && !groups.empty()) {
            const int gIdx = runningTracker_.MatchPinnedToRunningGroup(item, claimed);
            if (gIdx >= 0 && gIdx < static_cast<int>(groups.size())) {
                claimed[static_cast<size_t>(gIdx)] = true;
                const auto& g = groups[static_cast<size_t>(gIdx)];
                slot.runningGroupIndex = gIdx;
                slot.isRunning = true;
                slot.isForeground = g.hasForeground;
                slot.allMinimized = g.allMinimized;
                slot.windowCount = static_cast<int>(g.windows.size());
                if (slot.windowCount >= 2) {
                    slot.label += L" (" + std::to_wstring(slot.windowCount) + L")";
                }
            }
        }
        renderSlots_.push_back(std::move(slot));
    }

    const int pinnedCount = static_cast<int>(renderSlots_.size());

    // 2. Dynamic Running Apps (right zone, separated by a crisp vertical divider)
    int dynamicCount = 0;
    if (cfg_.showRunningApps) {
        for (int gIdx = 0; gIdx < static_cast<int>(groups.size()); ++gIdx) {
            if (claimed[static_cast<size_t>(gIdx)]) continue;
            const auto& g = groups[static_cast<size_t>(gIdx)];
            DockRenderSlot slot;
            slot.isPinned = false;
            slot.pinnedIndex = -1;
            slot.runningGroupIndex = gIdx;
            slot.label = g.displayName;
            slot.isRunning = true;
            slot.isForeground = g.hasForeground;
            slot.allMinimized = g.allMinimized;
            slot.windowCount = static_cast<int>(g.windows.size());
            if (slot.windowCount >= 2) {
                slot.label += L" (" + std::to_wstring(slot.windowCount) + L")";
            }
            renderSlots_.push_back(std::move(slot));
            ++dynamicCount;
        }
    }

    const int totalSlots = static_cast<int>(renderSlots_.size());
    const int dividerAfter = (pinnedCount > 0 && dynamicCount > 0) ? (pinnedCount - 1) : -1;

    // 3. Adaptive base icon size so even 20-30 open apps fit gracefully inside the monitor without clipping!
    RECT monRc{};
    ComputeTaskbarSafeBottomPx(monRc);
    const double monDipW = PxToDip(static_cast<int>(monRc.right - monRc.left));
    const double maxAllowedRestW = std::max(260.0, monDipW - 140.0);
    double desiredIconSize = 46.0;
    double desiredGap = 10.0;
    if (totalSlots > 0) {
        const double divExtra = (dividerAfter >= 0) ? physics_.metrics.dividerExtraGap : 0.0;
        const double fullW = totalSlots * desiredIconSize + (totalSlots - 1) * desiredGap + divExtra + 2.0 * physics_.metrics.padX;
        if (fullW > maxAllowedRestW) {
            desiredGap = 7.0;
            const double availForIcons = maxAllowedRestW - 2.0 * physics_.metrics.padX - divExtra - (totalSlots - 1) * desiredGap;
            desiredIconSize = std::clamp(availForIcons / static_cast<double>(totalSlots), 28.0, 46.0);
        }
    }

    physics_.metrics.baseIconSize = desiredIconSize;
    physics_.metrics.iconGap = desiredGap;
    physics_.SetLayout(totalSlots, dividerAfter);
    physics_.ForceRelayout();

    if (hoveredIndex_ >= totalSlots) hoveredIndex_ = -1;
    if (lastTooltipIndex_ >= totalSlots) lastTooltipIndex_ = -1;
}

void DockWindow::SyncWindowBounds() {
    if (!hwnd_) return;
    RECT monRc{};
    const int safeBottom = ComputeTaskbarSafeBottomPx(monRc);
    const int monW = monRc.right - monRc.left;
    const int maxW = std::max(240, monW - 16);
    const int pxW = std::min(maxW, DipToPx(CanvasWidthDip()));
    const int pxH = DipToPx(CanvasHeightDip());

    const int centerX = (monRc.left + monRc.right) / 2 + cfg_.xOffsetPx;
    int left = centerX - pxW / 2;
    left = std::clamp(left, static_cast<int>(monRc.left), std::max(static_cast<int>(monRc.left), static_cast<int>(monRc.right) - pxW));
    const int top = safeBottom - pxH;

    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    if (cur.left != left || cur.top != top || (cur.right - cur.left) != pxW || (cur.bottom - cur.top) != pxH) {
        SetWindowPos(hwnd_, nullptr, left, top, pxW, pxH, SWP_NOZORDER | SWP_NOACTIVATE);
        ResizeSwapChainIfNeeded(static_cast<UINT>(pxW), static_cast<UINT>(pxH));
    }
}

void DockWindow::SetEnabled(bool enable) {
    cfg_.enabled = enable;
    if (!hwnd_) return;
    if (!enable) {
        wantRevealed_ = false;
        revealSpring_.SnapTo(0.0);
        ShowWindow(hwnd_, SW_HIDE);
        runningTracker_.SetSuppressTaskbarDuplicates(false); // Immediately restore Windows Taskbar tabs when Dock disabled!
    } else if (cfg_.displayMode == DockDisplayMode::AutoHide) {
        // Briefly reveal when re-enabling so the user sees it right away, then auto-hide naturally when mouse leaves
        WakeReveal();
        leftHotzoneSince_ = util::NowSeconds();
        runningTracker_.SetSuppressTaskbarDuplicates(EffectiveSuppressTaskbarDuplicates());
    } else {
        wantRevealed_ = true;
        revealSpring_.SetTarget(1.0);
        SyncWindowBounds();
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ReattachLayer();
        runningTracker_.SetSuppressTaskbarDuplicates(EffectiveSuppressTaskbarDuplicates());
        RequestRepaint();
    }
    if (manager_) manager_->SaveLayout();
}

void DockWindow::SetDisplayMode(DockDisplayMode mode) {
    cfg_.displayMode = mode;
    if (!hwnd_ || !cfg_.enabled) return;
    if (mode == DockDisplayMode::AutoHide) {
        ReattachLayer();
        // Keep visible until mouse moves out
        leftHotzoneSince_ = util::NowSeconds();
    } else {
        wantRevealed_ = true;
        revealSpring_.SetTarget(1.0);
        SyncWindowBounds();
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ReattachLayer();
        RequestRepaint();
    }
    if (manager_) manager_->SaveLayout();
}

void DockWindow::SetShowRunningApps(bool show) {
    if (cfg_.showRunningApps == show) return;
    cfg_.showRunningApps = show;
    if (show) {
        runningTracker_.SetSuppressTaskbarDuplicates(EffectiveSuppressTaskbarDuplicates());
        runningTracker_.Start([this]() { ScheduleRunningAppsRefresh(); });
        if (EffectiveSuppressTaskbarDuplicates() && hwnd_) {
            SetTimer(hwnd_, kDockTaskbarReconfirmTimerId, 320, nullptr);
        }
    } else {
        runningTracker_.Stop(); // Restores all Windows Taskbar tabs cleanly
        if (hwnd_) {
            KillTimer(hwnd_, kDockAppsDebounceTimerId);
            KillTimer(hwnd_, kDockTaskbarReconfirmTimerId);
        }
        appsRefreshPending_ = false;
    }
    RebuildUnifiedSlots();
    SyncWindowBounds();
    RequestRepaint();
    if (manager_) manager_->SaveLayout();
}

void DockWindow::SetHideTaskbarDuplicates(bool hide) {
    if (cfg_.hideTaskbarDuplicates == hide) return;
    cfg_.hideTaskbarDuplicates = hide;
    runningTracker_.SetSuppressTaskbarDuplicates(EffectiveSuppressTaskbarDuplicates());
    if (EffectiveSuppressTaskbarDuplicates() && hwnd_) {
        SetTimer(hwnd_, kDockTaskbarReconfirmTimerId, 320, nullptr);
    }
    if (manager_) manager_->SaveLayout();
}

void DockWindow::OnTaskbarRecreated() {
    runningTracker_.OnTaskbarRecreated();
    if (EffectiveSuppressTaskbarDuplicates() && hwnd_) {
        SetTimer(hwnd_, kDockTaskbarReconfirmTimerId, 450, nullptr);
    }
}

void DockWindow::RestoreAllTaskbarTabs() {
    runningTracker_.RestoreAllTaskbarTabs();
}

void DockWindow::SetGlobalTheme(int themeMode) {
    cfg_.themeMode = std::clamp(themeMode, 0, 2);
    ApplyThemeAndBackdrop();
}

bool DockWindow::EffectiveDarkMode() const {
    if (cfg_.themeMode == 1) return true;
    if (cfg_.themeMode == 2) return false;
    return util::IsSystemDarkMode();
}

void DockWindow::ApplyThemeAndBackdrop() {
    if (!hwnd_) return;
    // Always disable DWM rectangular corner clip/shadow on the Dock HWND because the floating capsule
    // is drawn inside a larger transparent DirectComposition headroom canvas!
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    const int noRound = 1; // DWMWCP_DONOTROUND
    DwmSetWindowAttribute(hwnd_, kDwmwaWindowCornerPreference, &noRound, sizeof(noRound));
    constexpr DWORD kDwmwaBorderColor = 34;
    const COLORREF noBorder = 0xFFFFFFFE;
    DwmSetWindowAttribute(hwnd_, kDwmwaBorderColor, &noBorder, sizeof(noBorder));
    MARGINS margins{ -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    RequestRepaint();
}

void DockWindow::ReattachLayer() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (cfg_.displayMode == DockDisplayMode::AlwaysTop) {
        // Explicit user opt-in: float topmost above all normal windows
        SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, 0);
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        // Default AutoHide & DesktopOnly: strictly pinned to the Windows Desktop layer
        // (behind all normal apps, above wallpaper/desktop icons, immune to Win+D!)
        shell::AttachWindowToDesktop(hwnd_, false);
    }
}

void DockWindow::OnDeviceLost() {
    DiscardSwapChain();
}

void DockWindow::OnDeviceRestored() {
    EnsureSwapChain();
    RequestRepaint();
}

void DockWindow::WakeReveal() {
    if (!hwnd_ || !cfg_.enabled) return;
    leftHotzoneSince_ = 0.0;
    if (!wantRevealed_ || !IsWindowVisible(hwnd_)) {
        wantRevealed_ = true;
        SyncWindowBounds();
        if (!IsWindowVisible(hwnd_)) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            ReattachLayer();
        }
        revealSpring_.SetTarget(1.0);
        RequestRepaint();
    }
}

void DockWindow::HideReveal() {
    if (!hwnd_) return;
    if (wantRevealed_) {
        wantRevealed_ = false;
        physics_.SetHover(false, 0.0);
        hoveredIndex_ = -1;
        tooltipAlpha_.SetTarget(0.0);
        revealSpring_.SetTarget(0.0);
        RequestRepaint();
    }
}

void DockWindow::PollAutoHideCursor() {
    if (!hwnd_ || !cfg_.enabled || cfg_.displayMode != DockDisplayMode::AutoHide) {
        return;
    }

    POINT pt{};
    if (!GetCursorPos(&pt)) return;

    RECT monRc{};
    const int safeBottom = ComputeTaskbarSafeBottomPx(monRc);
    const int centerX = (monRc.left + monRc.right) / 2 + cfg_.xOffsetPx;

    // Exact screen-space vertical band of the Dock capsule (strictly ABOVE the Windows Taskbar!)
    const int capBottomY = safeBottom - DipToPx(12.0);
    const int capTopY = capBottomY - DipToPx(physics_.CapsuleHeight());

    // Check whether the cursor is actually touching the unobstructed Windows Desktop (or our own DeskGrid windows).
    // If ANY other normal application window (Chrome, VS Code, Word, Game, etc.) covers this point,
    // the Dock MUST NOT wake up or interfere with the user's app!
    auto isPointOnDesktopOrOwnApp = [&](POINT p, bool allowGridDuringDrag) -> bool {
        if (shell::IsPointOverWindowsDesktop(p)) return true;
        HWND hUnder = WindowFromPoint(p);
        if (!hUnder) return false;
        HWND root = GetAncestor(hUnder, GA_ROOT);
        if (root == hwnd_) return true;
        // Only let a GridWindow wake the hidden Dock if user is actively dragging an icon (LBUTTON held),
        // so browsing inside a bottom-edge 4x4 window never accidentally pops up the Dock!
        if (allowGridDuringDrag && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) &&
            manager_ && manager_->FindWindowByHwnd(root) != nullptr) {
            return true;
        }
        return false;
    };

    const bool desktopVisibleAtCursor = isPointOnDesktopOrOwnApp(pt, !wantRevealed_);

    if (!wantRevealed_) {
        // Hidden state: wake ONLY when cursor touches the Dock's floating footprint on the unobstructed Desktop!
        if (!desktopVisibleAtCursor) {
            return;
        }
        const double restCapW = std::max(physics_.metrics.baseIconSize, physics_.RestContentWidth()) + 2.0 * physics_.metrics.padX;
        const int halfW = std::max(DipToPx(100.0), DipToPx(restCapW * 0.5 + 8.0));
        if (pt.x >= centerX - halfW && pt.x <= centerX + halfW &&
            pt.y >= capTopY && pt.y <= capBottomY) {
            WakeReveal();
        }
    } else {
        // Revealed state: stay visible while cursor is inside the live Dock capsule + upward magnified icon headroom
        // AND not covered by another app, or while dragging/showing context menu.
        if (oleDragHovering_ || menuOpen_ || draggingOffset_) {
            leftHotzoneSince_ = 0.0;
            return;
        }
        const double liveCapW = physics_.CurrentCapsuleWidth();
        const int halfW = std::max(DipToPx(115.0), DipToPx(liveCapW * 0.5 + 24.0));
        const int keepTopY = safeBottom - DipToPx(CanvasHeightDip() + 6.0);
        const int keepBottomY = capBottomY + DipToPx(8.0);
        const bool inKeepAlive = desktopVisibleAtCursor
            && (pt.x >= centerX - halfW && pt.x <= centerX + halfW &&
                pt.y >= keepTopY && pt.y <= keepBottomY);
        if (inKeepAlive) {
            leftHotzoneSince_ = 0.0;
        } else {
            const double now = util::NowSeconds();
            if (leftHotzoneSince_ <= 0.0) {
                leftHotzoneSince_ = now;
            } else if ((now - leftHotzoneSince_) >= (desktopVisibleAtCursor ? 0.18 : 0.05)) {
                HideReveal();
            }
        }
    }
}

bool DockWindow::IsAnimating() const {
    if (!hwnd_ || !cfg_.enabled) return false;
    if (!IsWindowVisible(hwnd_) && !wantRevealed_) return false;
    return physics_.IsAnimating()
        || revealSpring_.active
        || tooltipAlpha_.active
        || oleDragHovering_
        || needsRepaint_;
}

void DockWindow::RequestRepaint() {
    needsRepaint_ = true;
}

bool DockWindow::StepAndRender(double nowSec, double dtSec) {
    lastStepTime_ = nowSec;
    if (!hwnd_ || !cfg_.enabled) {
        needsRepaint_ = false;
        return false;
    }
    if (!IsWindowVisible(hwnd_) && !wantRevealed_) {
        needsRepaint_ = false;
        return false;
    }

    bool dirty = needsRepaint_;
    if (revealSpring_.Step(dtSec, revealParams_)) {
        dirty = true;
    }
    if (physics_.Step(dtSec)) {
        dirty = true;
    }
    if (tooltipAlpha_.Step(dtSec, tooltipParams_)) {
        dirty = true;
    }

    // Once auto-hide finishes sliding completely down, hide the HWND cleanly -> 0% GPU/CPU & zero click blocking!
    if (!wantRevealed_ && !revealSpring_.active && revealSpring_.position <= 0.005) {
        if (IsWindowVisible(hwnd_)) {
            ShowWindow(hwnd_, SW_HIDE);
        }
        needsRepaint_ = false;
        return false;
    }

    if (dirty) {
        needsRepaint_ = false;
        RenderFrame();
    }
    return IsAnimating();
}

bool DockWindow::EnsureSwapChain() {
    if (!hwnd_ || !d2d_ || !d2d_->IsValid()) return false;
    if (swapChain_ && d2dCtx_ && targetBitmap_) return true;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const UINT pxW = static_cast<UINT>(std::max(1L, rc.right - rc.left));
    const UINT pxH = static_cast<UINT>(std::max(1L, rc.bottom - rc.top));

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = pxW;
    desc.Height = pxH;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    HRESULT hr = d2d_->DXGIFactory()->CreateSwapChainForComposition(
        d2d_->D3DDevice(), &desc, nullptr, swapChain_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;

    hr = d2d_->D2DDevice()->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dCtx_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;

    d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    d2dCtx_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    ComPtr<IDXGISurface> backBuffer;
    hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr)) return false;

    D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_), static_cast<float>(dpi_));

    hr = d2dCtx_->CreateBitmapFromDxgiSurface(backBuffer.Get(), &bmpProps, targetBitmap_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;
    d2dCtx_->SetTarget(targetBitmap_.Get());

    hr = d2d_->DCompDevice()->CreateTargetForHwnd(hwnd_, TRUE, dcompTarget_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;
    hr = d2d_->DCompDevice()->CreateVisual(dcompVisual_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return false;
    hr = dcompVisual_->SetContent(swapChain_.Get());
    if (FAILED(hr)) return false;
    hr = dcompTarget_->SetRoot(dcompVisual_.Get());
    if (FAILED(hr)) return false;
    d2d_->DCompDevice()->Commit();

    swapPxW_ = pxW;
    swapPxH_ = pxH;
    return true;
}

void DockWindow::DiscardSwapChain() {
    if (d2dCtx_) d2dCtx_->SetTarget(nullptr);
    targetBitmap_.Reset();
    d2dCtx_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    swapChain_.Reset();
    swapPxW_ = 0;
    swapPxH_ = 0;
}

void DockWindow::ResizeSwapChainIfNeeded(UINT pxW, UINT pxH) {
    if (pxW == 0 || pxH == 0) return;
    if (!swapChain_) {
        EnsureSwapChain();
        return;
    }
    if (pxW == swapPxW_ && pxH == swapPxH_) return;

    d2dCtx_->SetTarget(nullptr);
    targetBitmap_.Reset();

    HRESULT hr = swapChain_->ResizeBuffers(2, pxW, pxH, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    if (FAILED(hr)) {
        DiscardSwapChain();
        EnsureSwapChain();
        return;
    }

    ComPtr<IDXGISurface> backBuffer;
    if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) {
        D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(dpi_), static_cast<float>(dpi_));
        if (SUCCEEDED(d2dCtx_->CreateBitmapFromDxgiSurface(backBuffer.Get(), &bmpProps, targetBitmap_.ReleaseAndGetAddressOf()))) {
            d2dCtx_->SetTarget(targetBitmap_.Get());
            d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            swapPxW_ = pxW;
            swapPxH_ = pxH;
        }
    }
}

bool DockWindow::RenderFrame() {
    if (!EnsureSwapChain()) return false;
    if (icons_) {
        icons_->ProcessReadyUploads(d2d_->SharedUploadContext());
    }

    const float reveal = static_cast<float>(std::clamp(revealSpring_.position, 0.0, 1.0));
    const float W = static_cast<float>(PxToDip(static_cast<int>(swapPxW_)));
    const float centerX = W * 0.5f;
    const float capW = static_cast<float>(physics_.CurrentCapsuleWidth());
    const float capH = static_cast<float>(physics_.CapsuleHeight());
    const float capBottom = static_cast<float>(CapsuleBottomDip(reveal));
    const float capTop = capBottom - capH;
    const float capLeft = centerX - capW * 0.5f;
    const float capRight = centerX + capW * 0.5f;
    const bool dark = EffectiveDarkMode();

    d2dCtx_->BeginDraw();
    d2dCtx_->SetTransform(D2D1::Matrix3x2F::Identity());
    d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));

    if (reveal <= 0.004f) {
        d2dCtx_->EndDraw();
        swapChain_->Present(0, 0);
        return true;
    }

    ComPtr<ID2D1SolidColorBrush> brush;
    d2dCtx_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0), &brush);

    // 1. Sleek macOS-style floating ultra-clear glass capsule
    D2D1_COLOR_F bgCol;
    if (cfg_.backdrop == shell::BackdropStyle::PureInvisible) {
        const float a = (0.025f + (oleDragHovering_ ? 0.10f : 0.0f)) * reveal;
        bgCol = dark ? D2D1::ColorF(0.06f, 0.07f, 0.09f, a) : D2D1::ColorF(0.98f, 0.98f, 1.0f, a);
    } else if (cfg_.backdrop == shell::BackdropStyle::UltraClear) {
        const float a = ((dark ? 0.15f : 0.18f) + (oleDragHovering_ ? 0.08f : 0.0f)) * reveal;
        bgCol = dark ? D2D1::ColorF(0.07f, 0.08f, 0.11f, a) : D2D1::ColorF(0.96f, 0.97f, 0.99f, a);
    } else if (cfg_.backdrop == shell::BackdropStyle::LightMist) {
        bgCol = dark ? D2D1::ColorF(0.09f, 0.10f, 0.13f, 0.28f * reveal) : D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.34f * reveal);
    } else {
        bgCol = dark ? D2D1::ColorF(0.10f, 0.11f, 0.14f, 0.48f * reveal) : D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.56f * reveal);
    }

    const float radius = 18.0f;
    D2D1_ROUNDED_RECT capRect = D2D1::RoundedRect(D2D1::RectF(capLeft, capTop, capRight, capBottom), radius, radius);

    // Soft ambient grounding shadow underneath capsule
    if (cfg_.backdrop != shell::BackdropStyle::PureInvisible) {
        brush->SetColor(D2D1::ColorF(0, 0, 0, 0.14f * reveal));
        d2dCtx_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(capLeft + 2.0f, capTop + 3.0f, capRight - 2.0f, capBottom + 3.0f), radius, radius),
            brush.Get());
    }

    brush->SetColor(bgCol);
    d2dCtx_->FillRoundedRectangle(capRect, brush.Get());

    // Specular rim border (brightens softly in accent blue during drag-over)
    const float borderAlpha = oleDragHovering_
        ? 0.85f * reveal
        : (cfg_.backdrop == shell::BackdropStyle::PureInvisible ? 0.14f * reveal : 0.24f * reveal);
    brush->SetColor(oleDragHovering_
        ? D2D1::ColorF(0.38f, 0.76f, 1.0f, borderAlpha)
        : (dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, borderAlpha) : D2D1::ColorF(0.0f, 0.0f, 0.0f, borderAlpha * 0.75f)));
    d2dCtx_->DrawRoundedRectangle(capRect, brush.Get(), oleDragHovering_ ? 1.5f : 1.0f);

    // 2. Empty Dock minimal '+' glyph (zero cluttered text!)
    const auto& slots = physics_.Slots();
    const auto& runGroups = runningTracker_.Groups();
    const int totalSlots = static_cast<int>(renderSlots_.size());
    if (totalSlots == 0) {
        const float cy = (capTop + capBottom) * 0.5f;
        brush->SetColor(D2D1::ColorF(1, 1, 1, 0.45f * reveal));
        d2dCtx_->DrawLine(D2D1::Point2F(centerX - 9.0f, cy), D2D1::Point2F(centerX + 9.0f, cy), brush.Get(), 1.6f);
        d2dCtx_->DrawLine(D2D1::Point2F(centerX, cy - 9.0f), D2D1::Point2F(centerX, cy + 9.0f), brush.Get(), 1.6f);
    }

    // 2.5 Sleek macOS-style vertical divider strictly between Pinned items (left) and Running apps (right)
    if (physics_.HasDivider()) {
        const float divX = centerX + static_cast<float>(physics_.DividerX());
        brush->SetColor(dark
            ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.28f * reveal)
            : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.22f * reveal));
        d2dCtx_->DrawLine(
            D2D1::Point2F(divX, capTop + 11.0f),
            D2D1::Point2F(divX, capBottom - 11.0f),
            brush.Get(), 1.25f);
    }

    // 3. Wave-Magnified Icons (bottom-aligned, growing cleanly upward above capsule rim!)
    const float baselineY = capBottom - static_cast<float>(physics_.metrics.padY);
    // Request crisp high-res icons matching peak magnification size so zoomed icons stay razor-sharp!
    const int iconPx = std::clamp(DipToPx(physics_.metrics.baseIconSize * cfg_.maxScale), 72, 128);

    for (int i = 0; i < totalSlots && i < static_cast<int>(slots.size()); ++i) {
        const auto& sl = slots[static_cast<size_t>(i)];
        const auto& rs = renderSlots_[static_cast<size_t>(i)];
        const float sz = static_cast<float>(sl.size);
        const float ix = centerX + static_cast<float>(sl.left);
        const float iy = baselineY - sz - static_cast<float>(sl.bounceY);
        D2D1_RECT_F iconRect = D2D1::RectF(ix, iy, ix + sz, iy + sz);

        // Authentic macOS running indicator strictly beneath the icon:
        // - Active foreground app => crisp luminous horizontal pill
        // - Running / minimized app => clean glowing dot
        if (rs.isRunning) {
            const float dotX = ix + sz * 0.5f;
            const float dotY = capBottom - 4.0f;
            if (rs.isForeground) {
                brush->SetColor(dark
                    ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f * reveal)
                    : D2D1::ColorF(0.16f, 0.54f, 1.0f, 0.96f * reveal));
                d2dCtx_->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(dotX - 5.0f, dotY - 1.5f, dotX + 5.0f, dotY + 1.5f), 1.5f, 1.5f),
                    brush.Get());
            } else {
                const float dotAlpha = rs.allMinimized ? 0.56f : 0.80f;
                brush->SetColor(dark
                    ? D2D1::ColorF(1.0f, 1.0f, 1.0f, dotAlpha * reveal)
                    : D2D1::ColorF(0.12f, 0.14f, 0.18f, dotAlpha * reveal));
                d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 2.1f, 2.1f), brush.Get());
            }
        }

        ID2D1Bitmap* bmp = nullptr;
        if (icons_) {
            if (rs.isPinned && rs.pinnedIndex >= 0 && rs.pinnedIndex < static_cast<int>(cfg_.items.size())) {
                bmp = icons_->GetOrRequest(d2d_->SharedUploadContext(), hwnd_, cfg_.items[static_cast<size_t>(rs.pinnedIndex)], iconPx);
            } else if (!rs.isPinned && rs.runningGroupIndex >= 0 && rs.runningGroupIndex < static_cast<int>(runGroups.size())) {
                const auto& grp = runGroups[static_cast<size_t>(rs.runningGroupIndex)];
                bmp = icons_->GetOrRequestRunningAppIcon(
                    d2d_->SharedUploadContext(), hwnd_, grp.appKey, grp.exePath, grp.aumid, grp.PrimaryHwnd(), iconPx);
            }
        }

        if (bmp) {
            d2dCtx_->DrawBitmap(bmp, iconRect, reveal, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            brush->SetColor(D2D1::ColorF(1, 1, 1, 0.16f * reveal));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(iconRect, 10.0f, 10.0f), brush.Get());
        }
    }

    // 4. Drag-over insertion indicator bar (strictly inside Pinned zone)
    const int pinnedCount = static_cast<int>(cfg_.items.size());
    if (oleDragHovering_ && pinnedCount > 0 && oleDragInsertIdx_ >= 0) {
        const int clampedIdx = std::clamp(oleDragInsertIdx_, 0, pinnedCount);
        float barX = centerX;
        if (clampedIdx < pinnedCount && clampedIdx < static_cast<int>(slots.size())) {
            barX = centerX + static_cast<float>(slots[static_cast<size_t>(clampedIdx)].left - physics_.metrics.iconGap * 0.5);
        } else if (pinnedCount - 1 < static_cast<int>(slots.size())) {
            barX = centerX + static_cast<float>(slots[static_cast<size_t>(pinnedCount - 1)].right + physics_.metrics.iconGap * 0.5);
        }
        brush->SetColor(D2D1::ColorF(0.38f, 0.78f, 1.0f, 0.95f * reveal));
        d2dCtx_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(barX - 1.5f, capTop + 8.0f, barX + 1.5f, capBottom - 8.0f), 1.5f, 1.5f),
            brush.Get());
    }

    // 5. macOS-style floating name tooltip bubble strictly above hovered icon!
    const float tipA = static_cast<float>(std::clamp(tooltipAlpha_.position, 0.0, 1.0)) * reveal;
    const int tipIdx = (hoveredIndex_ >= 0) ? hoveredIndex_ : lastTooltipIndex_;
    if (tipA > 0.02f && tipIdx >= 0 && tipIdx < totalSlots && tipIdx < static_cast<int>(slots.size()) && !oleDragHovering_) {
        const auto& sl = slots[static_cast<size_t>(tipIdx)];
        const auto& label = renderSlots_[static_cast<size_t>(tipIdx)].label;
        if (!label.empty()) {
            ComPtr<IDWriteTextLayout> layout;
            d2d_->DWriteFactory()->CreateTextLayout(
                label.c_str(), static_cast<UINT32>(label.size()),
                d2d_->LabelFormat(), 200.0f, 22.0f, &layout);
            float textW = 64.0f;
            if (layout) {
                layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(layout->GetMetrics(&tm))) {
                    textW = std::clamp(tm.widthIncludingTrailingWhitespace, 24.0f, 196.0f);
                }
            }

            const float bubbleW = textW + 18.0f;
            const float bubbleH = 23.0f;
            const float iconCenterX = centerX + static_cast<float>((sl.left + sl.right) * 0.5);
            const float iconTopY = baselineY - static_cast<float>(sl.size) - static_cast<float>(sl.bounceY);
            const float bx = std::clamp(iconCenterX - bubbleW * 0.5f, 4.0f, W - bubbleW - 4.0f);
            const float by = std::max(2.0f, iconTopY - bubbleH - 10.0f);

            D2D1_ROUNDED_RECT bubbleRR = D2D1::RoundedRect(D2D1::RectF(bx, by, bx + bubbleW, by + bubbleH), 7.0f, 7.0f);
            brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.78f * tipA));
            d2dCtx_->FillRoundedRectangle(bubbleRR, brush.Get());
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f * tipA));
            d2dCtx_->DrawRoundedRectangle(bubbleRR, brush.Get(), 0.8f);

            // Small downward pointer triangle
            ComPtr<ID2D1PathGeometry> tri;
            if (SUCCEEDED(d2d_->D2DFactory()->CreatePathGeometry(&tri))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(tri->Open(&sink))) {
                    const float px = std::clamp(iconCenterX, bx + 10.0f, bx + bubbleW - 10.0f);
                    sink->BeginFigure(D2D1::Point2F(px - 4.5f, by + bubbleH), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(D2D1::Point2F(px + 4.5f, by + bubbleH));
                    sink->AddLine(D2D1::Point2F(px, by + bubbleH + 4.5f));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.78f * tipA));
                    d2dCtx_->FillGeometry(tri.Get(), brush.Get());
                }
            }

            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f * tipA));
            d2dCtx_->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), d2d_->LabelFormat(),
                D2D1::RectF(bx + 6.0f, by + 3.5f, bx + bubbleW - 6.0f, by + bubbleH - 2.0f),
                brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }

    HRESULT hr = d2dCtx_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        if (manager_) manager_->HandleGpuDeviceLost();
        return false;
    }

    hr = swapChain_->Present(0, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (manager_) manager_->HandleGpuDeviceLost();
        return false;
    }
    return true;
}

bool DockWindow::ExtractItemByRuntimeId(uint64_t runtimeId, shell::GridItem& outItem) {
    for (auto it = cfg_.items.begin(); it != cfg_.items.end(); ++it) {
        if (it->runtimeId == runtimeId) {
            outItem = std::move(*it);
            cfg_.items.erase(it);
            RebuildUnifiedSlots();
            hoveredIndex_ = -1;
            SyncWindowBounds();
            RequestRepaint();
            return true;
        }
    }
    return false;
}

int DockWindow::CountVaultedItems() const {
    int n = 0;
    for (const auto& it : cfg_.items) {
        if (it.isVaulted) ++n;
    }
    return n;
}

bool DockWindow::RestoreAllVaultedItemsToDesktop(int& outRestoredCount) {
    outRestoredCount = 0;
    bool changed = false;
    for (auto it = cfg_.items.begin(); it != cfg_.items.end(); ) {
        if (it->isVaulted && shell::RestoreItemToDesktop(*it)) {
            ++outRestoredCount;
            it = cfg_.items.erase(it);
            changed = true;
            continue;
        }
        ++it;
    }
    if (changed) {
        RebuildUnifiedSlots();
        hoveredIndex_ = -1;
        SyncWindowBounds();
        RequestRepaint();
        if (manager_) manager_->SaveLayout();
    }
    return changed;
}

// ============================================================================
// OLE Drag & Drop (100% unified with 4x4 GridWindows + Zero-Clone Public Desktop!)
// ============================================================================
void DockWindow::OnOleDragEnter(POINT clientPt, bool /*isInternal*/, bool isSameWindow, int /*incomingCount*/, DWORD /*keyState*/) {
    oleDragHovering_ = true;
    oleDragIsSameWindow_ = isSameWindow;
    WakeReveal();
    SetTimer(hwnd_, kDockModalAnimTimerId, 10, nullptr);

    const double centerX = PxToDip(static_cast<int>(swapPxW_)) * 0.5;
    const double relX = PxToDip(clientPt.x) - centerX;
    physics_.SetHover(true, relX);
    oleDragInsertIdx_ = physics_.HitTestInsertionIndex(relX, static_cast<int>(cfg_.items.size()));
    RequestRepaint();
}

void DockWindow::OnOleDragOver(POINT clientPt, bool isInternal, DWORD /*keyState*/, DWORD& outEffect) {
    const double centerX = PxToDip(static_cast<int>(swapPxW_)) * 0.5;
    const double relX = PxToDip(clientPt.x) - centerX;
    physics_.SetHover(true, relX);
    const int nextIdx = physics_.HitTestInsertionIndex(relX, static_cast<int>(cfg_.items.size()));
    if (nextIdx != oleDragInsertIdx_) {
        oleDragInsertIdx_ = nextIdx;
    }
    RequestRepaint();
    outEffect = isInternal ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
}

void DockWindow::OnOleDragLeave() {
    KillTimer(hwnd_, kDockModalAnimTimerId);
    oleDragHovering_ = false;
    oleDragIsSameWindow_ = false;
    oleDragInsertIdx_ = -1;
    physics_.SetHover(false, 0.0);
    RequestRepaint();
}

bool DockWindow::OnOleDrop(POINT clientPt, shell::DroppedContent&& content, IDataObject* /*rawDataObj*/, DWORD /*keyState*/, DWORD& outEffect) {
    KillTimer(hwnd_, kDockModalAnimTimerId);
    oleDragHovering_ = false;
    oleDragIsSameWindow_ = false;
    oleDragInsertIdx_ = -1;

    const double centerX = PxToDip(static_cast<int>(swapPxW_)) * 0.5;
    int insertIdx = physics_.HitTestInsertionIndex(PxToDip(clientPt.x) - centerX, static_cast<int>(cfg_.items.size()));

    // Case 1: Internal Dock reorder OR transfer from any 4x4 GridWindow!
    if (content.isInternal) {
        if (content.internal.sourceHwnd == hwnd_) {
            int fromIdx = -1;
            for (int i = 0; i < static_cast<int>(cfg_.items.size()); ++i) {
                if (cfg_.items[static_cast<size_t>(i)].runtimeId == content.internal.itemRuntimeId) {
                    fromIdx = i;
                    break;
                }
            }
            if (fromIdx >= 0) {
                int toIdx = std::clamp(insertIdx, 0, static_cast<int>(cfg_.items.size()) - 1);
                if (fromIdx != toIdx) {
                    shell::GridItem moved = std::move(cfg_.items[static_cast<size_t>(fromIdx)]);
                    cfg_.items.erase(cfg_.items.begin() + fromIdx);
                    cfg_.items.insert(cfg_.items.begin() + toIdx, std::move(moved));
                    RebuildUnifiedSlots();
                    if (manager_) manager_->SaveLayout();
                }
            }
            outEffect = DROPEFFECT_MOVE;
            RequestRepaint();
            return true;
        } else if (manager_) {
            shell::GridItem transferred;
            if (manager_->ExtractItemFromAnyWindow(content.internal.sourceHwnd, content.internal.itemRuntimeId, transferred)) {
                shell::MoveVaultedItemToFolder(transferred, VaultDir());
                insertIdx = std::clamp(insertIdx, 0, static_cast<int>(cfg_.items.size()));
                cfg_.items.insert(cfg_.items.begin() + insertIdx, std::move(transferred));
                RebuildUnifiedSlots();
                SyncWindowBounds();
                manager_->SaveLayout();
                outEffect = DROPEFFECT_MOVE;
                RequestRepaint();
                return true;
            }
        }
        outEffect = DROPEFFECT_NONE;
        return false;
    }

    // Case 2: External items dropped from User Desktop / Public Desktop / Explorer / Browser
    std::vector<shell::GridItem> added;
    std::vector<std::wstring> publicDesktopQueue;
    const std::wstring vaultDir = VaultDir();

    auto isPublicDesktopPidl = [&](LPCITEMIDLIST pidl, std::wstring& outPath) -> bool {
        ComPtr<IShellItem> sh;
        if (FAILED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&sh))) || !sh) return false;
        PWSTR fsPath = nullptr;
        if (SUCCEEDED(sh->GetDisplayName(SIGDN_FILESYSPATH, &fsPath)) && fsPath && fsPath[0] != L'\0') {
            std::wstring p(fsPath);
            CoTaskMemFree(fsPath);
            if (util::IsDirectChildOfPublicDesktop(p)) {
                outPath = std::move(p);
                return true;
            }
        } else if (fsPath) {
            CoTaskMemFree(fsPath);
        }
        return false;
    };

    if (!content.pidls.empty()) {
        for (PIDLIST_ABSOLUTE pidl : content.pidls) {
            std::wstring pubPath;
            if (isPublicDesktopPidl(pidl, pubPath)) {
                publicDesktopQueue.push_back(std::move(pubPath));
                continue;
            }
            if (auto item = shell::CreateItemFromPidl(pidl, vaultDir, true, hwnd_)) {
                if (!manager_ || !manager_->HasDuplicateItem(*item)) {
                    added.push_back(std::move(*item));
                }
            }
        }
    } else if (!content.filePaths.empty()) {
        for (const auto& path : content.filePaths) {
            if (util::IsDirectChildOfPublicDesktop(path)) {
                publicDesktopQueue.push_back(path);
                continue;
            }
            if (auto item = shell::CreateItemFromPath(path, vaultDir, true, hwnd_)) {
                if (!manager_ || !manager_->HasDuplicateItem(*item)) {
                    added.push_back(std::move(*item));
                }
            }
        }
    } else if (!content.url.empty()) {
        if (auto item = shell::CreateItemFromUrl(content.url, content.urlTitle, vaultDir)) {
            added.push_back(std::move(*item));
        }
    }

    insertIdx = std::clamp(insertIdx, 0, static_cast<int>(cfg_.items.size()));
    if (!added.empty()) {
        for (auto& item : added) {
            cfg_.items.insert(cfg_.items.begin() + insertIdx, std::move(item));
            ++insertIdx;
        }
        RebuildUnifiedSlots();
        SyncWindowBounds();
        if (manager_) manager_->SaveLayout();
        RequestRepaint();
    }

    if (!publicDesktopQueue.empty()) {
        for (auto& p : publicDesktopQueue) pendingPublicDesktopPaths_.push_back(std::move(p));
        pendingPublicInsertIdx_ = insertIdx;
        PostMessageW(hwnd_, WM_DOCK_PUBLIC_DROP, 0, 0);
        outEffect = DROPEFFECT_COPY;
        return true;
    }

    outEffect = added.empty() ? DROPEFFECT_NONE : DROPEFFECT_COPY;
    return !added.empty();
}

void DockWindow::ProcessPendingPublicDesktopDrop() {
    if (pendingPublicDesktopPaths_.empty()) return;
    std::vector<std::wstring> batch;
    batch.swap(pendingPublicDesktopPaths_);
    int insertIdx = pendingPublicInsertIdx_;
    pendingPublicInsertIdx_ = -1;

    menuOpen_ = true; // Prevent auto-hide while UAC consent dialog is visible
    auto movedItems = shell::BatchVaultPublicDesktopItems(hwnd_, batch, VaultDir());
    menuOpen_ = false;
    if (movedItems.empty()) return;

    if (insertIdx < 0 || insertIdx > static_cast<int>(cfg_.items.size())) {
        insertIdx = static_cast<int>(cfg_.items.size());
    }
    bool insertedAny = false;
    for (auto& item : movedItems) {
        if (!manager_ || !manager_->HasDuplicateItem(item)) {
            cfg_.items.insert(cfg_.items.begin() + insertIdx, std::move(item));
            ++insertIdx;
            insertedAny = true;
        }
    }
    if (insertedAny) {
        RebuildUnifiedSlots();
        SyncWindowBounds();
        if (manager_) manager_->SaveLayout();
        RequestRepaint();
    }
}

void DockWindow::BeginOffsetDrag(POINT screenPt) {
    draggingOffset_ = true;
    offsetDragStartScreen_ = screenPt;
    offsetDragStartX_ = cfg_.xOffsetPx;
    offsetDragStartY_ = cfg_.yOffsetPx;
    SetCapture(hwnd_);
}

void DockWindow::UpdateOffsetDrag(POINT screenPt) {
    if (!draggingOffset_) return;
    int nextOffX = offsetDragStartX_ + (screenPt.x - offsetDragStartScreen_.x);
    int nextOffY = offsetDragStartY_ - (screenPt.y - offsetDragStartScreen_.y); // Dragging UP increases upward clearance
    // Magnetic snap back to horizontal center & default taskbar clearance!
    if (std::abs(nextOffX) <= 18) nextOffX = 0;
    if (nextOffY <= 12) nextOffY = 0; // Strictly clamped >= 0 so Dock NEVER drops into the taskbar!
    cfg_.xOffsetPx = nextOffX;
    cfg_.yOffsetPx = nextOffY;
    SyncWindowBounds();
}

void DockWindow::EndOffsetDrag() {
    if (!draggingOffset_) return;
    draggingOffset_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (manager_) manager_->SaveLayout();
}

void DockWindow::ShowDockContextMenu(POINT screenPt) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING | (cfg_.showRunningApps ? MF_CHECKED : 0), kDockMenuToggleRunning, L"显示正在运行的应用（Mac 任务栏模式）");
    AppendMenuW(hMenu, MF_STRING | (cfg_.hideTaskbarDuplicates ? MF_CHECKED : 0) | (cfg_.showRunningApps ? 0 : MF_GRAYED),
        kDockMenuToggleHideTaskbarDup, L"隐藏系统任务栏重复图标");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    HMENU hMode = CreatePopupMenu();
    AppendMenuW(hMode, MF_STRING | (cfg_.displayMode == DockDisplayMode::DesktopOnly ? MF_CHECKED : 0), kDockMenuModeDesktopOnly, L"桌面常驻显示（推荐，不遮挡其他软件）");
    AppendMenuW(hMode, MF_STRING | (cfg_.displayMode == DockDisplayMode::AutoHide ? MF_CHECKED : 0), kDockMenuModeAutoHide, L"桌面自动隐藏（仅在桌面碰到时浮现）");
    AppendMenuW(hMode, MF_STRING | (cfg_.displayMode == DockDisplayMode::AlwaysTop ? MF_CHECKED : 0), kDockMenuModeAlwaysTop, L"全局始终置顶（在所有软件上方）");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hMode), L"悬浮与隐藏模式");

    HMENU hScale = CreatePopupMenu();
    AppendMenuW(hScale, MF_STRING | (cfg_.maxScale < 1.45 ? MF_CHECKED : 0), kDockMenuScaleSoft, L"轻柔放大 (1.35×)");
    AppendMenuW(hScale, MF_STRING | (cfg_.maxScale >= 1.45 && cfg_.maxScale <= 1.65 ? MF_CHECKED : 0), kDockMenuScaleClassic, L"经典 Mac 波浪 (1.56×)");
    AppendMenuW(hScale, MF_STRING | (cfg_.maxScale > 1.65 ? MF_CHECKED : 0), kDockMenuScaleStrong, L"强烈放大 (1.78×)");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hScale), L"悬停放大倍率");

    HMENU hBackdrop = CreatePopupMenu();
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::UltraClear ? MF_CHECKED : 0), kDockMenuBackdropUltra, L"极透胶囊（默认）");
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::PureInvisible ? MF_CHECKED : 0), kDockMenuBackdropPure, L"全透明无底色");
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::LightMist ? MF_CHECKED : 0), kDockMenuBackdropMist, L"轻透薄雾");
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::FrostedGlass ? MF_CHECKED : 0), kDockMenuBackdropFrosted, L"磨砂毛玻璃");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hBackdrop), L"透明度与质感");

    HMENU hTheme = CreatePopupMenu();
    AppendMenuW(hTheme, MF_STRING | (cfg_.themeMode == 0 ? MF_CHECKED : 0), kDockMenuThemeAuto, L"跟随系统");
    AppendMenuW(hTheme, MF_STRING | (cfg_.themeMode == 1 ? MF_CHECKED : 0), kDockMenuThemeDark, L"深色");
    AppendMenuW(hTheme, MF_STRING | (cfg_.themeMode == 2 ? MF_CHECKED : 0), kDockMenuThemeLight, L"浅色");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hTheme), L"配色主题");

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, kDockMenuResetCenter, L"重置居中位置");
    AppendMenuW(hMenu, MF_STRING, kDockMenuNewGrid, L"新建 4×4 窗口");
    const int vaulted = CountVaultedItems();
    if (vaulted > 0) {
        std::wstring label = L"将常用栏收纳的 " + std::to_wstring(vaulted) + L" 项还原到桌面";
        AppendMenuW(hMenu, MF_STRING, kDockMenuRestoreVault, label.c_str());
    }
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, kDockMenuDisableDock, L"暂时关闭悬浮常用栏（可在托盘重新开启）");

    menuOpen_ = true;
    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr);
    menuOpen_ = false;
    DestroyMenu(hMenu);

    switch (cmd) {
        case kDockMenuToggleRunning: SetShowRunningApps(!cfg_.showRunningApps); break;
        case kDockMenuToggleHideTaskbarDup: SetHideTaskbarDuplicates(!cfg_.hideTaskbarDuplicates); break;
        case kDockMenuModeAutoHide: SetDisplayMode(DockDisplayMode::AutoHide); break;
        case kDockMenuModeAlwaysTop: SetDisplayMode(DockDisplayMode::AlwaysTop); break;
        case kDockMenuModeDesktopOnly: SetDisplayMode(DockDisplayMode::DesktopOnly); break;
        case kDockMenuScaleSoft:
        case kDockMenuScaleClassic:
        case kDockMenuScaleStrong:
            cfg_.maxScale = (cmd == kDockMenuScaleSoft) ? 1.35 : (cmd == kDockMenuScaleClassic ? 1.56 : 1.78);
            physics_.metrics.maxScale = cfg_.maxScale;
            SyncWindowBounds();
            if (manager_) manager_->SaveLayout();
            RequestRepaint();
            break;
        case kDockMenuBackdropUltra:
        case kDockMenuBackdropPure:
        case kDockMenuBackdropMist:
        case kDockMenuBackdropFrosted:
            cfg_.backdrop = static_cast<shell::BackdropStyle>(cmd - kDockMenuBackdropUltra);
            ApplyThemeAndBackdrop();
            if (manager_) manager_->SaveLayout();
            break;
        case kDockMenuThemeAuto: SetGlobalTheme(0); if (manager_) manager_->SaveLayout(); break;
        case kDockMenuThemeDark: SetGlobalTheme(1); if (manager_) manager_->SaveLayout(); break;
        case kDockMenuThemeLight: SetGlobalTheme(2); if (manager_) manager_->SaveLayout(); break;
        case kDockMenuResetCenter:
            cfg_.xOffsetPx = 0;
            cfg_.yOffsetPx = 0;
            SyncWindowBounds();
            if (manager_) manager_->SaveLayout();
            break;
        case kDockMenuNewGrid:
            if (manager_) manager_->CreateNewWindow();
            break;
        case kDockMenuRestoreVault: {
            int n = 0;
            RestoreAllVaultedItemsToDesktop(n);
            break;
        }
        case kDockMenuDisableDock:
            SetEnabled(false);
            break;
        default:
            break;
    }
}

void DockWindow::HandlePinnedShellContextMenu(POINT screenPt, int pinnedIdx) {
    if (pinnedIdx < 0 || pinnedIdx >= static_cast<int>(cfg_.items.size())) return;
    menuOpen_ = true;
    const auto outcome = shell::ShowItemShellContextMenu(hwnd_, screenPt, cfg_.items[static_cast<size_t>(pinnedIdx)]);
    menuOpen_ = false;

    if (outcome == shell::ContextMenuOutcome::RequestRestoreToDesktop) {
        if (shell::RestoreItemToDesktop(cfg_.items[static_cast<size_t>(pinnedIdx)])) {
            cfg_.items.erase(cfg_.items.begin() + pinnedIdx);
            RebuildUnifiedSlots();
            SyncWindowBounds();
            if (manager_) manager_->SaveLayout();
        }
    } else if (outcome == shell::ContextMenuOutcome::RequestRemoveFromGrid) {
        cfg_.items.erase(cfg_.items.begin() + pinnedIdx);
        RebuildUnifiedSlots();
        SyncWindowBounds();
        if (manager_) manager_->SaveLayout();
    } else if (outcome == shell::ContextMenuOutcome::RequestOpenLocation) {
        shell::OpenItemLocation(cfg_.items[static_cast<size_t>(pinnedIdx)]);
    } else if (outcome == shell::ContextMenuOutcome::ShellCommandExecuted) {
        const auto& it = cfg_.items[static_cast<size_t>(pinnedIdx)];
        std::error_code ec;
        if (it.isVaulted && !it.filePath.empty() && !std::filesystem::exists(it.filePath, ec)) {
            cfg_.items.erase(cfg_.items.begin() + pinnedIdx);
            RebuildUnifiedSlots();
            SyncWindowBounds();
            if (manager_) manager_->SaveLayout();
        } else if (icons_) {
            icons_->InvalidateKey(it.CacheKey());
        }
    }
    RequestRepaint();
}

void DockWindow::ShowRunningItemContextMenu(POINT screenPt, int slotIdx) {
    if (slotIdx < 0 || slotIdx >= static_cast<int>(renderSlots_.size())) return;
    const DockRenderSlot slotCopy = renderSlots_[static_cast<size_t>(slotIdx)];
    const auto& groups = runningTracker_.Groups();
    if (slotCopy.runningGroupIndex < 0 || slotCopy.runningGroupIndex >= static_cast<int>(groups.size())) {
        if (slotCopy.isPinned && slotCopy.pinnedIndex >= 0) {
            HandlePinnedShellContextMenu(screenPt, slotCopy.pinnedIndex);
        }
        return;
    }
    const shell::RunningAppGroup grpCopy = groups[static_cast<size_t>(slotCopy.runningGroupIndex)];

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    // 1. Open windows list (click any window to bring it straight to foreground / restore!)
    const size_t maxWins = std::min<size_t>(grpCopy.windows.size(), 32);
    for (size_t i = 0; i < maxWins; ++i) {
        const auto& w = grpCopy.windows[i];
        std::wstring label = w.title;
        if (label.size() > 42) {
            label = label.substr(0, 41) + L"…";
        }
        if (w.minimized) {
            label += L"  [最小化]";
        }
        const UINT flags = MF_STRING | (w.foreground ? MF_CHECKED : 0);
        AppendMenuW(hMenu, flags, kRunMenuWinBase + static_cast<UINT>(i), label.c_str());
    }
    if (maxWins > 0) {
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    }

    // 2. Launch new window / Pin or Unpin / Native Shell menu
    if (!grpCopy.exePath.empty() || !grpCopy.aumid.empty()) {
        AppendMenuW(hMenu, MF_STRING, kRunMenuNewWindow, L"新建窗口");
    }
    if (!slotCopy.isPinned) {
        AppendMenuW(hMenu, MF_STRING, kRunMenuPinToDock, L"固定到常用栏");
    } else if (slotCopy.pinnedIndex >= 0 && slotCopy.pinnedIndex < static_cast<int>(cfg_.items.size())) {
        const auto& pinned = cfg_.items[static_cast<size_t>(slotCopy.pinnedIndex)];
        if (pinned.isVaulted) {
            AppendMenuW(hMenu, MF_STRING, kRunMenuRestoreDesktop, L"放回 Windows 桌面");
        } else {
            AppendMenuW(hMenu, MF_STRING, kRunMenuUnpinDock, L"从常用栏取消固定");
        }
        AppendMenuW(hMenu, MF_STRING, kRunMenuShellMenu, L"系统文件右键菜单...");
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    const std::wstring closeLabel = (grpCopy.windows.size() > 1)
        ? (L"关闭全部 " + std::to_wstring(grpCopy.windows.size()) + L" 个窗口")
        : L"关闭窗口";
    AppendMenuW(hMenu, MF_STRING, kRunMenuCloseAll, closeLabel.c_str());

    menuOpen_ = true;
    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr);
    menuOpen_ = false;
    DestroyMenu(hMenu);

    if (cmd >= kRunMenuWinBase && cmd < kRunMenuWinBase + static_cast<UINT>(maxWins)) {
        const size_t wi = cmd - kRunMenuWinBase;
        shell::RunningAppsTracker::ActivateSpecificWindow(grpCopy.windows[wi].hwnd);
    } else if (cmd == kRunMenuNewWindow) {
        physics_.TriggerBounce(slotIdx, 260.0);
        RequestRepaint();
        shell::RunningAppsTracker::LaunchNewInstance(grpCopy);
    } else if (cmd == kRunMenuPinToDock) {
        if (auto newItem = shell::RunningAppsTracker::CreatePinnedItemForGroup(grpCopy)) {
            cfg_.items.push_back(std::move(*newItem));
            runningTracker_.ClearPinnedKeyCache();
            RebuildUnifiedSlots();
            SyncWindowBounds();
            if (manager_) manager_->SaveLayout();
            RequestRepaint();
        }
    } else if (cmd == kRunMenuUnpinDock) {
        if (slotCopy.pinnedIndex >= 0 && slotCopy.pinnedIndex < static_cast<int>(cfg_.items.size())) {
            cfg_.items.erase(cfg_.items.begin() + slotCopy.pinnedIndex);
            RebuildUnifiedSlots();
            SyncWindowBounds();
            if (manager_) manager_->SaveLayout();
            RequestRepaint();
        }
    } else if (cmd == kRunMenuRestoreDesktop) {
        if (slotCopy.pinnedIndex >= 0 && slotCopy.pinnedIndex < static_cast<int>(cfg_.items.size())) {
            if (shell::RestoreItemToDesktop(cfg_.items[static_cast<size_t>(slotCopy.pinnedIndex)])) {
                cfg_.items.erase(cfg_.items.begin() + slotCopy.pinnedIndex);
                RebuildUnifiedSlots();
                SyncWindowBounds();
                if (manager_) manager_->SaveLayout();
                RequestRepaint();
            }
        }
    } else if (cmd == kRunMenuShellMenu) {
        HandlePinnedShellContextMenu(screenPt, slotCopy.pinnedIndex);
    } else if (cmd == kRunMenuCloseAll) {
        shell::RunningAppsTracker::CloseGroupWindows(grpCopy);
        ScheduleRunningAppsRefresh();
    }
}

LRESULT CALLBACK DockWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DockWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->WndProc(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockWindow::WndProc(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_MOUSEACTIVATE:
            // Never steal keyboard focus from the user's active window when clicking a Dock icon (classic macOS feel!)
            return MA_NOACTIVATE;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            RequestRepaint();
            return 0;
        }

        case shell::WM_DESKGRID_ICON_READY:
            RequestRepaint();
            return 0;

        case WM_DOCK_PUBLIC_DROP:
            ProcessPendingPublicDesktopDrop();
            return 0;

        case WM_TIMER:
            if (wParam == kDockModalAnimTimerId) {
                const double now = util::NowSeconds();
                const double elapsed = now - lastStepTime_;
                if (elapsed >= 0.008) {
                    StepAndRender(now, std::clamp(elapsed, 0.004, 0.033));
                }
                return 0;
            }
            if (wParam == kDockAppsDebounceTimerId) {
                KillTimer(hwnd_, kDockAppsDebounceTimerId);
                appsRefreshPending_ = false;
                RefreshRunningAppsNow();
                return 0;
            }
            if (wParam == kDockTaskbarReconfirmTimerId) {
                KillTimer(hwnd_, kDockTaskbarReconfirmTimerId);
                if (EffectiveSuppressTaskbarDuplicates()) {
                    runningTracker_.SyncTaskbarSuppression(true);
                }
                return 0;
            }
            break;

        case WM_WINDOWPOSCHANGING:
            if (cfg_.displayMode != DockDisplayMode::AlwaysTop && manager_) {
                shell::EnforceDesktopZOrder(hwnd_, reinterpret_cast<WINDOWPOS*>(lParam), manager_->GetAllWindowHwnds(), false);
                return 0;
            }
            break;

        case WM_DPICHANGED:
            dpi_ = HIWORD(wParam);
            if (dpi_ < 96) dpi_ = 96;
            SyncWindowBounds();
            RequestRepaint();
            return 0;

        case WM_SETTINGCHANGE:
            if (cfg_.themeMode == 0) ApplyThemeAndBackdrop();
            return 0;

        case WM_MOUSEMOVE: {
            if (!mouseInside_) {
                mouseInside_ = true;
            }
            if (!trackingLeave_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
                TrackMouseEvent(&tme);
                trackingLeave_ = true;
            }

            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);

            if (draggingOffset_) {
                POINT spt{ px, py };
                ClientToScreen(hwnd_, &spt);
                UpdateOffsetDrag(spt);
                return 0;
            }

            // Start authentic OLE drag-out if user drags a PINNED icon >6px
            if (lbtnItemPending_ && lbtnItemIndex_ >= 0 && lbtnItemIndex_ < static_cast<int>(renderSlots_.size()) &&
                renderSlots_[static_cast<size_t>(lbtnItemIndex_)].isPinned) {
                const int pinnedIdx = renderSlots_[static_cast<size_t>(lbtnItemIndex_)].pinnedIndex;
                const double dist = std::hypot(px - lbtnDownClient_.x, py - lbtnDownClient_.y);
                if (pinnedIdx >= 0 && pinnedIdx < static_cast<int>(cfg_.items.size()) && dist > kDragSlopPx * DipScale()) {
                    const shell::GridItem itemCopy = cfg_.items[static_cast<size_t>(pinnedIdx)];
                    lbtnItemPending_ = false;
                    lbtnDown_ = false;
                    if (GetCapture() == hwnd_) ReleaseCapture();

                    menuOpen_ = true;
                    const auto dragRes = shell::BeginGridItemDragOut(hwnd_, itemCopy, pinnedIdx);
                    menuOpen_ = false;

                    if (!dragRes.handledInternally && dragRes.hr == DRAGDROP_S_DROP) {
                        std::error_code ec;
                        const bool fileAlreadyGone = !itemCopy.filePath.empty() && !std::filesystem::exists(itemCopy.filePath, ec);
                        const bool moveReported = (dragRes.finalEffect == DROPEFFECT_MOVE)
                            || (dragRes.performedEffect == DROPEFFECT_MOVE)
                            || (dragRes.logicalPerformedEffect == DROPEFFECT_MOVE);

                        bool desktopReceivedCopy = false;
                        if (dragRes.droppedOnDesktop && dragRes.finalEffect != DROPEFFECT_NONE && !itemCopy.filePath.empty()) {
                            std::wstring desktopDir = util::GetUserDesktopPath();
                            if (!desktopDir.empty()) {
                                auto fname = std::filesystem::path(itemCopy.filePath).filename();
                                desktopReceivedCopy = std::filesystem::exists(std::filesystem::path(desktopDir) / fname, ec);
                            }
                        }

                        if (itemCopy.isVaulted && (moveReported || fileAlreadyGone || desktopReceivedCopy)) {
                            if (!fileAlreadyGone && !itemCopy.filePath.empty()) {
                                auto parentDir = std::filesystem::path(itemCopy.filePath).parent_path().wstring();
                                if (util::PathsEqualCaseInsensitive(parentDir, VaultDir())) {
                                    shell::PermanentlyDeleteVaultPath(itemCopy.filePath);
                                }
                            }
                            shell::GridItem removed;
                            if (ExtractItemByRuntimeId(itemCopy.runtimeId, removed)) {
                                if (manager_) manager_->SaveLayout();
                            }
                        } else if (!itemCopy.isVaulted && (moveReported || fileAlreadyGone || (dragRes.droppedOnDesktop && dragRes.finalEffect != DROPEFFECT_NONE))) {
                            shell::GridItem removed;
                            if (ExtractItemByRuntimeId(itemCopy.runtimeId, removed)) {
                                if (manager_) manager_->SaveLayout();
                            }
                        }
                    }
                    return 0;
                }
            }

            // Compute cursor position relative to Dock capsule for silky raised-cosine wave magnification!
            const double dipX = PxToDip(px);
            const double dipY = PxToDip(py);
            const double centerX = PxToDip(static_cast<int>(swapPxW_)) * 0.5;
            const double relX = dipX - centerX;
            const double capBottom = CapsuleBottomDip(revealSpring_.position);
            const double capTop = capBottom - physics_.CapsuleHeight();
            const double capHalfW = physics_.CurrentCapsuleWidth() * 0.5;

            const bool overIconsBand = (std::abs(relX) <= capHalfW + 16.0)
                && (dipY >= capTop - 28.0) && (dipY <= capBottom + 6.0);

            if (overIconsBand) {
                physics_.SetHover(true, relX);
                const int newHover = physics_.HitTestRelCenterX(relX);
                hoveredIndex_ = newHover;
                if (newHover >= 0) {
                    lastTooltipIndex_ = newHover;
                    tooltipAlpha_.SetTarget(1.0);
                } else {
                    tooltipAlpha_.SetTarget(0.0);
                }
            } else {
                physics_.SetHover(false, 0.0);
                hoveredIndex_ = -1;
                tooltipAlpha_.SetTarget(0.0);
            }
            RequestRepaint();
            return 0;
        }

        case WM_MOUSELEAVE:
            trackingLeave_ = false;
            mouseInside_ = false;
            hoveredIndex_ = -1;
            physics_.SetHover(false, 0.0);
            tooltipAlpha_.SetTarget(0.0);
            RequestRepaint();
            return 0;

        case WM_LBUTTONDOWN: {
            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);
            const double centerX = PxToDip(static_cast<int>(swapPxW_)) * 0.5;
            const double relX = PxToDip(px) - centerX;

            lbtnDown_ = true;
            lbtnDownClient_ = { px, py };
            lbtnItemPending_ = false;
            lbtnItemIndex_ = -1;

            if (GetKeyState(VK_MENU) & 0x8000) {
                POINT spt{ px, py };
                ClientToScreen(hwnd_, &spt);
                BeginOffsetDrag(spt);
                return 0;
            }

            const int idx = physics_.HitTestRelCenterX(relX);
            if (idx >= 0 && idx < static_cast<int>(renderSlots_.size())) {
                lbtnItemPending_ = true;
                lbtnItemIndex_ = idx;
                SetCapture(hwnd_);
            } else {
                POINT spt{ px, py };
                ClientToScreen(hwnd_, &spt);
                BeginOffsetDrag(spt);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (draggingOffset_) {
                EndOffsetDrag();
            }
            if (lbtnItemPending_) {
                const int clickIdx = lbtnItemIndex_;
                lbtnItemPending_ = false;
                lbtnItemIndex_ = -1;
                if (GetCapture() == hwnd_) ReleaseCapture();

                if (clickIdx >= 0 && clickIdx < static_cast<int>(renderSlots_.size())) {
                    const auto& rs = renderSlots_[static_cast<size_t>(clickIdx)];
                    const auto& groups = runningTracker_.Groups();
                    if (rs.isRunning && rs.runningGroupIndex >= 0 && rs.runningGroupIndex < static_cast<int>(groups.size())) {
                        // Classic macOS Dock running-app click: restore / focus / cycle multi-windows / minimize active!
                        physics_.TriggerBounce(clickIdx, 175.0);
                        RequestRepaint();
                        shell::RunningAppsTracker::ActivateOrCycleGroup(
                            groups[static_cast<size_t>(rs.runningGroupIndex)],
                            runningTracker_.LastExternalForegroundHwnd());
                    } else if (rs.isPinned && rs.pinnedIndex >= 0 && rs.pinnedIndex < static_cast<int>(cfg_.items.size())) {
                        // Classic macOS single-click cold launch + full bouncy hop animation!
                        physics_.TriggerBounce(clickIdx, 310.0);
                        RequestRepaint();
                        shell::LaunchGridItem(hwnd_, cfg_.items[static_cast<size_t>(rs.pinnedIndex)]);
                    }
                }
            }
            lbtnDown_ = false;
            return 0;
        }

        case WM_RBUTTONUP: {
            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);
            const double centerX = PxToDip(static_cast<int>(swapPxW_)) * 0.5;
            const int idx = physics_.HitTestRelCenterX(PxToDip(px) - centerX);
            POINT spt{ px, py };
            ClientToScreen(hwnd_, &spt);

            if (idx >= 0 && idx < static_cast<int>(renderSlots_.size())) {
                const auto& rs = renderSlots_[static_cast<size_t>(idx)];
                if (rs.isRunning) {
                    ShowRunningItemContextMenu(spt, idx);
                } else if (rs.isPinned && rs.pinnedIndex >= 0) {
                    HandlePinnedShellContextMenu(spt, rs.pinnedIndex);
                }
            } else {
                ShowDockContextMenu(spt);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            draggingOffset_ = false;
            lbtnItemPending_ = false;
            lbtnDown_ = false;
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace deskgrid::ui
