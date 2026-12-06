#include "shell/DesktopHost.h"

#include <dwmapi.h>
#include <algorithm>

namespace deskgrid::shell {

namespace {

// Undocumented-but-standard Win10/Win11 DWM Accent API used by Windows Terminal & modern widgets
// so Acrylic frosted glass stays live even when the desktop widget is unfocused.
enum ACCENT_STATE : int {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
    ACCENT_ENABLE_HOSTBACKDROP = 5,
};

struct ACCENT_POLICY {
    ACCENT_STATE AccentState;
    DWORD AccentFlags;
    DWORD GradientColor; // AABBGGRR
    DWORD AnimationId;
};

struct WINDOWCOMPOSITIONATTRIBDATA {
    DWORD Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WINDOWCOMPOSITIONATTRIBDATA*);

SetWindowCompositionAttributeFn GetSetWCA() {
    static auto fn = reinterpret_cast<SetWindowCompositionAttributeFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    return fn;
}

struct FindDefViewCtx {
    HWND defView = nullptr;
    HWND host = nullptr;
};

BOOL CALLBACK EnumWindowsForDefView(HWND topHwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindDefViewCtx*>(lParam);
    HWND def = FindWindowExW(topHwnd, nullptr, L"SHELLDLL_DefView", nullptr);
    if (def) {
        ctx->defView = def;
        ctx->host = topHwnd;
        return FALSE;
    }
    return TRUE;
}

bool IsGridWindow(HWND h, const std::vector<HWND>& allGridHwnds) {
    return std::find(allGridHwnds.begin(), allGridHwnds.end(), h) != allGridHwnds.end();
}

} // namespace

HWND FindDesktopHostWindow() {
    HWND progman = FindWindowW(L"Progman", L"Program Manager");
    if (!progman) {
        progman = FindWindowW(L"Progman", nullptr);
    }

    // Fast path: Win11 24H2/25H2 (Build 26100/26200+) and default Win10 keep SHELLDLL_DefView under Progman.
    if (progman) {
        if (FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr)) {
            return progman;
        }
    }

    // Fallback: Wallpaper slideshow / Wallpaper Engine may have migrated SHELLDLL_DefView under a WorkerW.
    FindDefViewCtx ctx{};
    EnumWindows(EnumWindowsForDefView, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.host) {
        return ctx.host;
    }
    return progman;
}

bool AttachWindowToDesktop(HWND hwnd, bool alwaysOnTop) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    if (alwaysOnTop) {
        SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, 0);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return true;
    }

    // Remove TOPMOST first if previously pinned on top
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    HWND host = FindDesktopHostWindow();
    if (host && IsWindow(host)) {
        // Setting DesktopHost (Progman / WorkerW hosting SHELLDLL_DefView) as the window OWNER:
        // 1) Keeps our window strictly above the desktop wallpaper & SHELLDLL_DefView.
        // 2) Makes Windows automatically raise our window WITH the desktop on Win+D (Show Desktop),
        //    so it is NEVER minimized by Win+D or Win+M.
        // 3) Preserves full DirectComposition GPU rendering, Win11 Acrylic glass, and OLE Drag & Drop.
        SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(host));
    }

    // Place at HWND_BOTTOM: since Windows guarantees an owned window never drops below its owner,
    // HWND_BOTTOM places it immediately above the desktop icons and strictly below all normal app windows.
    SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return true;
}

