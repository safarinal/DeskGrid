#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <string>
#include <vector>

#include "math/ScrollPhysics.h"
#include "shell/DesktopHost.h"
#include "shell/DragDrop.h"
#include "shell/IconCache.h"
#include "shell/ShellItemModel.h"
#include "ui/D2DResources.h"
#include "util/JsonLite.h"

namespace deskgrid::ui {

using Microsoft::WRL::ComPtr;

class AppManager;

struct WindowConfig {
    std::string id;
    std::wstring title = L"桌面分组";
    int x = 120;
    int y = 120;
    bool visible = true;
    bool alwaysOnTop = false;
    bool rowSnap = true;
    bool autoFold = true;        // Default ON: rest as 1x1 mosaic tile, blossom smoothly to 4x4 on hover!
    bool showWindowName = false; // Default OFF: zero extra text outside icons
    shell::BackdropStyle backdrop = shell::BackdropStyle::UltraClear;
    int themeMode = 0; // 0 = follow system, 1 = dark, 2 = light
    std::vector<shell::GridItem> items;

    deskgrid::json::Value ToJson() const;
    static WindowConfig FromJson(const deskgrid::json::Value& v);
};

class GridWindow final : public shell::IDropTargetHost {
public:
    static constexpr int kCols = 4;
    static constexpr int kBaseRows = 4;

    GridWindow(AppManager* manager, D2DResources* d2d, shell::IconCache* icons, WindowConfig cfg);
    ~GridWindow() override;

    bool Create();
    void Destroy();

    HWND Hwnd() const { return hwnd_; }
    const std::string& Id() const { return cfg_.id; }
    const std::wstring& Title() const { return cfg_.title; }
    std::wstring VaultDir() const;
    const WindowConfig& Config() const { return cfg_; }
    WindowConfig CaptureConfig() const;

    bool IsVisible() const { return hwnd_ && IsWindowVisible(hwnd_); }
    bool IsAutoFoldExpanded() const { return cfg_.autoFold && (foldSpring_.target > 0.5 || foldSpring_.position > 0.20); }
    void ForceCollapseNow();
    void TryHoverExpandFromCursor();
    void SetVisible(bool show);
    void ReattachToDesktop();
    void ApplyThemeAndBackdrop();
    void SetGlobalTheme(int themeMode);
    void OnDeviceLost();
    void OnDeviceRestored();

    // Animation & rendering loop hooks (called by main VSync coordinator)
    bool IsAnimating() const;
    bool StepAndRender(double nowSec, double dtSec);
    void RequestRepaint();

    // Cross-window transfer support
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

    // DPI & layout metrics (all DIPs converted cleanly to physical px)
    float DipScale() const { return static_cast<float>(dpi_) / 96.0f; }
    int DipToPx(double dip) const { return static_cast<int>(std::lround(dip * DipScale())); }
    double PxToDip(int px) const { return static_cast<double>(px) / DipScale(); }

    // Zero outer margin around the 4x4 window; crisp 10 DIP breathing gap strictly BETWEEN adjacent icons.
    static constexpr double kTileW = 78.0;
    static constexpr double kTileH = 82.0;
    static constexpr double kGapX = 10.0;
    static constexpr double kGapY = 10.0;
    static constexpr double kColStride = kTileW + kGapX; // 88.0 DIP
    static constexpr double kRowStride = kTileH + kGapY; // 92.0 DIP

    double CollapsedWidthDip() const { return kTileW; }                                // 78.0 DIP (1x1)
    double CollapsedHeightDip() const { return kTileH; }                               // 82.0 DIP (1x1)
    double BaseWidthDip() const { return kCols * kTileW + (kCols - 1) * kGapX; }       // 342.0 DIP (4x4)
    double BaseGridHeightDip() const { return kBaseRows * kTileH + (kBaseRows - 1) * kGapY; } // 358.0 DIP (4x4)
    double BaseHeightDip() const { return BaseGridHeightDip(); }                       // 0px outer top/bottom margin!
    double FoldProgress() const { return cfg_.autoFold ? std::clamp(foldSpring_.position, 0.0, 1.0) : 1.0; }
    double CurrentWidthDip() const { return CollapsedWidthDip() + FoldProgress() * (BaseWidthDip() - CollapsedWidthDip()); }
    double CurrentGridHeightDip() const { return BaseGridHeightDip() + std::max(0.0, expandSpring_.position); }
    double CurrentHeightDip() const { return CollapsedHeightDip() + FoldProgress() * (BaseHeightDip() - CollapsedHeightDip()) + std::max(0.0, expandSpring_.position); }
    int TotalRows(bool includeDragExtraSlot = false) const;
    double ContentHeightDip(bool includeDragExtraSlot = false) const;
    void SyncScrollGeometry();

