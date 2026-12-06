#include "ui/GridWindow.h"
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

constexpr wchar_t kGridWindowClass[] = L"DeskGrid_4x4_WindowClass";
constexpr double kDragSlopPx = 6.0;
constexpr int kSnapThresholdPx = 12;
constexpr UINT_PTR kModalAnimTimerId = 4101;
constexpr UINT_PTR kFoldGraceTimerId = 4102;
constexpr UINT WM_DESKGRID_PUBLIC_DROP = WM_APP + 155;

// Window context menu IDs
constexpr UINT kMenuNewWindow = 2001;
constexpr UINT kMenuRenameWindow = 2002;
constexpr UINT kMenuToggleShowName = 2005;
constexpr UINT kMenuToggleAutoFold = 2006;
constexpr UINT kMenuToggleRowSnap = 2003;
constexpr UINT kMenuToggleTopMost = 2004;
constexpr UINT kMenuBackdropUltraClear = 2010;
constexpr UINT kMenuBackdropPureInvisible = 2011;
constexpr UINT kMenuBackdropLightMist = 2012;
constexpr UINT kMenuBackdropFrosted = 2013;
constexpr UINT kMenuThemeAuto = 2020;
constexpr UINT kMenuThemeDark = 2021;
constexpr UINT kMenuThemeLight = 2022;
constexpr UINT kMenuRestoreVault = 2030;
constexpr UINT kMenuCloseWindow = 2040;

} // namespace

deskgrid::json::Value WindowConfig::ToJson() const {
    deskgrid::json::Object obj;
    obj["id"] = id;
    obj["title"] = util::WideToUtf8(title);
    obj["x"] = x;
    obj["y"] = y;
    obj["visible"] = visible;
    obj["alwaysOnTop"] = alwaysOnTop;
    obj["rowSnap"] = rowSnap;
    obj["autoFold"] = autoFold;
    obj["showWindowName"] = showWindowName;
    obj["backdrop"] = static_cast<int>(backdrop);
    obj["themeMode"] = themeMode;

    deskgrid::json::Array arr;
    arr.reserve(items.size());
    for (const auto& it : items) {
        arr.push_back(it.ToJson());
    }
    obj["items"] = std::move(arr);
    return deskgrid::json::Value(std::move(obj));
}

WindowConfig WindowConfig::FromJson(const deskgrid::json::Value& v) {
    WindowConfig cfg;
    if (!v.IsObject()) return cfg;
    if (auto* p = v.Find("id")) cfg.id = p->AsString();
    if (auto* p = v.Find("title")) cfg.title = util::Utf8ToWide(p->AsString());
    if (auto* p = v.Find("x")) cfg.x = p->AsInt(120);
    if (auto* p = v.Find("y")) cfg.y = p->AsInt(120);
    if (auto* p = v.Find("visible")) cfg.visible = p->AsBool(true);
    if (auto* p = v.Find("alwaysOnTop")) cfg.alwaysOnTop = p->AsBool(false);
    if (auto* p = v.Find("rowSnap")) cfg.rowSnap = p->AsBool(true);
    if (auto* p = v.Find("autoFold")) cfg.autoFold = p->AsBool(true);
    if (auto* p = v.Find("showWindowName")) cfg.showWindowName = p->AsBool(false);
    if (auto* p = v.Find("backdrop")) {
        int b = std::clamp(p->AsInt(0), 0, 3);
        cfg.backdrop = static_cast<shell::BackdropStyle>(b);
    }
    if (auto* p = v.Find("themeMode")) cfg.themeMode = std::clamp(p->AsInt(0), 0, 2);
    if (auto* p = v.Find("items"); p && p->IsArray()) {
        for (const auto& iv : p->AsArray()) {
            if (auto item = shell::GridItem::FromJson(iv)) {
                cfg.items.push_back(std::move(*item));
            }
        }
    }
    return cfg;
}

bool GridWindow::RegisterWindowClass(HINSTANCE hInst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &GridWindow::StaticWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kGridWindowClass;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

GridWindow::GridWindow(AppManager* manager, D2DResources* d2d, shell::IconCache* icons, WindowConfig cfg)
    : manager_(manager), d2d_(d2d), icons_(icons), cfg_(std::move(cfg))
{
    scroll_.enableRowSnap = cfg_.rowSnap;
    anchorX_ = cfg_.x;
    anchorY_ = cfg_.y;
    foldSpring_.SnapTo(cfg_.autoFold ? 0.0 : 1.0);
    expandSpring_.SnapTo(0.0);
    hoverChrome_.SnapTo(0.0);
}

GridWindow::~GridWindow() {
    Destroy();
}

std::wstring GridWindow::VaultDir() const {
    return manager_ ? manager_->GetVaultDirForWindow(cfg_.id) : L"";
}

bool GridWindow::Create() {
    POINT pt{ cfg_.x, cfg_.y };
    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    // Query DPI dynamically
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE shcore = LoadLibraryW(L"Shcore.dll")) {
        auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
        if (fn && SUCCEEDED(fn(hMon, 0, &dpiX, &dpiY)) && dpiX >= 96) {
            dpi_ = dpiX;
        }
        FreeLibrary(shcore);
    }

    const int initW = DipToPx(CurrentWidthDip());
    const int initH = DipToPx(CurrentHeightDip());

    // Keep resting 1x1 anchor cleanly inside monitor work area
    RECT wa = util::GetWorkAreaForPoint(pt);
    cfg_.x = std::clamp(cfg_.x, static_cast<int>(wa.left), std::max(static_cast<int>(wa.left), static_cast<int>(wa.right) - initW));
    cfg_.y = std::clamp(cfg_.y, static_cast<int>(wa.top), std::max(static_cast<int>(wa.top), static_cast<int>(wa.bottom) - initH));
    anchorX_ = cfg_.x;
    anchorY_ = cfg_.y;

    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW;
    const DWORD style = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;

    hwnd_ = CreateWindowExW(
        exStyle,
        kGridWindowClass,
        cfg_.title.c_str(),
        style,
        anchorX_,
        anchorY_,
        initW,
        initH,
        nullptr,
        nullptr,
        GetModuleHandleW(nullptr),
        this);

    if (!hwnd_) {
        return false;
    }

    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ < 96) dpi_ = 96;

    ApplyThemeAndBackdrop();
    ReattachToDesktop();

    dropTarget_.Attach(new shell::GridDropTarget(hwnd_, this));
    RegisterDragDrop(hwnd_, dropTarget_.Get());

    SyncScrollGeometry();
    EnsureSwapChain();
    ApplyWindowBoundsFromSprings();
    RenderFrame();

    if (cfg_.visible) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ReattachToDesktop();
    }
    return true;
}

