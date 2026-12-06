#pragma once

#include <windows.h>
#include <shellapi.h>

#include <memory>
#include <string>
#include <vector>

#include "shell/IconCache.h"
#include "ui/D2DResources.h"
#include "ui/DockWindow.h"
#include "ui/GridWindow.h"

namespace deskgrid::ui {

constexpr UINT WM_DESKGRID_TRAY = WM_APP + 201;
constexpr UINT WM_DESKGRID_NEW_WINDOW = WM_APP + 202;

// Single-process multi-window coordinator & system tray host.
// All data, vaults, and layout JSON live strictly next to the executable on E:\ (zero C:\ writes).
class AppManager {
public:
    AppManager();
    ~AppManager();

    bool Initialize(HINSTANCE hInst, const std::wstring& customDataDir = L"");
    void Shutdown();

    bool AnyAnimating() const;
    void StepAllWindows(double nowSec, double dtSec);
    void OnIdleTrim(bool deepTrimWorkingSet);

    GridWindow* CreateNewWindow(const std::wstring& title = L"", int x = -1, int y = -1);
    GridWindow* CreateNewWindowNear(HWND refHwnd);
    void RequestCloseWindow(GridWindow* win);
    void ShowAllWindows(bool show);
    void ReattachAllToDesktop();
    void HandleGpuDeviceLost();
    void SaveLayout();

    GridWindow* FindWindowByHwnd(HWND hwnd) const;
    std::vector<HWND> GetAllWindowHwnds() const;
    bool ExtractItemFromAnyWindow(HWND sourceHwnd, uint64_t runtimeId, shell::GridItem& outItem);
    bool HasDuplicateItem(const shell::GridItem& candidate) const;
    DockWindow* Dock() const { return dock_.get(); }

    // Exclusive 1x1 -> 4x4 expansion coordination (prevents accidental triggering of sibling 1x1 tiles!)
    bool CanHoverExpandGrid(const GridWindow* requester) const;
    void NotifyGridExpanding(GridWindow* requester, bool forceSwitch);
    void NotifyGridCollapsed(GridWindow* collapsed);

    std::wstring DataRootDir() const { return dataRootDir_; }
    std::wstring GetVaultDirForWindow(const std::string& windowId) const;
    HWND TrayHwnd() const { return trayHwnd_; }

private:
    static LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void CALLBACK WinEventCallback(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);

    LRESULT HandleTrayMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void ShowTrayContextMenu();
    void LoadLayoutOrCreateDefault();
    void SetupTrayIcon();
    void RemoveTrayIcon();
    static HICON CreateGridTrayIcon();

    bool IsAutoStartEnabled() const;
    void SetAutoStartEnabled(bool enable) const;
    void RestoreAllWindowsVaultToDesktop();
    std::string GenerateUniqueWindowId() const;

    HINSTANCE hInst_ = nullptr;
    HWND trayHwnd_ = nullptr;
    HICON trayIcon_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    HWINEVENTHOOK foregroundHook_ = nullptr;

    std::wstring dataRootDir_;
    D2DResources d2d_;
    shell::IconCache iconCache_{ 256 };
    std::vector<std::unique_ptr<GridWindow>> windows_;
    std::unique_ptr<DockWindow> dock_;
    bool quitting_ = false;

    static AppManager* s_instance_;
};

} // namespace deskgrid::ui