void EnforceDesktopZOrder(HWND hwnd, WINDOWPOS* wp, const std::vector<HWND>& allGridHwnds, bool alwaysOnTop) {
    if (!wp || alwaysOnTop) return;
    if (wp->flags & SWP_NOZORDER) return;

    // Find the highest DeskGrid window currently in the non-topmost Z-order so clicking/expanding one 4x4 window
    // can raise it above sibling 1x1/4x4 windows while NEVER rising above any normal application window.
    HWND highestGrid = nullptr;
    for (HWND cur = GetTopWindow(nullptr); cur != nullptr; cur = GetWindow(cur, GW_HWNDNEXT)) {
        if ((GetWindowLongPtrW(cur, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) continue;
        if (IsGridWindow(cur, allGridHwnds) && IsWindowVisible(cur)) {
            highestGrid = cur;
            break;
        }
    }

    if (!highestGrid) {
        wp->hwndInsertAfter = HWND_BOTTOM;
        return;
    }

    if (highestGrid == hwnd) {
        // Already the highest DeskGrid window; verify the window above us isn't missing or let Z-order stay put
        // unless someone tried to push us to HWND_TOP over normal apps.
        if (wp->hwndInsertAfter == HWND_TOP || wp->hwndInsertAfter == HWND_TOPMOST) {
            HWND above = GetWindow(highestGrid, GW_HWNDPREV);
            if (above && !IsGridWindow(above, allGridHwnds)) {
                wp->hwndInsertAfter = above;
            } else {
                wp->hwndInsertAfter = HWND_BOTTOM;
            }
        }
        return;
    }

    HWND aboveHighest = GetWindow(highestGrid, GW_HWNDPREV);
    if (aboveHighest && IsWindow(aboveHighest)) {
        wp->hwndInsertAfter = aboveHighest;
    } else {
        wp->hwndInsertAfter = HWND_TOP;
    }
}

void RaiseGridAboveSiblings(HWND hwnd, const std::vector<HWND>& allGridHwnds, bool alwaysOnTop) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (alwaysOnTop) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }

    // Find the highest currently visible desktop-layer DeskGrid window in global Z-order
    HWND highestGrid = nullptr;
    for (HWND cur = GetTopWindow(nullptr); cur != nullptr; cur = GetWindow(cur, GW_HWNDNEXT)) {
        if ((GetWindowLongPtrW(cur, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) continue;
        if (IsGridWindow(cur, allGridHwnds) && IsWindowVisible(cur)) {
            highestGrid = cur;
            break;
        }
    }
    if (!highestGrid || highestGrid == hwnd) {
        return; // Already strictly above all sibling DeskGrid windows
    }

    HWND aboveHighest = GetWindow(highestGrid, GW_HWNDPREV);
    if (aboveHighest && IsWindow(aboveHighest)) {
        SetWindowPos(hwnd, aboveHighest, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        // No normal window above the DeskGrid group (e.g. Win+D desktop raised)
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void ApplyWindowVisualStyle(HWND hwnd, BackdropStyle style, bool darkMode, bool fastMoving) {
    if (!hwnd || !IsWindow(hwnd)) return;

    // 1. Native Windows 11 corner preference:
    // - PureInvisible disables DWM frame rounding/shadow so icons float cleanly on the wallpaper with zero box shadow.
    // - Other styles use crisp Win11 rounded corners (DWMWCP_ROUND = 2).
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    const int cornerPref = (style == BackdropStyle::PureInvisible) ? 1 /*DWMWCP_DONOTROUND*/ : 2 /*DWMWCP_ROUND*/;
    DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &cornerPref, sizeof(cornerPref));

    // Disable default Win11 thick system border color
    constexpr DWORD kDwmwaBorderColor = 34;
    const COLORREF noBorder = 0xFFFFFFFE; // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &noBorder, sizeof(noBorder));

    // Enable dark mode hint for native menus
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    const BOOL darkFlag = darkMode ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &darkFlag, sizeof(darkFlag));

    // Extend transparent glass sheet across entire client area
    MARGINS margins{ -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    // 2. Backdrop blur policy:
    // UltraClear & PureInvisible keep DWM accent disabled so DirectComposition renders crystal-clear
    // high-transparency glass with zero muddy gray tint blocking the wallpaper!
    auto setWca = GetSetWCA();
    if (!setWca) return;

    ACCENT_POLICY policy{};
    if (style == BackdropStyle::UltraClear || style == BackdropStyle::PureInvisible || style == BackdropStyle::LightMist) {
        policy.AccentState = ACCENT_DISABLED;
    } else if (fastMoving) {
        policy.AccentState = ACCENT_ENABLE_BLURBEHIND;
    } else {
        policy.AccentState = ACCENT_ENABLE_BLURBEHIND;
    }

    WINDOWCOMPOSITIONATTRIBDATA data{};
    data.Attrib = 19; // WCA_ACCENT_POLICY
    data.pvData = &policy;
    data.cbData = sizeof(policy);
    setWca(hwnd, &data);
}

} // namespace deskgrid::shell