void GridWindow::Destroy() {
    CommitInlineRename(false);
    if (editFont_) {
        DeleteObject(editFont_);
        editFont_ = nullptr;
    }
    if (hwnd_) {
        KillTimer(hwnd_, kModalAnimTimerId);
        KillTimer(hwnd_, kFoldGraceTimerId);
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

WindowConfig GridWindow::CaptureConfig() const {
    WindowConfig out = cfg_;
    out.x = anchorX_;
    out.y = anchorY_;
    if (hwnd_ && IsWindow(hwnd_)) {
        out.visible = IsWindowVisible(hwnd_) != FALSE;
    }
    return out;
}

void GridWindow::SetVisible(bool show) {
    cfg_.visible = show;
    if (!hwnd_) return;
    if (show) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ReattachToDesktop();
        RequestRepaint();
    } else {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void GridWindow::ReattachToDesktop() {
    if (!hwnd_) return;
    shell::AttachWindowToDesktop(hwnd_, cfg_.alwaysOnTop);
}

bool GridWindow::EffectiveDarkMode() const {
    if (cfg_.themeMode == 1) return true;
    if (cfg_.themeMode == 2) return false;
    return util::IsSystemDarkMode();
}

void GridWindow::ApplyThemeAndBackdrop() {
    if (!hwnd_) return;
    shell::ApplyWindowVisualStyle(hwnd_, cfg_.backdrop, EffectiveDarkMode(), fastMovingVisual_);
    RequestRepaint();
}

void GridWindow::SetGlobalTheme(int themeMode) {
    cfg_.themeMode = std::clamp(themeMode, 0, 2);
    ApplyThemeAndBackdrop();
}

void GridWindow::OnDeviceLost() {
    DiscardSwapChain();
}

void GridWindow::OnDeviceRestored() {
    EnsureSwapChain();
    RequestRepaint();
}

int GridWindow::TotalRows(bool includeDragExtraSlot) const {
    int count = static_cast<int>(cfg_.items.size());
    if (includeDragExtraSlot) {
        count += 1;
    }
    int rows = (count + kCols - 1) / kCols;
    return std::max(kBaseRows, rows);
}

double GridWindow::ContentHeightDip(bool includeDragExtraSlot) const {
    const int rows = TotalRows(includeDragExtraSlot);
    return rows * kTileH + std::max(0, rows - 1) * kGapY;
}

void GridWindow::SyncScrollGeometry() {
    const bool showExtraSlot = oleDragHovering_ && !oleDragIsSameWindow_ && expansionActive_;
    scroll_.SetGeometry(CurrentGridHeightDip(), ContentHeightDip(showExtraSlot), kRowStride);
}

bool GridWindow::IsAnimating() const {
    return scroll_.IsAnimating()
        || foldSpring_.active
        || expandSpring_.active
        || hoverChrome_.active
        || oleDragHovering_
        || needsRepaint_;
}

void GridWindow::RequestRepaint() {
    needsRepaint_ = true;
}

bool GridWindow::CanAutoCollapseNow() const {
    if (!cfg_.autoFold) return false;
    if (mouseInside_ || oleDragHovering_ || contextMenuOpen_ || renameEdit_ != nullptr) return false;
    if (lbtnDown_ || rbtnDown_ || lbtnMovingWindow_ || lbtnDraggingScrollbar_ || rbtnScrolling_ || lbtnItemDragPending_) return false;
    return true;
}

void GridWindow::SetFoldTarget(bool expand) {
    if (hwnd_) KillTimer(hwnd_, kFoldGraceTimerId);
    if (!cfg_.autoFold) {
        foldSpring_.SetTarget(1.0);
        RequestRepaint();
        return;
    }
    if (expand) {
        if (manager_) {
            manager_->NotifyGridExpanding(this, oleDragHovering_);
        }
        foldSpring_.SetTarget(1.0);
        // Always ensure TME_LEAVE is armed whenever expanding via click, hover, or handoff,
        // so the window can NEVER get stuck open if the cursor leaves or isn't inside!
        if (hwnd_ && !oleDragHovering_ && !trackingMouseLeave_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingMouseLeave_ = true;
        }
    } else {
        foldSpring_.SetTarget(0.0);
        // Smoothly return scroll to top when folding back into the 1x1 cover mosaic
        if (scroll_.Position() > 0.5 || scroll_.Target() > 0.5) {
            scroll_.ScrollTo(0.0, true);
        }
    }
    RequestRepaint();
}

void GridWindow::ForceCollapseNow() {
    if (!cfg_.autoFold) return;
    if (hwnd_) KillTimer(hwnd_, kFoldGraceTimerId);
    mouseInside_ = false;
    hoveredIndex_ = -1;
    hoverChrome_.SetTarget(0.0);
    foldSpring_.SetTarget(0.0);
    if (scroll_.Position() > 0.5 || scroll_.Target() > 0.5) {
        scroll_.ScrollTo(0.0, true);
    }
    RequestRepaint();
}

void GridWindow::TryHoverExpandFromCursor() {
    if (!hwnd_ || !cfg_.autoFold || !IsVisible()) return;
    if (manager_ && !manager_->CanHoverExpandGrid(this)) return;
    mouseInside_ = true;
    hoverChrome_.SetTarget(1.0);
    SetFoldTarget(true);
}

void GridWindow::ScheduleFoldCollapseIfIdle() {
    if (!hwnd_ || !cfg_.autoFold) return;
    if (CanAutoCollapseNow()) {
        SetTimer(hwnd_, kFoldGraceTimerId, 220, nullptr);
    }
}

bool GridWindow::StepAndRender(double nowSec, double dtSec) {
    lastStepTime_ = nowSec;
    if (!hwnd_ || !IsWindowVisible(hwnd_)) {
        needsRepaint_ = false;
        return false;
    }

    bool dirty = needsRepaint_;

    // Auto-scroll smoothly when dragging an item near the top or bottom edge of the grid
    if (oleDragHovering_ && scroll_.MaxScroll() > 1.0 && FoldProgress() > 0.75) {
        const double dipY = PxToDip(oleLastClientPt_.y);
        const double gridTop = 0.0;
        const double gridBottom = CurrentGridHeightDip();
        constexpr double kEdgeZone = 34.0;
        double delta = 0.0;
        if (dipY >= gridTop && dipY < gridTop + kEdgeZone) {
            delta = -260.0 * dtSec;
        } else if (dipY <= gridBottom && dipY > gridBottom - kEdgeZone) {
            delta = 260.0 * dtSec;
        }
        if (delta != 0.0) {
            scroll_.ScrollTo(scroll_.Target() + delta, true);
            oleDragInsertSlot_ = HitTestInsertionSlot(PxToDip(oleLastClientPt_.x), dipY);
            dirty = true;
        }
        lastAutoScrollTime_ = nowSec;
    }

    const bool wasResizing = foldSpring_.active || expandSpring_.active;
    const bool wasAboveCollapseGate = (foldSpring_.position > 0.20);

    if (foldSpring_.Step(dtSec, foldParams_)) {
        dirty = true;
    }
    if (expandSpring_.Step(dtSec, expandParams_)) {
        dirty = true;
    }
    if (wasResizing || foldSpring_.active || expandSpring_.active) {
        ApplyWindowBoundsFromSprings();
        SyncScrollGeometry();
        dirty = true;
    }
    // Notify manager once this window has folded past the 0.20 gate so an intentionally hovered sibling can smoothly open
    if (wasAboveCollapseGate && foldSpring_.target < 0.5 && foldSpring_.position <= 0.20 && manager_) {
        manager_->NotifyGridCollapsed(this);
    }

    const bool nowFastMoving = foldSpring_.active || expandSpring_.active || lbtnMovingWindow_;
    if (nowFastMoving != fastMovingVisual_) {
        fastMovingVisual_ = nowFastMoving;
        shell::ApplyWindowVisualStyle(hwnd_, cfg_.backdrop, EffectiveDarkMode(), fastMovingVisual_);
        dirty = true;
    }

    if (scroll_.Step(dtSec)) {
        dirty = true;
    }
    if (hoverChrome_.Step(dtSec, chromeParams_)) {
        dirty = true;
    }

    if (dirty) {
        needsRepaint_ = false;
        RenderFrame();
    }

    return IsAnimating();
}

void GridWindow::ApplyWindowBoundsFromSprings() {
    if (!hwnd_) return;
    RECT wa = util::GetWorkAreaForWindow(hwnd_);

    const auto rect = math::ComputeFoldWindowRect(
        FoldProgress(),
        static_cast<double>(anchorX_),
        static_cast<double>(anchorY_),
        static_cast<double>(DipToPx(CollapsedWidthDip())),
        static_cast<double>(DipToPx(CollapsedHeightDip())),
        static_cast<double>(DipToPx(BaseWidthDip())),
        static_cast<double>(DipToPx(BaseHeightDip())),
        static_cast<double>(DipToPx(std::max(0.0, expandSpring_.position))),
        static_cast<double>(wa.left),
        static_cast<double>(wa.top),
        static_cast<double>(wa.right),
        static_cast<double>(wa.bottom));

    const int targetX = static_cast<int>(std::lround(rect.left));
    const int targetY = static_cast<int>(std::lround(rect.top));
    const int targetW = std::max(1, static_cast<int>(std::lround(rect.width)));
    const int targetH = std::max(1, static_cast<int>(std::lround(rect.height)));

    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    if (rc.left != targetX || rc.top != targetY || (rc.right - rc.left) != targetW || (rc.bottom - rc.top) != targetH) {
        // NOTE: DirectComposition SwapChain is pre-allocated at max (4x5) size so SetWindowPos NEVER triggers ResizeBuffers!
        SetWindowPos(hwnd_, nullptr, targetX, targetY, targetW, targetH, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void GridWindow::UpdateDynamicExpansionTarget(bool wantExpand) {
    if (!hwnd_) return;

    if (wantExpand) {
        const bool needsRow = math::NeedsNewRowForIncomingItem(static_cast<int>(cfg_.items.size()), kCols, kBaseRows);
        if (needsRow) {
            expansionActive_ = true;
            expandSpring_.SetTarget(kRowStride);
            SyncScrollGeometry();
            scroll_.ScrollTo(scroll_.MaxScroll(), true);
        } else {
            SyncScrollGeometry();
            if (scroll_.MaxScroll() > 1.0 && scroll_.Position() < scroll_.MaxScroll() - 4.0) {
                scroll_.ScrollTo(scroll_.MaxScroll(), true);
            }
        }
    } else {
        if (expansionActive_) {
            expansionActive_ = false;
            expandSpring_.SetTarget(0.0);
        }
        SyncScrollGeometry();
    }
    RequestRepaint();
}

bool GridWindow::EnsureSwapChain() {
    if (!hwnd_ || !d2d_ || !d2d_->IsValid()) return false;
    if (swapChain_ && d2dCtx_ && targetBitmap_) return true;

    // Pre-allocate Composition SwapChain at full 4x5 ceiling size so 1x1 <-> 4x4 <-> 4x5 spring animations
    // run at locked 144Hz with ZERO ResizeBuffers GPU stalls!
    const UINT pxW = static_cast<UINT>(std::max(1, DipToPx(BaseWidthDip())));
    const UINT pxH = static_cast<UINT>(std::max(1, DipToPx(BaseHeightDip() + kRowStride)));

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
        d2d_->D3DDevice(),
        &desc,
        nullptr,
        swapChain_.ReleaseAndGetAddressOf());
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
        static_cast<float>(dpi_),
        static_cast<float>(dpi_));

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

void GridWindow::DiscardSwapChain() {
    if (d2dCtx_) d2dCtx_->SetTarget(nullptr);
    targetBitmap_.Reset();
    d2dCtx_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    swapChain_.Reset();
    swapPxW_ = 0;
    swapPxH_ = 0;
}

void GridWindow::ResizeSwapChainIfNeeded(UINT pxW, UINT pxH) {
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
            static_cast<float>(dpi_),
            static_cast<float>(dpi_));
        if (SUCCEEDED(d2dCtx_->CreateBitmapFromDxgiSurface(backBuffer.Get(), &bmpProps, targetBitmap_.ReleaseAndGetAddressOf()))) {
            d2dCtx_->SetTarget(targetBitmap_.Get());
            d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            swapPxW_ = pxW;
            swapPxH_ = pxH;
        }
    }
}

D2D1_RECT_F GridWindow::GetCellRectDip(int index, double scrollY) const {
    const int row = index / kCols;
    const int col = index % kCols;
    // Strictly 0 outer margin; 10 DIP breathing gap strictly BETWEEN adjacent icons!
    const float x = static_cast<float>(col * kColStride);
    const float y = static_cast<float>(row * kRowStride - scrollY);
    return D2D1::RectF(x, y, x + static_cast<float>(kTileW), y + static_cast<float>(kTileH));
}

D2D1_RECT_F GridWindow::GetScrollbarThumbRectDip() const {
    const double viewH = CurrentGridHeightDip();
    const double contentH = ContentHeightDip(oleDragHovering_ && !oleDragIsSameWindow_ && expansionActive_);
    if (contentH <= viewH + 1.0) {
        return D2D1::RectF(0, 0, 0, 0);
    }
    const double trackTop = 4.0;
    const double trackH = viewH - 8.0;
    const double thumbH = std::max(28.0, trackH * (viewH / contentH));
    const double maxS = std::max(1.0, contentH - viewH);
    const double ratio = std::clamp(scroll_.Position() / maxS, 0.0, 1.0);
    const double thumbTop = trackTop + ratio * (trackH - thumbH);
    const float right = static_cast<float>(BaseWidthDip() - 1.5);
    return D2D1::RectF(right - 3.0f, static_cast<float>(thumbTop), right, static_cast<float>(thumbTop + thumbH));
}

bool GridWindow::RenderFrame() {
    if (!EnsureSwapChain()) return false;

    if (icons_) {
        icons_->ProcessReadyUploads(d2d_->SharedUploadContext());
    }

    const bool dark = EffectiveDarkMode();
    const double foldP = FoldProgress();
    const float W = static_cast<float>(CurrentWidthDip());
    const float H = static_cast<float>(CurrentHeightDip());
    const float gridTop = 0.0f;
    const float gridBottom = H;
    const float chromeAlpha = static_cast<float>(std::clamp(hoverChrome_.position, 0.0, 1.0));
    const float expandedUiAlpha = static_cast<float>(math::SmoothStep(0.65, 1.0, foldP));

    // Snap scroll offset to integer device pixel only when settled so text is razor sharp
    double renderScrollY = scroll_.Position();
    if (!scroll_.IsAnimating() && !scroll_.IsDragging()) {
        renderScrollY = std::round(renderScrollY * DipScale()) / DipScale();
    }

    d2dCtx_->BeginDraw();
    d2dCtx_->SetTransform(D2D1::Matrix3x2F::Identity());
    d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));

    // 1. Ultra-transparent glass card surface (gently rounded 1x1 mosaic folder -> 4x4 grid!)
    ComPtr<ID2D1SolidColorBrush> brush;
    D2D1_COLOR_F bgTint;
    const bool isUltraTransparent = (cfg_.backdrop == shell::BackdropStyle::UltraClear || cfg_.backdrop == shell::BackdropStyle::PureInvisible);

    if (cfg_.backdrop == shell::BackdropStyle::PureInvisible) {
        const float a = 0.012f + 0.07f * chromeAlpha + (oleDragHovering_ ? 0.08f : 0.0f);
        bgTint = dark ? D2D1::ColorF(0.05f, 0.06f, 0.08f, a) : D2D1::ColorF(0.98f, 0.98f, 1.0f, a);
    } else if (cfg_.backdrop == shell::BackdropStyle::UltraClear) {
        // Slightly more perceptible glass tile at 1x1 rest (~15%) so you can spot the collapsed stack on wallpaper!
        const float foldBoost = static_cast<float>((1.0 - foldP) * 0.05);
        const float a = (dark ? 0.11f : 0.14f) + foldBoost + 0.05f * chromeAlpha + (oleDragHovering_ ? 0.06f : 0.0f);
        bgTint = dark ? D2D1::ColorF(0.06f, 0.07f, 0.09f, a) : D2D1::ColorF(0.96f, 0.97f, 0.99f, a);
    } else if (cfg_.backdrop == shell::BackdropStyle::LightMist) {
        bgTint = dark ? D2D1::ColorF(0.09f, 0.10f, 0.12f, 0.22f + 0.05f * chromeAlpha)
                      : D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.26f + 0.05f * chromeAlpha);
    } else {
        bgTint = dark ? D2D1::ColorF(0.10f, 0.11f, 0.13f, 0.42f) : D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.48f);
    }

    const float radius = static_cast<float>(14.0 - 4.0 * foldP); // 14px sleek folder corner at 1x1 -> 10px at 4x4
    D2D1_ROUNDED_RECT cardRect = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), radius, radius);
    d2dCtx_->CreateSolidColorBrush(bgTint, &brush);
    d2dCtx_->FillRoundedRectangle(cardRect, brush.Get());

    // Ultra-subtle rim border (crisp glass edge on 1x1 tile; glows gently during drag-over)
    const float borderAlpha = oleDragHovering_
        ? 0.85f
        : (cfg_.backdrop == shell::BackdropStyle::PureInvisible
            ? 0.16f * chromeAlpha + static_cast<float>((1.0 - foldP) * 0.10)
            : (0.14f + 0.10f * chromeAlpha));
    if (borderAlpha > 0.01f) {
        D2D1_COLOR_F borderCol = oleDragHovering_
            ? D2D1::ColorF(0.36f, 0.74f, 1.0f, borderAlpha)
            : (dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, borderAlpha) : D2D1::ColorF(0.0f, 0.0f, 0.0f, borderAlpha));
        brush->SetColor(borderCol);
        d2dCtx_->DrawRoundedRectangle(cardRect, brush.Get(), oleDragHovering_ ? 1.5f : 1.0f);
    }

    // Native-desktop-grade label contrast over ultra-transparent wallpaper backgrounds
    const bool useDesktopShadowText = dark || isUltraTransparent;
    const D2D1_COLOR_F textColor = useDesktopShadowText
        ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f)
        : D2D1::ColorF(0.10f, 0.11f, 0.14f, 0.95f);

    // 2. Clipped 0-Margin Scrollable Icon Viewport (live morphing bounds [0,0,W,H])
    d2dCtx_->PushAxisAlignedClip(D2D1::RectF(0.0f, gridTop, W, gridBottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    // When empty: zero cluttered text — only a crisp minimalist '+' crosshair
    if (cfg_.items.empty() && !oleDragHovering_) {
        const float cx = W * 0.5f;
        const float cy = H * 0.5f;
        const float arm = static_cast<float>(9.0 + 3.0 * foldP);
        brush->SetColor(useDesktopShadowText ? D2D1::ColorF(1, 1, 1, 0.28f + 0.18f * chromeAlpha)
                                             : D2D1::ColorF(0, 0, 0, 0.22f + 0.15f * chromeAlpha));
        d2dCtx_->DrawLine(D2D1::Point2F(cx - arm, cy), D2D1::Point2F(cx + arm, cy), brush.Get(), 1.5f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx, cy - arm), D2D1::Point2F(cx, cy + arm), brush.Get(), 1.5f);
    }

    const int iconPx = std::clamp(DipToPx(44.0), 48, 96);
    const int itemCount = static_cast<int>(cfg_.items.size());

    for (int i = 0; i < itemCount; ++i) {
        // When folded at 1x1, only the 4 cover icons (indices 0..3) are needed; skip rest for max performance!
        if (foldP < 0.02 && i >= 4) {
            continue;
        }

        D2D1_RECT_F cell = GetCellRectDip(i, renderScrollY);
        if (foldP > 0.5 && (cell.bottom < gridTop - 16.0f || cell.top > gridBottom + 16.0f)) {
            continue; // Virtualized culling when expanded!
        }

        const float fullIconSize = 42.0f;
        const float fullIx = (cell.left + cell.right - fullIconSize) * 0.5f;
        const float fullIy = cell.top + 6.0f;

        const auto morph = math::ComputeFoldIconMorph(
            i, itemCount, foldP,
            CollapsedWidthDip(), CollapsedHeightDip(),
            fullIx, fullIy, fullIconSize);

        if (morph.iconAlpha <= 0.01) {
            continue;
        }

        // Tile selection / hover highlight fades cleanly with expanded UI alpha
        if (expandedUiAlpha > 0.02f) {
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(cell, 8.0f, 8.0f);
            const bool isDirectDropTarget = (oleDragHovering_ && oleDragDirectTargetItem_ == i);
            const bool isSel = (i == selectedIndex_);
            const bool isHov = (i == hoveredIndex_ && !rbtnScrolling_ && !lbtnScrollingBlank_);

            if (isDirectDropTarget) {
                brush->SetColor(D2D1::ColorF(0.28f, 0.68f, 1.0f, 0.30f * expandedUiAlpha));
                d2dCtx_->FillRoundedRectangle(rr, brush.Get());
                brush->SetColor(D2D1::ColorF(0.45f, 0.80f, 1.0f, 0.92f * expandedUiAlpha));
                d2dCtx_->DrawRoundedRectangle(rr, brush.Get(), 1.5f);
            } else if (isSel) {
                brush->SetColor(D2D1::ColorF(0.30f, 0.66f, 1.0f, 0.26f * expandedUiAlpha));
                d2dCtx_->FillRoundedRectangle(rr, brush.Get());
                brush->SetColor(D2D1::ColorF(0.50f, 0.80f, 1.0f, 0.62f * expandedUiAlpha));
                d2dCtx_->DrawRoundedRectangle(rr, brush.Get(), 1.0f);
            } else if (isHov) {
                brush->SetColor(useDesktopShadowText ? D2D1::ColorF(1, 1, 1, 0.14f * expandedUiAlpha)
                                                     : D2D1::ColorF(0, 0, 0, 0.08f * expandedUiAlpha));
                d2dCtx_->FillRoundedRectangle(rr, brush.Get());
            }
        }

        // Draw morphed icon (glides smoothly from 2x2 mini-mosaic inside 1x1 -> full 4x4 cells!)
        const float ix = static_cast<float>(morph.iconLeft);
        const float iy = static_cast<float>(morph.iconTop);
        const float iconSize = static_cast<float>(morph.iconSize);
        const float iconAlpha = static_cast<float>(morph.iconAlpha);
        D2D1_RECT_F iconRect = D2D1::RectF(ix, iy, ix + iconSize, iy + iconSize);

        ID2D1Bitmap* bmp = icons_ ? icons_->GetOrRequest(d2d_->SharedUploadContext(), hwnd_, cfg_.items[static_cast<size_t>(i)], iconPx) : nullptr;
        if (bmp) {
            d2dCtx_->DrawBitmap(bmp, iconRect, iconAlpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            brush->SetColor(useDesktopShadowText ? D2D1::ColorF(1, 1, 1, 0.12f * iconAlpha) : D2D1::ColorF(0, 0, 0, 0.10f * iconAlpha));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(iconRect, 6.0f, 6.0f), brush.Get());
        }

        // Reference badge only shown when expanded
        if (expandedUiAlpha > 0.05f && !cfg_.items[static_cast<size_t>(i)].isVaulted && !cfg_.items[static_cast<size_t>(i)].isVirtual) {
            D2D1_ROUNDED_RECT badge = D2D1::RoundedRect(D2D1::RectF(ix + iconSize - 10.0f, iy + iconSize - 10.0f, ix + iconSize, iy + iconSize), 3.0f, 3.0f);
            brush->SetColor(D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.80f * expandedUiAlpha));
            d2dCtx_->FillRoundedRectangle(badge, brush.Get());
            brush->SetColor(D2D1::ColorF(0.42f, 0.78f, 1.0f, 0.95f * expandedUiAlpha));
            d2dCtx_->DrawLine(D2D1::Point2F(ix + iconSize - 7.5f, iy + iconSize - 2.5f), D2D1::Point2F(ix + iconSize - 2.5f, iy + iconSize - 7.5f), brush.Get(), 1.3f);
        }

        // Draw crisp 2-line ellipsized label (hidden at 1x1 folded state; fades in smoothly as p -> 1!)
        const float lblAlpha = static_cast<float>(morph.labelAlpha * morph.iconAlpha);
        if (lblAlpha > 0.02f && !(renameEdit_ && !renamingWindowTitle_ && renamingItemIndex_ == i)) {
            D2D1_RECT_F textRect = D2D1::RectF(cell.left + 2.0f, fullIy + fullIconSize + 3.0f, cell.right - 2.0f, cell.bottom - 1.0f);
            const auto& name = cfg_.items[static_cast<size_t>(i)].displayName;
            if (useDesktopShadowText) {
                brush->SetColor(D2D1::ColorF(0, 0, 0, 0.72f * lblAlpha));
                d2dCtx_->DrawTextW(name.c_str(), static_cast<UINT32>(name.size()), d2d_->LabelFormat(),
                    D2D1::RectF(textRect.left, textRect.top + 1.1f, textRect.right, textRect.bottom + 1.1f),
                    brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                brush->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * lblAlpha));
                d2dCtx_->DrawTextW(name.c_str(), static_cast<UINT32>(name.size()), d2d_->LabelFormat(),
                    D2D1::RectF(textRect.left + 0.8f, textRect.top + 0.5f, textRect.right + 0.8f, textRect.bottom + 0.5f),
                    brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            brush->SetColor(D2D1::ColorF(textColor.r, textColor.g, textColor.b, textColor.a * lblAlpha));
            d2dCtx_->DrawTextW(name.c_str(), static_cast<UINT32>(name.size()), d2d_->LabelFormat(),
                textRect, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }

    // 3. Visual drop slot / insertion bar during OLE Drag-Over (visible once expanded)
    if (oleDragHovering_ && oleDragDirectTargetItem_ < 0 && expandedUiAlpha > 0.1f) {
        if (expansionActive_ && !oleDragIsSameWindow_) {
            D2D1_RECT_F newCell = GetCellRectDip(itemCount, renderScrollY);
            D2D1_RECT_F slot = D2D1::RectF(newCell.left + 3.0f, newCell.top + 3.0f, newCell.right - 3.0f, newCell.bottom - 3.0f);
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(slot, 9.0f, 9.0f);

            brush->SetColor(D2D1::ColorF(0.28f, 0.68f, 1.0f, 0.16f));
            d2dCtx_->FillRoundedRectangle(rr, brush.Get());

            ComPtr<ID2D1StrokeStyle> dashedStyle;
            float dashes[] = { 4.0f, 3.0f };
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
            d2d_->D2DFactory()->CreateStrokeStyle(props, dashes, 2, &dashedStyle);

            brush->SetColor(D2D1::ColorF(0.45f, 0.80f, 1.0f, 0.92f));
            d2dCtx_->DrawRoundedRectangle(rr, brush.Get(), 1.5f, dashedStyle.Get());

            const float cx = (slot.left + slot.right) * 0.5f;
            const float cy = (slot.top + slot.bottom) * 0.5f;
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 8.0f, cy), D2D1::Point2F(cx + 8.0f, cy), brush.Get(), 1.8f);
            d2dCtx_->DrawLine(D2D1::Point2F(cx, cy - 8.0f), D2D1::Point2F(cx, cy + 8.0f), brush.Get(), 1.8f);
        }

        if (oleDragInsertSlot_ >= 0 && oleDragInsertSlot_ <= itemCount) {
            D2D1_RECT_F targetCell = GetCellRectDip(std::min(oleDragInsertSlot_, itemCount), renderScrollY);
            const float barX = targetCell.left + 1.5f;
            brush->SetColor(D2D1::ColorF(0.35f, 0.78f, 1.0f, 0.95f));
            d2dCtx_->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(barX - 1.5f, targetCell.top + 8.0f, barX + 1.5f, targetCell.bottom - 8.0f), 1.5f, 1.5f),
                brush.Get());
        }
    }

    // 4. Optional subtle hover-only window name capsule (only if user explicitly enables "显示窗口名称"; zero extra margin!)
    if (cfg_.showWindowName && !renamingWindowTitle_ && !cfg_.title.empty() && chromeAlpha > 0.02f) {
        const float pillW = 120.0f;
        const float pillH = 20.0f;
        D2D1_RECT_F pill = D2D1::RectF((W - pillW) * 0.5f, 4.0f, (W + pillW) * 0.5f, 4.0f + pillH);
        brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.58f * chromeAlpha));
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(pill, 10.0f, 10.0f), brush.Get());
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.92f * chromeAlpha));
        d2dCtx_->DrawTextW(cfg_.title.c_str(), static_cast<UINT32>(cfg_.title.size()), d2d_->LabelFormat(),
            D2D1::RectF(pill.left + 8.0f, pill.top + 2.0f, pill.right - 8.0f, pill.bottom - 2.0f),
            brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    // 5. Sleek 3px right-edge vertical scrollbar (only appears when expanded & >16 items)
    const float sbAlpha = ((scroll_.IsAnimating() || scroll_.IsDragging() || lbtnDraggingScrollbar_ || oleDragHovering_)
        ? 0.85f
        : (0.60f * chromeAlpha)) * expandedUiAlpha;
    if (sbAlpha > 0.03f && scroll_.MaxScroll() > 1.0) {
        D2D1_RECT_F thumb = GetScrollbarThumbRectDip();
        if (thumb.bottom > thumb.top) {
            brush->SetColor(useDesktopShadowText ? D2D1::ColorF(1, 1, 1, 0.45f * sbAlpha)
                                                 : D2D1::ColorF(0.1f, 0.1f, 0.1f, 0.35f * sbAlpha));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(thumb, 1.5f, 1.5f), brush.Get());
        }
    }

    d2dCtx_->PopAxisAlignedClip();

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

