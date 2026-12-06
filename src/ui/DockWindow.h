#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <string>
#include <vector>

#include "math/DockPhysics.h"
#include "shell/DesktopHost.h"
#include "shell/DragDrop.h"
#include "shell/IconCache.h"
#include "shell/RunningAppsTracker.h"
#include "shell/ShellItemModel.h"
#include "ui/D2DResources.h"
#include "util/JsonLite.h"

namespace deskgrid::ui {

using Microsoft::WRL::ComPtr;

class AppManager;

enum class DockDisplayMode : int {
    AutoHide = 0,     // Hidden until cursor touches Dock zone on unobstructed Desktop
    AlwaysTop = 1,    // Always floating topmost above taskbar & apps
    DesktopOnly = 2,  // Default: pinned strictly to Desktop layer above taskbar (never covers normal apps)
};

struct DockConfig {
    int configVersion = 2;
    bool enabled = true;
    bool showRunningApps = true;
    bool hideTaskbarDuplicates = true; // Default ON: suppress duplicate buttons on Windows Taskbar via ITaskbarList::DeleteTab
    DockDisplayMode displayMode = DockDisplayMode::DesktopOnly;
    shell::BackdropStyle backdrop = shell::BackdropStyle::UltraClear;
    int themeMode = 0;       // 0 = auto, 1 = dark, 2 = light
    double maxScale = 1.56;  // 1.35 soft, 1.56 classic macOS, 1.78 strong
    int xOffsetPx = 0;       // Horizontal offset relative to primary monitor center
    int yOffsetPx = 0;       // Additional upward clearance above taskbar safe ceiling (>= 0)
    std::vector<shell::GridItem> items;

    deskgrid::json::Value ToJson() const;
    static DockConfig FromJson(const deskgrid::json::Value& v);
};

class DockWindow final : public shell::IDropTargetHost {
public:
    DockWindow(AppManager* manager, D2DResources* d2d, shell::IconCache* icons, DockConfig cfg);
    ~DockWindow() override;

    bool Create();
    void Destroy();

    HWND Hwnd() const { return hwnd_; }
    const DockConfig& Config() const { return cfg_; }
    DockConfig CaptureConfig() const { return cfg_; }
    std::wstring VaultDir() const;

    bool IsEnabled() const { return cfg_.enabled; }
    void SetEnabled(bool enable);
    void SetDisplayMode(DockDisplayMode mode);
    void SetShowRunningApps(bool show);
    void SetHideTaskbarDuplicates(bool hide);
    void SetGlobalTheme(int themeMode);
    void ReattachLayer();
    void ApplyThemeAndBackdrop();
    void OnDeviceLost();
    void OnDeviceRestored();
    void OnTaskbarRecreated();
    void RestoreAllTaskbarTabs();

    // Auto-hide lightweight cursor probe (only active in AutoHide mode; 0% idle CPU in DesktopOnly mode!)
    void PollAutoHideCursor();
    void RefreshRunningAppsNow();

    // Shared VSync animation coordinator hooks
    bool IsAnimating() const;
    bool StepAndRender(double nowSec, double dtSec);
    void RequestRepaint();

    // Bidirectional transfer & safety hooks with 4x4 GridWindows
    bool ExtractItemByRuntimeId(uint64_t runtimeId, shell::GridItem& outItem);
    bool RestoreAllVaultedItemsToDesktop(int& outRestoredCount);
    int CountVaultedItems() const;

    // IDropTargetHost overrides
    void OnOleDragEnter(POINT clientPt, bool isInternal, bool isSameWindow, int incomingCount, DWORD keyState) override;
    void OnOleDragOver(POINT clientPt, bool isInternal, DWORD keyState, DWORD& outEffect) override;
    void OnOleDragLeave() override;
    bool OnOleDrop(POINT clientPt, shell::DroppedContent&& content, IDataObject* rawDataObj, DWORD keyState, DWORD& outEffect) override;

    static bool RegisterWindowClass(HINSTANCE hInst);

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(UINT msg, WPARAM wParam, LPARAM lParam);