    // Hit testing (client DIP coordinates)
    int HitTestItem(double dipX, double dipY) const;
    int HitTestInsertionSlot(double dipX, double dipY) const;
    bool IsInScrollbar(double dipX, double dipY) const;
    D2D1_RECT_F GetCellRectDip(int index, double scrollY) const;
    D2D1_RECT_F GetScrollbarThumbRectDip() const;

    // GPU swap chain & drawing
    bool EnsureSwapChain();
    void DiscardSwapChain();
    void ResizeSwapChainIfNeeded(UINT pxW, UINT pxH);
    bool RenderFrame();
    bool EffectiveDarkMode() const;

    // Interactions
    void ShowWindowContextMenu(POINT screenPt);
    void BeginWindowMoveDrag(POINT screenPt);
    void UpdateWindowMoveDrag(POINT screenPt);
    void EndWindowMoveDrag();

    void BeginInlineRename(bool renameWindowTitle, int itemIndex);
    void CommitInlineRename(bool apply);

    void UpdateDynamicExpansionTarget(bool wantExpand);
    void ApplyWindowBoundsFromSprings();
    void SetFoldTarget(bool expand);
    void ScheduleFoldCollapseIfIdle();
    bool CanAutoCollapseNow() const;

    AppManager* manager_ = nullptr;
    D2DResources* d2d_ = nullptr;
    shell::IconCache* icons_ = nullptr;
    WindowConfig cfg_;

    HWND hwnd_ = nullptr;
    HWND renameEdit_ = nullptr;
    bool renamingWindowTitle_ = false;
    int renamingItemIndex_ = -1;
    WNDPROC prevEditProc_ = nullptr;
    HFONT editFont_ = nullptr;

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
    math::ScrollController scroll_;
    math::SpringState foldSpring_;     // 0 = collapsed 1x1 mosaic tile, 1 = expanded 4x4 grid!
    math::SpringState expandSpring_;   // Extra window height in DIP (0 -> kRowStride during 17th+ drag-over)
    math::SpringState hoverChrome_;    // 0..1 smooth hover fade for border/scrollbar
    math::SpringParams foldParams_{ 24.0, 0.90, 0.003, 0.02 };
    math::SpringParams expandParams_{ 26.0, 0.92, 0.25, 4.0 };
    math::SpringParams chromeParams_{ 18.0, 1.00, 0.005, 0.05 };

    int anchorX_ = 120;
    int anchorY_ = 120;
    bool expansionActive_ = false;
    bool contextMenuOpen_ = false;
    bool fastMovingVisual_ = false;
    bool needsRepaint_ = true;

    // Pointer / Gesture state machine (Pure PC ergonomic mode)
    bool mouseInside_ = false;
    bool trackingMouseLeave_ = false;
    int hoveredIndex_ = -1;
    int selectedIndex_ = -1;

    // Left button state: click/double-click/drag-icon, or scroll when dragging empty space / scrollbar, or move window in header
    bool lbtnDown_ = false;
    bool lbtnMovingWindow_ = false;
    bool lbtnScrollingBlank_ = false;
    bool lbtnDraggingScrollbar_ = false;
    bool lbtnItemDragPending_ = false;
    int lbtnItemIndex_ = -1;
    POINT lbtnDownClient_{};
    POINT moveDragStartScreen_{};
    POINT moveWindowStartPos_{};
    double scrollbarDragStartY_ = 0.0;
    double scrollbarDragStartScroll_ = 0.0;

    // Right button state: move > 6px => smooth physics scroll; <= 6px => native Shell IContextMenu / Window Menu
    bool rbtnDown_ = false;
    bool rbtnScrolling_ = false;
    POINT rbtnDownClient_{};
    int rbtnDownItemIndex_ = -1;

    // OLE Drag-over visual state
    bool oleDragHovering_ = false;
    bool oleDragIsInternal_ = false;
    bool oleDragIsSameWindow_ = false;
    int oleDragInsertSlot_ = -1;
    int oleDragDirectTargetItem_ = -1; // When holding Alt over an existing item/Recycle Bin
    double lastStepTime_ = 0.0;
    double lastAutoScrollTime_ = 0.0;
    POINT oleLastClientPt_{};

    // Deferred Public Desktop UAC batch move (avoids freezing Explorer's drag image during UAC prompt!)
    std::vector<std::wstring> pendingPublicDesktopPaths_;
    int pendingPublicInsertIdx_ = -1;
    void ProcessPendingPublicDesktopDrop();

    static LRESULT CALLBACK InlineEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
};

} // namespace deskgrid::ui