int GridWindow::HitTestItem(double dipX, double dipY) const {
    if (dipY < 0.0 || dipY > CurrentGridHeightDip()) return -1;
    if (dipX < 0.0 || dipX >= BaseWidthDip()) return -1;

    const double relY = dipY + scroll_.Position();
    if (relY < 0.0) return -1;

    const int col = static_cast<int>(dipX / kColStride);
    const int row = static_cast<int>(relY / kRowStride);
    if (col < 0 || col >= kCols || row < 0) return -1;

    // Clicking inside the 10 DIP gap between icons returns -1 so you can grab & move the 0-margin window!
    const double localX = dipX - col * kColStride;
    const double localY = relY - row * kRowStride;
    if (localX > kTileW || localY > kTileH) return -1;

    const int idx = row * kCols + col;
    if (idx < 0 || idx >= static_cast<int>(cfg_.items.size())) return -1;
    return idx;
}

int GridWindow::HitTestInsertionSlot(double dipX, double dipY) const {
    const double clampedX = std::clamp(dipX, 0.0, BaseWidthDip() - 1.0);
    const double relY = std::max(0.0, dipY + scroll_.Position());
    const int col = std::clamp(static_cast<int>(clampedX / kColStride), 0, kCols - 1);
    const int row = std::max(0, static_cast<int>(relY / kRowStride));
    const int idx = row * kCols + col;
    return std::clamp(idx, 0, static_cast<int>(cfg_.items.size()));
}

