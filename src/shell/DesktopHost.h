#pragma once

#include <windows.h>
#include <vector>

namespace deskgrid::shell {

enum class BackdropStyle : int {
    UltraClear = 0,     // Default: ultra-transparent crystal tint (~10% opacity), wallpaper clearly visible
    PureInvisible = 1,  // Near-0% opacity over wallpaper (faint outline only on hover)
    LightMist = 2,      // Soft translucent mist (~22% opacity)
    FrostedGlass = 3,   // Deeper frosted blur (~42% opacity)
};

// Finds the Windows Desktop host window (Progman on Win11 24H2/25H2 or WorkerW hosting SHELLDLL_DefView).
HWND FindDesktopHostWindow();

// Attaches a top-level DeskGrid window to the desktop layer:
// - Owned by DesktopHost (GWLP_HWNDPARENT) => stays visible on Win+D / Win+M, never minimized
// - Positioned at HWND_BOTTOM => sits strictly behind all normal app windows, right above desktop icons/wallpaper
bool AttachWindowToDesktop(HWND hwnd, bool alwaysOnTop);

// Enforces desktop-level Z-order inside WM_WINDOWPOSCHANGING while allowing sibling DeskGrid
// windows to stack naturally above one another without ever covering normal application windows.
void EnforceDesktopZOrder(HWND hwnd, WINDOWPOS* wp, const std::vector<HWND>& allGridHwnds, bool alwaysOnTop);

// Raises an actively expanding GridWindow strictly ABOVE all sibling DeskGrid windows
// while keeping it strictly BELOW all normal application windows (prevents underlying 1x1 tiles from poking through!).
void RaiseGridAboveSiblings(HWND hwnd, const std::vector<HWND>& allGridHwnds, bool alwaysOnTop);

// Applies Win11 rounded corners + frosted Acrylic / Blur glass backdrop.
// When fastMoving == true (during drag/spring-resize), uses lightweight blur/compositing to guarantee 144Hz zero lag.
void ApplyWindowVisualStyle(HWND hwnd, BackdropStyle style, bool darkMode, bool fastMoving);

} // namespace deskgrid::shell