    float DipScale() const { return static_cast<float>(dpi_) / 96.0f; }
    int DipToPx(double dip) const { return static_cast<int>(std::lround(dip * DipScale())); }
    double PxToDip(int px) const { return static_cast<double>(px) / DipScale(); }

    double CanvasWidthDip() const;
    double CanvasHeightDip() const;
    double CapsuleBottomDip(double revealProgress) const;
    int ComputeTaskbarSafeBottomPx(RECT& outMonitorRc) const;
    void SyncWindowBounds();

    bool EnsureSwapChain();
    void DiscardSwapChain();
    void ResizeSwapChainIfNeeded(UINT pxW, UINT pxH);
    bool RenderFrame();
    bool EffectiveDarkMode() const;

    void ShowDockContextMenu(POINT screenPt);
    void ShowRunningItemContextMenu(POINT screenPt, int slotIdx);
    void HandlePinnedShellContextMenu(POINT screenPt, int pinnedIdx);
    void ScheduleRunningAppsRefresh();
    void RebuildUnifiedSlots();
    bool EffectiveSuppressTaskbarDuplicates() const noexcept {
        return cfg_.enabled && cfg_.showRunningApps && cfg_.hideTaskbarDuplicates;
    }
    void ProcessPendingPublicDesktopDrop();
    void BeginOffsetDrag(POINT screenPt);
    void UpdateOffsetDrag(POINT screenPt);
    void EndOffsetDrag();
    void WakeReveal();
    void HideReveal();

    struct DockRenderSlot {
        bool isPinned = true;
        int pinnedIndex = -1;
        int runningGroupIndex = -1;
        std::wstring label;
        bool isRunning = false;
        bool isForeground = false;
        bool allMinimized = false;
        int windowCount = 0;
    };

    AppManager* manager_ = nullptr;
    D2DResources* d2d_ = nullptr;
    shell::IconCache* icons_ = nullptr;
    DockConfig cfg_;
    shell::RunningAppsTracker runningTracker_;
    std::vector<DockRenderSlot> renderSlots_;
    bool appsRefreshPending_ = false;

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    UINT swapPxW_ = 0;
    UINT swapPxH_ = 0;

    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1DeviceContext> d2dCtx_;
    ComPtr<ID2D1Bitmap1> targetBitmap_;
    ComPtr<IDCompositionTarget> dcompTarget_;
    ComPtr<IDCompositionVisual> dcompVisual_;
    ComPtr<shell::GridDropTarget> dropTarget_;

    // Physics state
    math::DockPhysicsController physics_;
    math::SpringState revealSpring_;   // 0 = hidden below taskbar, 1 = revealed floating above taskbar
    math::SpringState tooltipAlpha_;   // 0..1 smooth macOS hover name bubble fade
    math::SpringParams revealParams_{ 25.0, 0.94, 0.004, 0.04 };
    math::SpringParams tooltipParams_{ 22.0, 1.00, 0.01, 0.05 };

    bool wantRevealed_ = false;
    double leftHotzoneSince_ = 0.0;
    bool menuOpen_ = false;
    bool needsRepaint_ = true;

    // Hover & click state
    bool mouseInside_ = false;
    bool trackingLeave_ = false;
    int hoveredIndex_ = -1;
    int lastTooltipIndex_ = -1;

    bool lbtnDown_ = false;
    bool lbtnItemPending_ = false;
    int lbtnItemIndex_ = -1;
    POINT lbtnDownClient_{};

    bool draggingOffset_ = false;
    POINT offsetDragStartScreen_{};
    int offsetDragStartX_ = 0;
    int offsetDragStartY_ = 0;

    // OLE drag-over state
    bool oleDragHovering_ = false;
    bool oleDragIsSameWindow_ = false;
    int oleDragInsertIdx_ = -1;
    double lastStepTime_ = 0.0;

    std::vector<std::wstring> pendingPublicDesktopPaths_;
    int pendingPublicInsertIdx_ = -1;
};

} // namespace deskgrid::ui