bool GridWindow::IsInScrollbar(double dipX, double dipY) const {
    if (scroll_.MaxScroll() <= 1.0) return false;
    return dipX >= BaseWidthDip() - 8.0 && dipY >= 0.0 && dipY <= CurrentGridHeightDip();
}

void GridWindow::BeginWindowMoveDrag(POINT screenPt) {
    lbtnMovingWindow_ = true;
    moveDragStartScreen_ = screenPt;
    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    moveWindowStartPos_ = { rc.left, rc.top };
    SetCapture(hwnd_);
}

void GridWindow::UpdateWindowMoveDrag(POINT screenPt) {
    if (!lbtnMovingWindow_ || !hwnd_) return;
    int nx = moveWindowStartPos_.x + (screenPt.x - moveDragStartScreen_.x);
    int ny = moveWindowStartPos_.y + (screenPt.y - moveDragStartScreen_.y);

    RECT curRc{};
    GetWindowRect(hwnd_, &curRc);
    const int w = curRc.right - curRc.left;
    const int h = curRc.bottom - curRc.top;

    // Magnetic edge snap to monitor work area
    RECT wa = util::GetWorkAreaForPoint(screenPt);
    if (std::abs(nx - wa.left) <= kSnapThresholdPx) nx = wa.left;
    else if (std::abs((nx + w) - wa.right) <= kSnapThresholdPx) nx = wa.right - w;
    if (std::abs(ny - wa.top) <= kSnapThresholdPx) ny = wa.top;
    else if (std::abs((ny + h) - wa.bottom) <= kSnapThresholdPx) ny = wa.bottom - h;

    // Magnetic edge snap to sibling 4x4 windows!
    if (manager_) {
        constexpr int kGap = 8;
        for (HWND other : manager_->GetAllWindowHwnds()) {
            if (other == hwnd_ || !IsWindowVisible(other)) continue;
            RECT orc{};
            if (!GetWindowRect(other, &orc)) continue;

            if (std::abs(nx - (orc.right + kGap)) <= kSnapThresholdPx) nx = orc.right + kGap;
            else if (std::abs((nx + w) - (orc.left - kGap)) <= kSnapThresholdPx) nx = orc.left - kGap - w;
            else if (std::abs(nx - orc.left) <= kSnapThresholdPx) nx = orc.left;

            if (std::abs(ny - (orc.bottom + kGap)) <= kSnapThresholdPx) ny = orc.bottom + kGap;
            else if (std::abs((ny + h) - (orc.top - kGap)) <= kSnapThresholdPx) ny = orc.top - kGap - h;
            else if (std::abs(ny - orc.top) <= kSnapThresholdPx) ny = orc.top;
        }
    }

    SetWindowPos(hwnd_, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    anchorX_ = nx;
    anchorY_ = ny;
    cfg_.x = nx;
    cfg_.y = ny;
}

void GridWindow::EndWindowMoveDrag() {
    if (!lbtnMovingWindow_) return;
    lbtnMovingWindow_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (manager_) manager_->SaveLayout();
}

bool GridWindow::ExtractItemByRuntimeId(uint64_t runtimeId, shell::GridItem& outItem) {
    for (auto it = cfg_.items.begin(); it != cfg_.items.end(); ++it) {
        if (it->runtimeId == runtimeId) {
            outItem = std::move(*it);
            cfg_.items.erase(it);
            selectedIndex_ = -1;
            SyncScrollGeometry();
            RequestRepaint();
            return true;
        }
    }
    return false;
}

int GridWindow::CountVaultedItems() const {
    int n = 0;
    for (const auto& it : cfg_.items) {
        if (it.isVaulted) ++n;
    }
    return n;
}

bool GridWindow::RestoreAllVaultedItemsToDesktop(int& outRestoredCount) {
    outRestoredCount = 0;
    bool changed = false;
    for (auto it = cfg_.items.begin(); it != cfg_.items.end(); ) {
        if (it->isVaulted) {
            if (shell::RestoreItemToDesktop(*it)) {
                ++outRestoredCount;
                it = cfg_.items.erase(it);
                changed = true;
                continue;
            }
        }
        ++it;
    }
    if (changed) {
        selectedIndex_ = -1;
        SyncScrollGeometry();
        RequestRepaint();
        if (manager_) manager_->SaveLayout();
    }
    return changed;
}

// ============================================================================
// OLE IDropTargetHost Implementation (includes +1 row dynamic expansion!)
// ============================================================================
void GridWindow::OnOleDragEnter(POINT clientPt, bool isInternal, bool isSameWindow, int /*incomingCount*/, DWORD keyState) {
    oleDragHovering_ = true;
    oleDragIsInternal_ = isInternal;
    oleDragIsSameWindow_ = isSameWindow;
    oleLastClientPt_ = clientPt;
    hoverChrome_.SetTarget(1.0);
    // Blossom open from 1x1 -> 4x4 immediately when dragging a file onto a folded tile!
    SetFoldTarget(true);
    // Keep animations fluid even during in-process DoDragDrop modal message loops
    SetTimer(hwnd_, kModalAnimTimerId, 10, nullptr);

    const double dipX = PxToDip(clientPt.x);
    const double dipY = PxToDip(clientPt.y);

    // If holding Alt over an existing item, allow dropping directly ONTO that item (e.g. Recycle Bin / Folder / App)
    if (!isInternal && (keyState & MK_ALT)) {
        oleDragDirectTargetItem_ = HitTestItem(dipX, dipY);
    } else {
        oleDragDirectTargetItem_ = -1;
    }

    // Trigger dynamic downward +1 row expansion for ANY incoming external or cross-window item
    // that needs a new row (e.g. 16->17, 20->21, 24->25)!
    if (!isSameWindow && oleDragDirectTargetItem_ < 0) {
        UpdateDynamicExpansionTarget(true);
    }
    oleDragInsertSlot_ = HitTestInsertionSlot(dipX, dipY);
    RequestRepaint();
}

void GridWindow::OnOleDragOver(POINT clientPt, bool isInternal, DWORD keyState, DWORD& outEffect) {
    oleLastClientPt_ = clientPt;
    const double dipX = PxToDip(clientPt.x);
    const double dipY = PxToDip(clientPt.y);

    if (!isInternal && (keyState & MK_ALT)) {
        oleDragDirectTargetItem_ = HitTestItem(dipX, dipY);
        if (oleDragDirectTargetItem_ >= 0) {
            outEffect = DROPEFFECT_MOVE;
            RequestRepaint();
            return;
        }
    } else {
        oleDragDirectTargetItem_ = -1;
    }

    // If dragging internally from ANOTHER 4x4 window, also expand if this target window needs a new row!
    int nextSlot = HitTestInsertionSlot(dipX, dipY);
    if (nextSlot != oleDragInsertSlot_) {
        oleDragInsertSlot_ = nextSlot;
        RequestRepaint();
    }
    outEffect = isInternal ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
}

void GridWindow::OnOleDragLeave() {
    KillTimer(hwnd_, kModalAnimTimerId);
    oleDragHovering_ = false;
    oleDragIsInternal_ = false;
    oleDragIsSameWindow_ = false;
    oleDragInsertSlot_ = -1;
    oleDragDirectTargetItem_ = -1;
    UpdateDynamicExpansionTarget(false);
    if (!mouseInside_) {
        hoverChrome_.SetTarget(0.0);
        ScheduleFoldCollapseIfIdle();
    }
    RequestRepaint();
}

bool GridWindow::OnOleDrop(POINT clientPt, shell::DroppedContent&& content, IDataObject* rawDataObj, DWORD keyState, DWORD& outEffect) {
    KillTimer(hwnd_, kModalAnimTimerId);
    const double dipX = PxToDip(clientPt.x);
    const double dipY = PxToDip(clientPt.y);
    const bool wasExpanded = expansionActive_;
    const int directTarget = oleDragDirectTargetItem_;

    oleDragHovering_ = false;
    oleDragIsInternal_ = false;
    oleDragIsSameWindow_ = false;
    oleDragInsertSlot_ = -1;
    oleDragDirectTargetItem_ = -1;

    // Case 0: Alt+Drop directly onto an existing item inside the grid (e.g. Recycle Bin / Folder / App)
    if (!content.isInternal && directTarget >= 0 && directTarget < static_cast<int>(cfg_.items.size()) && rawDataObj) {
        POINT screenPt = clientPt;
        ClientToScreen(hwnd_, &screenPt);
        POINTL ptl{ screenPt.x, screenPt.y };
        bool ok = shell::DropDataObjectOntoItem(cfg_.items[static_cast<size_t>(directTarget)], rawDataObj, keyState, ptl);
        if (ok && icons_) {
            icons_->InvalidateKey(cfg_.items[static_cast<size_t>(directTarget)].CacheKey());
        }
        UpdateDynamicExpansionTarget(false);
        outEffect = ok ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
        return ok;
    }

    int insertIdx = HitTestInsertionSlot(dipX, dipY);

    // Case 1: Internal DeskGrid reorder or cross-window move
    if (content.isInternal) {
        if (content.internal.sourceHwnd == hwnd_) {
            // Reorder within the SAME 4x4 window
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
                    selectedIndex_ = toIdx;
                    if (manager_) manager_->SaveLayout();
                }
            }
            UpdateDynamicExpansionTarget(false);
            outEffect = DROPEFFECT_MOVE;
            RequestRepaint();
            return true;
        } else if (manager_) {
            // Transfer from sibling 4x4 GridWindow OR from Mac DockWindow into this window!
            shell::GridItem transferred;
            if (manager_->ExtractItemFromAnyWindow(content.internal.sourceHwnd, content.internal.itemRuntimeId, transferred)) {
                shell::MoveVaultedItemToFolder(transferred, VaultDir());
                insertIdx = std::clamp(insertIdx, 0, static_cast<int>(cfg_.items.size()));
                cfg_.items.insert(cfg_.items.begin() + insertIdx, std::move(transferred));
                selectedIndex_ = insertIdx;
                UpdateDynamicExpansionTarget(false);
                SyncScrollGeometry();
                if (insertIdx >= kCols * kBaseRows) {
                    scroll_.ScrollTo(scroll_.MaxScroll(), true);
                }
                manager_->SaveLayout();
                outEffect = DROPEFFECT_MOVE;
                RequestRepaint();
                return true;
            }
        }
        UpdateDynamicExpansionTarget(false);
        outEffect = DROPEFFECT_NONE;
        return false;
    }

    // Case 2: External items dropped from Desktop / Public Desktop / Explorer / Start / Browser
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

    // If window was dynamically expanded downward for the new bottom row, append cleanly to the new slot!
    if (wasExpanded || insertIdx >= static_cast<int>(cfg_.items.size())) {
        insertIdx = static_cast<int>(cfg_.items.size());
    }
    insertIdx = std::clamp(insertIdx, 0, static_cast<int>(cfg_.items.size()));

    if (!added.empty()) {
        const int firstNewIdx = insertIdx;
        for (auto& item : added) {
            cfg_.items.insert(cfg_.items.begin() + insertIdx, std::move(item));
            ++insertIdx;
        }
        selectedIndex_ = insertIdx - 1;

        UpdateDynamicExpansionTarget(false);
        SyncScrollGeometry();
        const int newRow = (insertIdx - 1) / kCols;
        if (newRow >= kBaseRows || firstNewIdx >= kCols * kBaseRows) {
            const double targetScroll = std::max(0.0, (newRow - kBaseRows + 1) * kRowStride);
            scroll_.ScrollTo(targetScroll, true);
        }

        if (manager_) manager_->SaveLayout();
        RequestRepaint();
    } else {
        UpdateDynamicExpansionTarget(false);
    }

    // Defer Public Desktop batch move by 1 message so Explorer immediately releases its drag cursor
    // before Windows displays a clean single UAC elevation dialog for all Public Desktop items!
    if (!publicDesktopQueue.empty()) {
        for (auto& p : publicDesktopQueue) {
            pendingPublicDesktopPaths_.push_back(std::move(p));
        }
        pendingPublicInsertIdx_ = insertIdx;
        PostMessageW(hwnd_, WM_DESKGRID_PUBLIC_DROP, 0, 0);
        outEffect = DROPEFFECT_COPY;
        return true;
    }

    outEffect = added.empty() ? DROPEFFECT_NONE : DROPEFFECT_COPY;
    return !added.empty();
}

