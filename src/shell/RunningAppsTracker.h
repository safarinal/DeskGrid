#pragma once

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "shell/ShellItemModel.h"

namespace deskgrid::shell {

struct RunningWindowInfo {
    HWND hwnd = nullptr;
    std::wstring title;
    bool minimized = false;
    bool foreground = false;
};

struct RunningAppGroup {
    std::string appKey;         // Stable lowercase identity key (normalized exe path or uwp:<aumid>)
    std::wstring displayName;   // Friendly application name (e.g. "Google Chrome", "文件资源管理器")
    std::wstring exePath;       // Normalized executable full path (if available)
    std::wstring exeStemLower;  // Lowercase filename stem (e.g. "chrome", "wechat") for launcher-stub matching
    std::wstring aumid;         // UWP AppUserModelID if packaged app (for shell:AppsFolder\<aumid> icon & launch)
    bool isUwp = false;
    bool hasForeground = false;
    bool allMinimized = false;
    int launchOrder = 0;        // Monotonic order so Dock icons never jump around on Alt-Tab
    std::vector<RunningWindowInfo> windows;

    HWND PrimaryHwnd() const noexcept {
        return windows.empty() ? nullptr : windows.front().hwnd;
    }
};

// Lightweight, 100% event-driven Windows running-application tracker (0% idle CPU).
// - Uses WinEvent hooks to detect window open/close/show/hide/cloak/minimize/foreground/title changes.
// - Strictly filters DWM-cloaked UWP ghosts, tool windows, owned popups, shell chrome, and DeskGrid itself.
// - Retains minimized windows so clicking the Dock icon restores them smoothly (while Windows Taskbar keeps native state).
class RunningAppsTracker {
public:
    RunningAppsTracker();
    ~RunningAppsTracker();

    // Starts WinEvent hooks and notifies onChange whenever running-app list or foreground state changes.
    void Start(std::function<void()> onChange);
    void Stop();

    // Refreshes the grouped snapshot of taskbar-eligible running windows.
    // Returns true if the visible app groups, window list, minimized state, or foreground highlight changed.
    bool Refresh();

    const std::vector<RunningAppGroup>& Groups() const noexcept { return groups_; }
    HWND LastExternalForegroundHwnd() const noexcept { return lastExternalForeground_; }

    // Official ITaskbarList::DeleteTab / AddTab taskbar deduplication:
    // Hides duplicate Windows Taskbar buttons for windows currently shown in our Dock,
    // while keeping Start menu, Date/Time, System Tray, and Alt+Tab 100% untouched.
    // Guarantees automatic AddTab restoration on disable, Stop(), or app shutdown.
    void SetSuppressTaskbarDuplicates(bool suppress);
    bool IsSuppressingTaskbarDuplicates() const noexcept { return suppressTaskbarDuplicates_; }
    // Returns true if any newly-seen window was suppressed (caller may run a single one-shot reconfirm for Win11 XAML taskbar).
    bool SyncTaskbarSuppression(bool forceReapply = false);
    void RestoreAllTaskbarTabs();
    void OnTaskbarRecreated();

    // Resolves canonical matching key(s) for a pinned GridItem (.lnk / .exe / UWP shortcut), cached for O(1) lookup.
    struct PinnedMatchKeys {
        std::string exactAppKey;       // Exact lowercase exe path or uwp:<aumid>
        std::wstring stemLower;        // Fallback lowercase exe stem (e.g. "pycharm64" / "discord")
        bool validApp = false;
    };
    const PinnedMatchKeys& GetPinnedMatchKeys(const GridItem& item);
    void ClearPinnedKeyCache();

    // Matches a pinned item against current running groups (returns index in Groups() or -1).
    int MatchPinnedToRunningGroup(const GridItem& item, const std::vector<bool>& alreadyClaimed);

    // Classic macOS Dock window-control actions:
    static void ActivateOrCycleGroup(const RunningAppGroup& group, HWND lastExternalForeground);
    static void ActivateSpecificWindow(HWND hwnd);
    static void CloseGroupWindows(const RunningAppGroup& group);
    static bool LaunchNewInstance(const RunningAppGroup& group);

    // Creates a clean pinned GridItem representing an unpinned running app ("固定到常用栏").
    static std::optional<GridItem> CreatePinnedItemForGroup(const RunningAppGroup& group);

private:
    static void CALLBACK WinEventProc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG idObject,
        LONG idChild,
        DWORD dwEventThread,
        DWORD dwmsEventTime);

    static bool IsTaskbarEligibleWindow(HWND hwnd);
    static bool QueryProcessInfoForWindow(HWND hwnd, std::wstring& outExePath, std::wstring& outAumid, bool& outIsUwp);
    std::wstring ResolveFriendlyName(const std::string& appKey, const std::wstring& exePath, const std::wstring& aumid, const std::wstring& fallbackTitle);
    bool EnsureTaskbarList();

    static RunningAppsTracker* s_instance_;

    struct SuppressedTabState {
        bool lastMinimized = false;
        bool lastForeground = false;
        ULONGLONG lastDeleteTickMs = 0;
    };

    std::function<void()> onChange_;
    std::vector<HWINEVENTHOOK> hooks_;
    HWND lastExternalForeground_ = nullptr;
    DWORD ownPid_ = 0;

    bool suppressTaskbarDuplicates_ = false;
    Microsoft::WRL::ComPtr<ITaskbarList> taskbarList_;
    std::unordered_map<HWND, SuppressedTabState> suppressedTabs_;

    int nextLaunchOrder_ = 1;
    std::unordered_map<std::string, int> launchOrderByKey_;
    std::unordered_map<std::string, std::wstring> friendlyNameCache_;
    std::unordered_map<std::string, PinnedMatchKeys> pinnedKeyCache_;
    std::vector<RunningAppGroup> groups_;
};

} // namespace deskgrid::shell