void GridWindow::ProcessPendingPublicDesktopDrop() {
    if (pendingPublicDesktopPaths_.empty()) return;
    std::vector<std::wstring> batch;
    batch.swap(pendingPublicDesktopPaths_);
    int insertIdx = pendingPublicInsertIdx_;
    pendingPublicInsertIdx_ = -1;

    auto movedItems = shell::BatchVaultPublicDesktopItems(hwnd_, batch, VaultDir());
    if (movedItems.empty()) {
        RequestRepaint();
        return;
    }

    if (insertIdx < 0 || insertIdx > static_cast<int>(cfg_.items.size())) {
        insertIdx = static_cast<int>(cfg_.items.size());
    }
    const int firstNewIdx = insertIdx;
    bool insertedAny = false;
    for (auto& item : movedItems) {
        if (!manager_ || !manager_->HasDuplicateItem(item)) {
            cfg_.items.insert(cfg_.items.begin() + insertIdx, std::move(item));
            ++insertIdx;
            insertedAny = true;
        }
    }

    if (insertedAny) {
        selectedIndex_ = insertIdx - 1;
        SyncScrollGeometry();
        const int newRow = (insertIdx - 1) / kCols;
        if (newRow >= kBaseRows || firstNewIdx >= kCols * kBaseRows) {
            const double targetScroll = std::max(0.0, (newRow - kBaseRows + 1) * kRowStride);
            scroll_.ScrollTo(targetScroll, true);
        }
        if (manager_) manager_->SaveLayout();
        RequestRepaint();
    }
}

// ============================================================================
// Inline Rename Control (Native Win32 EDIT -> full Chinese IME support)
// ============================================================================
LRESULT CALLBACK GridWindow::InlineEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<GridWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            if (self) self->CommitInlineRename(true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (self) self->CommitInlineRename(false);
            return 0;
        }
    } else if (msg == WM_KILLFOCUS) {
        if (self) self->CommitInlineRename(true);
        return 0;
    }
    return self && self->prevEditProc_
        ? CallWindowProcW(self->prevEditProc_, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void GridWindow::BeginInlineRename(bool renameWindowTitle, int itemIndex) {
    CommitInlineRename(false);

    std::wstring initialText;
    RECT rcPx{};
    if (renameWindowTitle) {
        initialText = cfg_.title;
        rcPx = { DipToPx(BaseWidthDip() * 0.5 - 80.0), DipToPx(6.0), DipToPx(BaseWidthDip() * 0.5 + 80.0), DipToPx(28.0) };
    } else {
        if (itemIndex < 0 || itemIndex >= static_cast<int>(cfg_.items.size())) return;
        initialText = cfg_.items[static_cast<size_t>(itemIndex)].displayName;
        D2D1_RECT_F cell = GetCellRectDip(itemIndex, scroll_.Position());
        rcPx = { DipToPx(cell.left + 1.0), DipToPx(cell.top + 48.0), DipToPx(cell.right - 1.0), DipToPx(cell.bottom - 1.0) };
    }

    renamingWindowTitle_ = renameWindowTitle;
    renamingItemIndex_ = itemIndex;

    renameEdit_ = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"EDIT",
        initialText.c_str(),
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | (renameWindowTitle ? ES_LEFT : ES_CENTER),
        rcPx.left, rcPx.top, rcPx.right - rcPx.left, rcPx.bottom - rcPx.top,
        hwnd_,
        nullptr,
        GetModuleHandleW(nullptr),
        nullptr);

    if (!renameEdit_) return;

    if (editFont_) DeleteObject(editFont_);
    editFont_ = CreateFontW(-DipToPx(12.0), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (editFont_) {
        SendMessageW(renameEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
    }

    SetWindowLongPtrW(renameEdit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    prevEditProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(renameEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(InlineEditSubclassProc)));

    SetFocus(renameEdit_);
    SendMessageW(renameEdit_, EM_SETSEL, 0, -1);
    RequestRepaint();
}

void GridWindow::CommitInlineRename(bool apply) {
    if (!renameEdit_) return;
    HWND ed = renameEdit_;
    renameEdit_ = nullptr; // Prevent re-entrancy on WM_KILLFOCUS

    std::wstring text;
    if (apply) {
        int len = GetWindowTextLengthW(ed);
        if (len > 0) {
            text.resize(static_cast<size_t>(len));
            GetWindowTextW(ed, text.data(), len + 1);
        }
    }

    DestroyWindow(ed);

    if (apply && !text.empty()) {
        if (renamingWindowTitle_) {
            cfg_.title = text;
            SetWindowTextW(hwnd_, cfg_.title.c_str());
            if (manager_) manager_->SaveLayout();
        } else if (renamingItemIndex_ >= 0 && renamingItemIndex_ < static_cast<int>(cfg_.items.size())) {
            auto& item = cfg_.items[static_cast<size_t>(renamingItemIndex_)];
            std::string oldKey = item.CacheKey();
            if (shell::RenameGridItem(hwnd_, item, text)) {
                if (icons_) icons_->InvalidateKey(oldKey);
                if (manager_) manager_->SaveLayout();
            }
        }
    }

    renamingWindowTitle_ = false;
    renamingItemIndex_ = -1;
    RequestRepaint();
    ScheduleFoldCollapseIfIdle();
}

// ============================================================================
// Window Context Menu
// ============================================================================
void GridWindow::ShowWindowContextMenu(POINT screenPt) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING, kMenuNewWindow, L"新建 4×4 窗口");
    AppendMenuW(hMenu, MF_STRING, kMenuRenameWindow, L"重命名当前窗口");
    AppendMenuW(hMenu, MF_STRING | (cfg_.showWindowName ? MF_CHECKED : 0), kMenuToggleShowName, L"悬停时显示极简窗口名称");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    HMENU hBackdrop = CreatePopupMenu();
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::UltraClear ? MF_CHECKED : 0), kMenuBackdropUltraClear, L"极透玻璃（默认，约 10% 不透明）");
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::PureInvisible ? MF_CHECKED : 0), kMenuBackdropPureInvisible, L"全透明无底色（直贴壁纸）");
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::LightMist ? MF_CHECKED : 0), kMenuBackdropLightMist, L"轻透薄雾（约 22% 不透明）");
    AppendMenuW(hBackdrop, MF_STRING | (cfg_.backdrop == shell::BackdropStyle::FrostedGlass ? MF_CHECKED : 0), kMenuBackdropFrosted, L"磨砂毛玻璃（约 42% 不透明）");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hBackdrop), L"透明度与质感");

    HMENU hTheme = CreatePopupMenu();
    AppendMenuW(hTheme, MF_STRING | (cfg_.themeMode == 0 ? MF_CHECKED : 0), kMenuThemeAuto, L"跟随系统");
    AppendMenuW(hTheme, MF_STRING | (cfg_.themeMode == 1 ? MF_CHECKED : 0), kMenuThemeDark, L"深色文字/底色");
    AppendMenuW(hTheme, MF_STRING | (cfg_.themeMode == 2 ? MF_CHECKED : 0), kMenuThemeLight, L"浅色文字/底色");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hTheme), L"配色主题");

    AppendMenuW(hMenu, MF_STRING | (cfg_.autoFold ? MF_CHECKED : 0), kMenuToggleAutoFold, L"未悬停时自动折叠为 1×1");
    AppendMenuW(hMenu, MF_STRING | (cfg_.rowSnap ? MF_CHECKED : 0), kMenuToggleRowSnap, L"滑动按行自动对齐");
    AppendMenuW(hMenu, MF_STRING | (cfg_.alwaysOnTop ? MF_CHECKED : 0), kMenuToggleTopMost, L"临时悬浮置顶（取消则贴壁纸）");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    const int vaultedCount = CountVaultedItems();
    if (vaultedCount > 0) {
        std::wstring restoreLabel = L"将本窗口收纳的 " + std::to_wstring(vaultedCount) + L" 项还原到桌面";
        AppendMenuW(hMenu, MF_STRING, kMenuRestoreVault, restoreLabel.c_str());
    }
    AppendMenuW(hMenu, MF_STRING, kMenuCloseWindow, L"关闭此窗口");

    contextMenuOpen_ = true;
    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, hwnd_, nullptr);
    contextMenuOpen_ = false;
    DestroyMenu(hMenu);

    switch (cmd) {
        case kMenuNewWindow:
            if (manager_) manager_->CreateNewWindowNear(hwnd_);
            break;
        case kMenuRenameWindow:
            BeginInlineRename(true, -1);
            break;
        case kMenuToggleShowName:
            cfg_.showWindowName = !cfg_.showWindowName;
            RequestRepaint();
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuBackdropUltraClear:
            cfg_.backdrop = shell::BackdropStyle::UltraClear;
            ApplyThemeAndBackdrop();
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuBackdropPureInvisible:
            cfg_.backdrop = shell::BackdropStyle::PureInvisible;
            ApplyThemeAndBackdrop();
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuBackdropLightMist:
            cfg_.backdrop = shell::BackdropStyle::LightMist;
            ApplyThemeAndBackdrop();
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuBackdropFrosted:
            cfg_.backdrop = shell::BackdropStyle::FrostedGlass;
            ApplyThemeAndBackdrop();
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuThemeAuto:
            SetGlobalTheme(0);
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuThemeDark:
            SetGlobalTheme(1);
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuThemeLight:
            SetGlobalTheme(2);
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuToggleAutoFold:
            cfg_.autoFold = !cfg_.autoFold;
            if (!cfg_.autoFold) {
                SetFoldTarget(true);
            } else {
                ScheduleFoldCollapseIfIdle();
            }
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuToggleRowSnap:
            cfg_.rowSnap = !cfg_.rowSnap;
            scroll_.enableRowSnap = cfg_.rowSnap;
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuToggleTopMost:
            cfg_.alwaysOnTop = !cfg_.alwaysOnTop;
            ReattachToDesktop();
            if (manager_) manager_->SaveLayout();
            break;
        case kMenuRestoreVault: {
            int restored = 0;
            RestoreAllVaultedItemsToDesktop(restored);
            break;
        }
        case kMenuCloseWindow:
            if (manager_) manager_->RequestCloseWindow(this);
            break;
        default:
            break;
    }
}

// ============================================================================
// Win32 Window Procedure
// ============================================================================
LRESULT CALLBACK GridWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    GridWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<GridWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<GridWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->WndProc(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT GridWindow::WndProc(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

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

        case WM_DESKGRID_PUBLIC_DROP:
            ProcessPendingPublicDesktopDrop();
            return 0;

        case WM_TIMER:
            if (wParam == kModalAnimTimerId) {
                const double now = util::NowSeconds();
                const double elapsed = now - lastStepTime_;
                if (elapsed >= 0.008) {
                    StepAndRender(now, std::clamp(elapsed, 0.004, 0.033));
                }
                return 0;
            }
            if (wParam == kFoldGraceTimerId) {
                KillTimer(hwnd_, kFoldGraceTimerId);
                if (CanAutoCollapseNow()) {
                    SetFoldTarget(false);
                }
                return 0;
            }
            break;

        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if (manager_) {
                shell::EnforceDesktopZOrder(hwnd_, wp, manager_->GetAllWindowHwnds(), cfg_.alwaysOnTop);
            }
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            if (dpi_ < 96) dpi_ = 96;
            auto* suggested = reinterpret_cast<const RECT*>(lParam);
            anchorX_ = suggested->left;
            anchorY_ = suggested->top;
            ResizeSwapChainIfNeeded(
                static_cast<UINT>(std::max(1, DipToPx(BaseWidthDip()))),
                static_cast<UINT>(std::max(1, DipToPx(BaseHeightDip() + kRowStride))));
            ApplyWindowBoundsFromSprings();
            RequestRepaint();
            return 0;
        }

        case WM_SETTINGCHANGE:
            if (cfg_.themeMode == 0) {
                ApplyThemeAndBackdrop();
            }
            return 0;

        case WM_MOUSEWHEEL: {
            const int rawDelta = GET_WHEEL_DELTA_WPARAM(wParam);
            // Smoothly handle both standard discrete wheel notches (120 = 1 row) AND precision touchpad micro-deltas!
            const double rowsDelta = -static_cast<double>(rawDelta) / static_cast<double>(WHEEL_DELTA);
            scroll_.AddWheelDelta(rowsDelta * kRowStride);
            RequestRepaint();
            return 0;
        }

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);
            const double dx = PxToDip(px);
            const double dy = PxToDip(py);

            lbtnDown_ = true;
            lbtnDownClient_ = { px, py };
            lbtnMovingWindow_ = false;
            lbtnScrollingBlank_ = false;
            lbtnDraggingScrollbar_ = false;
            lbtnItemDragPending_ = false;
            lbtnItemIndex_ = -1;

            // Alt+LeftDrag anywhere => move 0-margin window immediately (even directly over an icon)
            if (GetKeyState(VK_MENU) & 0x8000) {
                POINT spt{ px, py };
                ClientToScreen(hwnd_, &spt);
                BeginWindowMoveDrag(spt);
                return 0;
            }

            // Slim right-edge scrollbar drag
            if (IsInScrollbar(dx, dy)) {
                lbtnDraggingScrollbar_ = true;
                scrollbarDragStartY_ = dy;
                scrollbarDragStartScroll_ = scroll_.Position();
                SetCapture(hwnd_);
                return 0;
            }

            // Explicit click on a folded 1x1 tile: immediately collapse any sibling and open this tile!
            if (FoldProgress() < 0.70) {
                lbtnDown_ = false; // Do not strand lbtnDown_ if mouse releases outside this window
                if (manager_) manager_->NotifyGridExpanding(this, true);
                SetFoldTarget(true);
                return 0;
            }

            // Hit icon => select + arm immediate PC drag-out / reorder
            // Hit empty slot or 10 DIP gap between icons => drag & move the 0-margin window cleanly!
            const int idx = HitTestItem(dx, dy);
            selectedIndex_ = idx;
            if (idx >= 0) {
                lbtnItemDragPending_ = true;
                lbtnItemIndex_ = idx;
                SetCapture(hwnd_);
            } else {
                POINT spt{ px, py };
                ClientToScreen(hwnd_, &spt);
                BeginWindowMoveDrag(spt);
            }
            RequestRepaint();
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            const double dx = PxToDip(GET_X_LPARAM(lParam));
            const double dy = PxToDip(GET_Y_LPARAM(lParam));
            const int idx = HitTestItem(dx, dy);
            if (idx >= 0 && idx < static_cast<int>(cfg_.items.size())) {
                shell::LaunchGridItem(hwnd_, cfg_.items[static_cast<size_t>(idx)]);
            }
            return 0;
        }

        case WM_RBUTTONDOWN: {
            SetFocus(hwnd_);
            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);
            rbtnDown_ = true;
            rbtnScrolling_ = false;
            rbtnDownClient_ = { px, py };
            rbtnDownItemIndex_ = HitTestItem(PxToDip(px), PxToDip(py));
            if (rbtnDownItemIndex_ >= 0) {
                selectedIndex_ = rbtnDownItemIndex_;
                RequestRepaint();
            }
            SetCapture(hwnd_);
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!mouseInside_) {
                mouseInside_ = true;
                if (!cfg_.autoFold || !manager_ || manager_->CanHoverExpandGrid(this) || foldSpring_.position > 0.20) {
                    hoverChrome_.SetTarget(1.0);
                    // Smoothly blossom 1x1 tile -> 4x4 window only when no sibling 4x4 window holds the active focus!
                    SetFoldTarget(true);
                }
                RequestRepaint();
            } else if (cfg_.autoFold && foldSpring_.target < 0.5 &&
                       (!manager_ || manager_->CanHoverExpandGrid(this))) {
                hoverChrome_.SetTarget(1.0);
                SetFoldTarget(true);
                RequestRepaint();
            }
            if (!trackingMouseLeave_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
                TrackMouseEvent(&tme);
                trackingMouseLeave_ = true;
            }

            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);
            const double dx = PxToDip(px);
            const double dy = PxToDip(py);

            // 1. Active window movement
            if (lbtnMovingWindow_) {
                POINT spt{ px, py };
                ClientToScreen(hwnd_, &spt);
                UpdateWindowMoveDrag(spt);
                return 0;
            }

            // 2. Active scrollbar dragging
            if (lbtnDraggingScrollbar_) {
                const double viewH = CurrentGridHeightDip();
                const double contentH = ContentHeightDip(false);
                const double trackH = std::max(1.0, viewH - 8.0);
                const double thumbH = std::max(28.0, trackH * (viewH / std::max(viewH, contentH)));
                const double travel = std::max(1.0, trackH - thumbH);
                const double dScroll = ((dy - scrollbarDragStartY_) / travel) * scroll_.MaxScroll();
                scroll_.ScrollTo(scrollbarDragStartScroll_ + dScroll, false);
                RequestRepaint();
                return 0;
            }

            // 3. Active blank-space left-drag scroll
            if (lbtnScrollingBlank_) {
                scroll_.UpdateDrag(dy, util::NowSeconds());
                RequestRepaint();
                return 0;
            }

            // 4. Right-button drag => enters smooth physics scroll once past 6px slop!
            if (rbtnDown_) {
                const double dist = std::hypot(px - rbtnDownClient_.x, py - rbtnDownClient_.y);
                if (!rbtnScrolling_ && dist > kDragSlopPx * DipScale()) {
                    rbtnScrolling_ = true;
                    scroll_.BeginDrag(PxToDip(rbtnDownClient_.y), util::NowSeconds());
                }
                if (rbtnScrolling_) {
                    scroll_.UpdateDrag(dy, util::NowSeconds());
                    RequestRepaint();
                }
                return 0;
            }

            // 5. Left-button item drag => starts authentic Shell OLE DoDragDrop once past 6px slop!
            if (lbtnItemDragPending_ && lbtnItemIndex_ >= 0 && lbtnItemIndex_ < static_cast<int>(cfg_.items.size())) {
                const double dist = std::hypot(px - lbtnDownClient_.x, py - lbtnDownClient_.y);
                if (dist > kDragSlopPx * DipScale()) {
                    const int dragIdx = lbtnItemIndex_;
                    const shell::GridItem itemCopy = cfg_.items[static_cast<size_t>(dragIdx)];
                    lbtnItemDragPending_ = false;
                    lbtnDown_ = false;
                    if (GetCapture() == hwnd_) ReleaseCapture();

                    const auto dragRes = shell::BeginGridItemDragOut(hwnd_, itemCopy, dragIdx);

                    // Enforce strict zero-duplicate move-out semantics:
                    // When dragged out to Windows Desktop or File Explorer (not cancelled and not handled internally):
                    // 1) Explorer with CFSTR_PREFERREDDROPEFFECT=MOVE performs a true Move (even across E:\ -> C:\).
                    // 2) If Explorer performed an unoptimized move or fell back to copy onto Desktop (verified on Desktop),
                    //    permanently delete the leftover vault copy (NO backup copy!) and remove the icon immediately.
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
                            // Safety verify path is strictly inside our vault before permanently deleting leftover copy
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
                            // Non-vaulted reference dragged out to Desktop/Explorer: remove icon from grid cleanly
                            shell::GridItem removed;
                            if (ExtractItemByRuntimeId(itemCopy.runtimeId, removed)) {
                                if (manager_) manager_->SaveLayout();
                            }
                        }
                    }
                    // After modal OLE DoDragDrop returns, fold back cleanly if cursor left this window
                    POINT curPt{};
                    if (GetCursorPos(&curPt)) {
                        HWND under = WindowFromPoint(curPt);
                        if (!under || GetAncestor(under, GA_ROOT) != hwnd_) {
                            mouseInside_ = false;
                            hoveredIndex_ = -1;
                            hoverChrome_.SetTarget(0.0);
                            ScheduleFoldCollapseIfIdle();
                        }
                    }
                    return 0;
                }
            }

            // 6. Idle hover hit-testing
            const int newHover = HitTestItem(dx, dy);
            if (newHover != hoveredIndex_) {
                hoveredIndex_ = newHover;
                RequestRepaint();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (lbtnMovingWindow_) {
                EndWindowMoveDrag();
            }
            if (lbtnDraggingScrollbar_) {
                lbtnDraggingScrollbar_ = false;
                if (GetCapture() == hwnd_) ReleaseCapture();
            }
            if (lbtnScrollingBlank_) {
                lbtnScrollingBlank_ = false;
                if (GetCapture() == hwnd_) ReleaseCapture();
                scroll_.EndDrag(util::NowSeconds());
                RequestRepaint();
            }
            if (lbtnItemDragPending_) {
                lbtnItemDragPending_ = false;
                if (GetCapture() == hwnd_) ReleaseCapture();
            }
            lbtnDown_ = false;
            return 0;
        }

        case WM_RBUTTONUP: {
            const int px = GET_X_LPARAM(lParam);
            const int py = GET_Y_LPARAM(lParam);
            const bool wasScrolling = rbtnScrolling_;
            const int itemIdx = rbtnDownItemIndex_;
            rbtnDown_ = false;
            rbtnScrolling_ = false;
            rbtnDownItemIndex_ = -1;
            if (GetCapture() == hwnd_) ReleaseCapture();

            if (wasScrolling) {
                // Launch inertia + spring settle!
                scroll_.EndDrag(util::NowSeconds());
                RequestRepaint();
                return 0;
            }

            // Short right-click -> authentic Windows Shell IContextMenu (on item) or Window Menu (on blank)
            POINT spt{ px, py };
            ClientToScreen(hwnd_, &spt);
            if (FoldProgress() >= 0.70 && itemIdx >= 0 && itemIdx < static_cast<int>(cfg_.items.size())) {
                contextMenuOpen_ = true;
                const auto outcome = shell::ShowItemShellContextMenu(hwnd_, spt, cfg_.items[static_cast<size_t>(itemIdx)]);
                contextMenuOpen_ = false;
                if (outcome == shell::ContextMenuOutcome::RequestRestoreToDesktop) {
                    if (shell::RestoreItemToDesktop(cfg_.items[static_cast<size_t>(itemIdx)])) {
                        cfg_.items.erase(cfg_.items.begin() + itemIdx);
                        selectedIndex_ = -1;
                        SyncScrollGeometry();
                        if (manager_) manager_->SaveLayout();
                    }
                } else if (outcome == shell::ContextMenuOutcome::RequestRemoveFromGrid) {
                    cfg_.items.erase(cfg_.items.begin() + itemIdx);
                    selectedIndex_ = -1;
                    SyncScrollGeometry();
                    if (manager_) manager_->SaveLayout();
                } else if (outcome == shell::ContextMenuOutcome::RequestRenameInline) {
                    BeginInlineRename(false, itemIdx);
                } else if (outcome == shell::ContextMenuOutcome::RequestOpenLocation) {
                    shell::OpenItemLocation(cfg_.items[static_cast<size_t>(itemIdx)]);
                } else if (outcome == shell::ContextMenuOutcome::ShellCommandExecuted) {
                    // Check if a vaulted file was deleted via Shell context menu
                    const auto& it = cfg_.items[static_cast<size_t>(itemIdx)];
                    std::error_code ec;
                    if (it.isVaulted && !it.filePath.empty() && !std::filesystem::exists(it.filePath, ec)) {
                        cfg_.items.erase(cfg_.items.begin() + itemIdx);
                        selectedIndex_ = -1;
                        SyncScrollGeometry();
                        if (manager_) manager_->SaveLayout();
                    } else if (icons_) {
                        icons_->InvalidateKey(it.CacheKey());
                    }
                }
                RequestRepaint();
                ScheduleFoldCollapseIfIdle();
            } else {
                ShowWindowContextMenu(spt);
                ScheduleFoldCollapseIfIdle();
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            lbtnMovingWindow_ = false;
            lbtnScrollingBlank_ = false;
            lbtnDraggingScrollbar_ = false;
            lbtnItemDragPending_ = false;
            rbtnDown_ = false;
            rbtnScrolling_ = false;
            return 0;

        case WM_MOUSELEAVE:
            trackingMouseLeave_ = false;
            mouseInside_ = false;
            hoveredIndex_ = -1;
            if (!oleDragHovering_) {
                hoverChrome_.SetTarget(0.0);
                ScheduleFoldCollapseIfIdle();
            }
            RequestRepaint();
            return 0;

        case WM_KEYDOWN:
            switch (wParam) {
                case VK_RETURN:
                    if (selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(cfg_.items.size())) {
                        shell::LaunchGridItem(hwnd_, cfg_.items[static_cast<size_t>(selectedIndex_)]);
                    }
                    return 0;
                case VK_F2:
                    if (selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(cfg_.items.size())) {
                        BeginInlineRename(false, selectedIndex_);
                    }
                    return 0;
                case VK_DELETE:
                    if (selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(cfg_.items.size())) {
                        if (shell::DeleteOrRemoveItem(hwnd_, cfg_.items[static_cast<size_t>(selectedIndex_)])) {
                            cfg_.items.erase(cfg_.items.begin() + selectedIndex_);
                            selectedIndex_ = std::min(selectedIndex_, static_cast<int>(cfg_.items.size()) - 1);
                            SyncScrollGeometry();
                            if (manager_) manager_->SaveLayout();
                            RequestRepaint();
                        }
                    }
                    return 0;
                case VK_DOWN:
                    scroll_.AddWheelDelta(kRowStride);
                    RequestRepaint();
                    return 0;
                case VK_UP:
                    scroll_.AddWheelDelta(-kRowStride);
                    RequestRepaint();
                    return 0;
                case VK_NEXT:
                    scroll_.AddWheelDelta(kRowStride * kBaseRows);
                    RequestRepaint();
                    return 0;
                case VK_PRIOR:
                    scroll_.AddWheelDelta(-kRowStride * kBaseRows);
                    RequestRepaint();
                    return 0;
                case VK_HOME:
                    scroll_.ScrollTo(0.0, true);
                    RequestRepaint();
                    return 0;
                case VK_END:
                    scroll_.ScrollTo(scroll_.MaxScroll(), true);
                    RequestRepaint();
                    return 0;
                default:
                    break;
            }
            break;

        default:
            break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace deskgrid::ui
