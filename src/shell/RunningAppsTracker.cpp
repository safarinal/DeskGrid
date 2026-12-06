#include "shell/RunningAppsTracker.h"
#include "util/WinUtil.h"

#include <dwmapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <unordered_set>

#pragma comment(lib, "version.lib")

namespace deskgrid::shell {

using Microsoft::WRL::ComPtr;

RunningAppsTracker* RunningAppsTracker::s_instance_ = nullptr;

namespace {

std::wstring ToLowerCopy(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

std::string NormalizeExeKey(const std::wstring& path) {
    if (path.empty()) return {};
    std::wstring low = ToLowerCopy(path);
    std::replace(low.begin(), low.end(), L'/', L'\\');
    while (low.size() > 3 && low.back() == L'\\') low.pop_back();
    return "exe:" + util::WideToUtf8(low);
}

std::string NormalizeUwpKey(const std::wstring& aumid) {
    if (aumid.empty()) return {};
    return "uwp:" + util::WideToUtf8(ToLowerCopy(aumid));
}

std::wstring GetFileStemLower(const std::wstring& path) {
    if (path.empty()) return {};
    std::filesystem::path p(path);
    return ToLowerCopy(p.stem().wstring());
}

std::wstring GetWindowTitleText(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    if (copied <= 0) return {};
    buf.resize(static_cast<size_t>(copied));
    return buf;
}

bool QueryProcessImagePath(DWORD pid, std::wstring& outPath) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    wchar_t buf[MAX_PATH * 4]{};
    DWORD sz = static_cast<DWORD>(std::size(buf));
    bool ok = QueryFullProcessImageNameW(hProc, 0, buf, &sz) != FALSE && sz > 0;
    CloseHandle(hProc);
    if (ok) {
        outPath.assign(buf, sz);
    }
    return ok;
}

bool QueryProcessAumid(DWORD pid, std::wstring& outAumid) {
    using GetAppUserModelIdFn = LONG(WINAPI*)(HANDLE, UINT32*, PWSTR);
    static GetAppUserModelIdFn fn = []() -> GetAppUserModelIdFn {
        HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
        return hK32 ? reinterpret_cast<GetAppUserModelIdFn>(GetProcAddress(hK32, "GetApplicationUserModelId")) : nullptr;
    }();
    if (!fn) return false;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    UINT32 len = 256;
    std::wstring buf(len, L'\0');
    LONG res = fn(hProc, &len, buf.data());
    if (res == ERROR_INSUFFICIENT_BUFFER && len > 0 && len < 1024) {
        buf.resize(len);
        res = fn(hProc, &len, buf.data());
    }
    CloseHandle(hProc);
    if (res == ERROR_SUCCESS && len > 1) {
        if (!buf.empty() && buf.back() == L'\0') {
            buf.resize(wcslen(buf.c_str()));
        }
        outAumid = std::move(buf);
        return !outAumid.empty();
    }
    return false;
}

struct FindCoreWindowCtx {
    DWORD hostPid = 0;
    DWORD childPid = 0;
    HWND childHwnd = nullptr;
};

BOOL CALLBACK FindUwpChildProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindCoreWindowCtx*>(lParam);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0 && pid != ctx->hostPid) {
        ctx->childPid = pid;
        ctx->childHwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

std::wstring QueryPeFileDescription(const std::wstring& exePath) {
    if (exePath.empty()) return {};
    DWORD dummy = 0;
    DWORD verSize = GetFileVersionInfoSizeW(exePath.c_str(), &dummy);
    if (verSize == 0 || verSize > 2 * 1024 * 1024) return {};

    std::vector<uint8_t> verData(verSize);
    if (!GetFileVersionInfoW(exePath.c_str(), 0, verSize, verData.data())) {
        return {};
    }

    struct LangCodePage { WORD lang; WORD codePage; };
    LangCodePage* trans = nullptr;
    UINT transLen = 0;
    std::vector<std::wstring> prefixes;
    if (VerQueryValueW(verData.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&trans), &transLen) &&
        trans && transLen >= sizeof(LangCodePage)) {
        const UINT count = transLen / sizeof(LangCodePage);
        for (UINT i = 0; i < count && i < 4; ++i) {
            wchar_t pfx[64]{};
            swprintf_s(pfx, L"\\StringFileInfo\\%04x%04x\\", trans[i].lang, trans[i].codePage);
            prefixes.push_back(pfx);
        }
    }
    prefixes.push_back(L"\\StringFileInfo\\040904b0\\");
    prefixes.push_back(L"\\StringFileInfo\\080404b0\\");

    auto tryField = [&](const wchar_t* field) -> std::wstring {
        for (const auto& pfx : prefixes) {
            std::wstring query = pfx + field;
            wchar_t* val = nullptr;
            UINT valLen = 0;
            if (VerQueryValueW(verData.data(), query.c_str(), reinterpret_cast<void**>(&val), &valLen) && val && valLen > 1) {
                std::wstring s(val);
                // Trim whitespace
                while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
                while (!s.empty() && iswspace(s.back())) s.pop_back();
                if (!s.empty()) return s;
            }
        }
        return {};
    };

    std::wstring desc = tryField(L"FileDescription");
    if (!desc.empty() && _wcsicmp(desc.c_str(), L"Application") != 0 && desc.size() <= 40) {
        return desc;
    }
    std::wstring prod = tryField(L"ProductName");
    if (!prod.empty() && _wcsicmp(prod.c_str(), L"Operating System") != 0 && prod.size() <= 40) {
        return prod;
    }
    return {};
}

bool IsIgnoredSystemShellClass(const wchar_t* cls) {
    if (!cls || cls[0] == L'\0') return true;
    static constexpr const wchar_t* kIgnored[] = {
        L"Progman",
        L"WorkerW",
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
        L"Windows.UI.Core.CoreWindow",
        L"ApplicationManager_DesktopShellWindow",
        L"EdgeUiInputTopWndClass",
        L"NativeHWNDHost",
        L"ForegroundStaging",
        L"MultitaskingViewFrame",
        L"Xaml_WindowedPopupClass",
        L"DeskGrid_4x4_WindowClass",
        L"DeskGrid_MacDock_WindowClass",
        L"DeskGrid_TrayHost_Class",
    };
    for (const wchar_t* name : kIgnored) {
        if (_wcsicmp(cls, name) == 0) return true;
    }
    return false;
}

bool IsGenericHostStem(const std::wstring& stemLower) {
    return stemLower.empty()
        || stemLower == L"applicationframehost"
        || stemLower == L"rundll32"
        || stemLower == L"dllhost"
        || stemLower == L"conhost"
        || stemLower == L"cmd"
        || stemLower == L"powershell"
        || stemLower == L"pwsh"
        || stemLower == L"update"
        || stemLower == L"launcher"
        || stemLower == L"javaw"
        || stemLower == L"python"
        || stemLower == L"pythonw"
        || stemLower == L"explorer";
}

} // namespace

RunningAppsTracker::RunningAppsTracker()
    : ownPid_(GetCurrentProcessId())
{
}

RunningAppsTracker::~RunningAppsTracker() {
    Stop();
}

void RunningAppsTracker::Start(std::function<void()> onChange) {
    Stop();
    onChange_ = std::move(onChange);
    s_instance_ = this;

    auto addHook = [&](DWORD evMin, DWORD evMax) {
        HWINEVENTHOOK h = SetWinEventHook(
            evMin, evMax, nullptr, &RunningAppsTracker::WinEventProc,
            0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (h) hooks_.push_back(h);
    };

    // Event-driven hooks -> 0.00% idle CPU when no window state changes!
    addHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
    addHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
    addHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE);
    addHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE);
    addHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);

    // Seed current foreground window if external
    HWND fg = GetForegroundWindow();
    if (fg && IsTaskbarEligibleWindow(fg)) {
        lastExternalForeground_ = fg;
    }
    Refresh();
    if (suppressTaskbarDuplicates_) {
        SyncTaskbarSuppression(true);
    }
}

void RunningAppsTracker::Stop() {
    RestoreAllTaskbarTabs();
    taskbarList_.Reset();
    for (HWINEVENTHOOK h : hooks_) {
        if (h) UnhookWinEvent(h);
    }
    hooks_.clear();
    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
    onChange_ = nullptr;
}

bool RunningAppsTracker::EnsureTaskbarList() {
    if (taskbarList_) return true;
    // Fast check: ITaskbarList::HrInit requires Explorer's Shell_TrayWnd on this desktop
    if (!FindWindowW(L"Shell_TrayWnd", nullptr)) {
        return false;
    }
    ComPtr<ITaskbarList> list;
    if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list))) || !list) {
        return false;
    }
    if (FAILED(list->HrInit())) {
        return false;
    }
    taskbarList_ = std::move(list);
    return true;
}

void RunningAppsTracker::SetSuppressTaskbarDuplicates(bool suppress) {
    if (suppressTaskbarDuplicates_ == suppress) {
        if (suppress) SyncTaskbarSuppression(false);
        return;
    }
    suppressTaskbarDuplicates_ = suppress;
    if (suppress) {
        SyncTaskbarSuppression(true);
    } else {
        RestoreAllTaskbarTabs();
    }
}

bool RunningAppsTracker::SyncTaskbarSuppression(bool forceReapply) {
    if (!suppressTaskbarDuplicates_) {
        RestoreAllTaskbarTabs();
        return false;
    }
    if (!EnsureTaskbarList()) {
        return false;
    }

    const ULONGLONG nowTick = GetTickCount64();
    std::unordered_set<HWND> desired;
    desired.reserve(groups_.size() * 2);
    bool sawNewWindow = false;

    for (const auto& g : groups_) {
        for (const auto& w : g.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd)) continue;
            desired.insert(w.hwnd);

            auto it = suppressedTabs_.find(w.hwnd);
            const bool isNew = (it == suppressedTabs_.end());
            const bool stateChanged = !isNew && (it->second.lastMinimized != w.minimized || it->second.lastForeground != w.foreground);
            const bool cooldownElapsed = isNew || (nowTick - it->second.lastDeleteTickMs >= 200);

            if (isNew || forceReapply || (stateChanged && cooldownElapsed)) {
                taskbarList_->DeleteTab(w.hwnd);
                suppressedTabs_[w.hwnd] = SuppressedTabState{ w.minimized, w.foreground, nowTick };
                if (isNew) sawNewWindow = true;
            } else {
                it->second.lastMinimized = w.minimized;
                it->second.lastForeground = w.foreground;
            }
        }
    }

    // Restore taskbar button for any still-alive HWND that left our Dock tracking list
    for (auto it = suppressedTabs_.begin(); it != suppressedTabs_.end(); ) {
        if (desired.find(it->first) == desired.end()) {
            if (it->first && IsWindow(it->first)) {
                taskbarList_->AddTab(it->first);
            }
            it = suppressedTabs_.erase(it);
        } else {
            ++it;
        }
    }
    return sawNewWindow;
}

void RunningAppsTracker::RestoreAllTaskbarTabs() {
    if (suppressedTabs_.empty()) return;
    if (EnsureTaskbarList()) {
        for (const auto& kv : suppressedTabs_) {
            if (kv.first && IsWindow(kv.first)) {
                taskbarList_->AddTab(kv.first);
            }
        }
    }
    suppressedTabs_.clear();
}

void RunningAppsTracker::OnTaskbarRecreated() {
    taskbarList_.Reset();
    suppressedTabs_.clear();
    if (suppressTaskbarDuplicates_) {
        Refresh();
        SyncTaskbarSuppression(true);
    }
}

void CALLBACK RunningAppsTracker::WinEventProc(
    HWINEVENTHOOK,
    DWORD event,
    HWND hwnd,
    LONG idObject,
    LONG idChild,
    DWORD,
    DWORD)
{
    if (!s_instance_ || !hwnd) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;

    auto isTrackedHwnd = [&](HWND target) -> bool {
        for (const auto& g : s_instance_->groups_) {
            for (const auto& w : g.windows) {
                if (w.hwnd == target) return true;
            }
        }
        return false;
    };

    // For EVENT_OBJECT_DESTROY (out-of-context), the HWND is often already destroyed so
    // GetWindowThreadProcessId returns 0. Match directly against tracked HWNDs first!
    if (event == EVENT_OBJECT_DESTROY) {
        if (isTrackedHwnd(hwnd) && s_instance_->onChange_) {
            s_instance_->onChange_();
        }
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == s_instance_->ownPid_) return;

    if (event == EVENT_SYSTEM_FOREGROUND) {
        s_instance_->lastExternalForeground_ = IsTaskbarEligibleWindow(hwnd) ? hwnd : nullptr;
        if (s_instance_->onChange_) s_instance_->onChange_();
        return;
    }

    // For NAMECHANGE, only notify if this HWND is already one of our tracked windows (avoids noisy background churn)
    if (event == EVENT_OBJECT_NAMECHANGE && !isTrackedHwnd(hwnd)) {
        return;
    }

    if (s_instance_->onChange_) {
        s_instance_->onChange_();
    }
}

bool RunningAppsTracker::IsTaskbarEligibleWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return false;

    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) <= 0) return false;
    if (IsIgnoredSystemShellClass(cls)) return false;

    // Filter out DWM-cloaked windows (suspended Win11 UWP apps, Search/Widgets, other Virtual Desktops)
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (style & WS_CHILD) return false;

    const bool forceAppWindow = (exStyle & WS_EX_APPWINDOW) != 0;
    if (!forceAppWindow) {
        if (exStyle & WS_EX_TOOLWINDOW) return false;
        if (exStyle & WS_EX_NOACTIVATE) return false;
        // Owned popups / modal dialogs do not get their own taskbar button
        if (GetWindow(hwnd, GW_OWNER) != nullptr) return false;
    }

    // Reject invisible 0x0 helper windows unless legitimately minimized (IsIconic)
    if (!IsIconic(hwnd)) {
        RECT rc{};
        if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) <= 1 || (rc.bottom - rc.top) <= 1) {
            return false;
        }
    }

    // ApplicationFrameWindow without an active child UWP process is a ghost frame -> skip!
    if (_wcsicmp(cls, L"ApplicationFrameWindow") == 0) {
        FindCoreWindowCtx ctx{ pid, 0, nullptr };
        EnumChildWindows(hwnd, &FindUwpChildProc, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.childPid == 0) return false;
    }

    return true;
}

bool RunningAppsTracker::QueryProcessInfoForWindow(HWND hwnd, std::wstring& outExePath, std::wstring& outAumid, bool& outIsUwp) {
    outExePath.clear();
    outAumid.clear();
    outIsUwp = false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return false;

    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));

    DWORD effectivePid = pid;
    if (_wcsicmp(cls, L"ApplicationFrameWindow") == 0) {
        FindCoreWindowCtx ctx{ pid, 0, nullptr };
        EnumChildWindows(hwnd, &FindUwpChildProc, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.childPid != 0) {
            effectivePid = ctx.childPid;
            outIsUwp = true;
        }
    }

    QueryProcessImagePath(effectivePid, outExePath);
    if (QueryProcessAumid(effectivePid, outAumid) && !outAumid.empty()) {
        outIsUwp = true;
    }
    return !outExePath.empty() || !outAumid.empty();
}

std::wstring RunningAppsTracker::ResolveFriendlyName(
    const std::string& appKey,
    const std::wstring& exePath,
    const std::wstring& aumid,
    const std::wstring& fallbackTitle)
{
    auto it = friendlyNameCache_.find(appKey);
    if (it != friendlyNameCache_.end() && !it->second.empty()) {
        return it->second;
    }

    std::wstring name;
    // 1. Packaged / UWP app display name via shell:AppsFolder\<AUMID>
    if (!aumid.empty()) {
        std::wstring parse = L"shell:AppsFolder\\" + aumid;
        ComPtr<IShellItem> sh;
        if (SUCCEEDED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&sh))) && sh) {
            PWSTR disp = nullptr;
            if (SUCCEEDED(sh->GetDisplayName(SIGDN_NORMALDISPLAY, &disp)) && disp) {
                name = disp;
                CoTaskMemFree(disp);
            }
        }
    }

    // 2. Special friendly name for Windows Explorer
    if (name.empty() && !exePath.empty()) {
        std::wstring stem = GetFileStemLower(exePath);
        if (stem == L"explorer") {
            name = L"文件资源管理器";
        } else {
            name = QueryPeFileDescription(exePath);
            if (name.empty()) {
                name = std::filesystem::path(exePath).stem().wstring();
            }
        }
    }

    // 3. Last-resort window title
    if (name.empty()) {
        name = fallbackTitle.empty() ? L"运行中的应用" : fallbackTitle;
    }

    if (friendlyNameCache_.size() > 256) {
        friendlyNameCache_.clear();
    }
    friendlyNameCache_[appKey] = name;
    return name;
}

bool RunningAppsTracker::Refresh() {
    HWND fg = GetForegroundWindow();
    if (fg) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != ownPid_) {
            lastExternalForeground_ = IsTaskbarEligibleWindow(fg) ? fg : nullptr;
        }
    }
    if (lastExternalForeground_ && !IsWindow(lastExternalForeground_)) {
        lastExternalForeground_ = nullptr;
    }

    struct EnumCtx {
        RunningAppsTracker* self;
        HWND activeFg;
        std::unordered_map<std::string, RunningAppGroup> byKey;
    } ctx{ this, lastExternalForeground_, {} };

    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* c = reinterpret_cast<EnumCtx*>(lParam);
        if (!IsTaskbarEligibleWindow(hwnd)) return TRUE;

        std::wstring exePath;
        std::wstring aumid;
        bool isUwp = false;
        if (!QueryProcessInfoForWindow(hwnd, exePath, aumid, isUwp)) {
            return TRUE;
        }

        // Ignore explorer windows that aren't File Explorer (e.g. stray desktop frames)
        const std::wstring stemLower = GetFileStemLower(exePath);
        if (stemLower == L"explorer") {
            wchar_t cls[64]{};
            GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
            if (_wcsicmp(cls, L"CabinetWClass") != 0 && _wcsicmp(cls, L"ExploreWClass") != 0) {
                return TRUE;
            }
        }

        std::string key = !aumid.empty() ? NormalizeUwpKey(aumid) : NormalizeExeKey(exePath);
        if (key.empty()) return TRUE;

        std::wstring title = GetWindowTitleText(hwnd);
        if (title.empty()) {
            title = !exePath.empty() ? std::filesystem::path(exePath).stem().wstring() : L"应用窗口";
        }

        auto& grp = c->byKey[key];
        if (grp.appKey.empty()) {
            grp.appKey = key;
            grp.exePath = exePath;
            grp.exeStemLower = stemLower;
            grp.aumid = aumid;
            grp.isUwp = isUwp;
            grp.displayName = c->self->ResolveFriendlyName(key, exePath, aumid, title);
            auto ordIt = c->self->launchOrderByKey_.find(key);
            if (ordIt == c->self->launchOrderByKey_.end()) {
                int ord = c->self->nextLaunchOrder_++;
                c->self->launchOrderByKey_[key] = ord;
                grp.launchOrder = ord;
            } else {
                grp.launchOrder = ordIt->second;
            }
        }

        const bool isMin = IsIconic(hwnd) != FALSE;
        const bool isFg = (hwnd == c->activeFg) && !isMin;
        if (isFg) grp.hasForeground = true;
        grp.windows.push_back(RunningWindowInfo{ hwnd, std::move(title), isMin, isFg });
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    std::vector<RunningAppGroup> nextGroups;
    nextGroups.reserve(ctx.byKey.size());
    for (auto& kv : ctx.byKey) {
        auto& g = kv.second;
        bool allMin = !g.windows.empty();
        for (const auto& w : g.windows) {
            if (!w.minimized) {
                allMin = false;
                break;
            }
        }
        g.allMinimized = allMin;
        nextGroups.push_back(std::move(g));
    }

    // Preserve stable launch order so Dock icons stay rock-steady and never shuffle around!
    std::sort(nextGroups.begin(), nextGroups.end(), [](const RunningAppGroup& a, const RunningAppGroup& b) {
        return a.launchOrder < b.launchOrder;
    });

    // Clean launchOrder entries for closed apps so re-opening later appends cleanly to the right
    for (auto it = launchOrderByKey_.begin(); it != launchOrderByKey_.end(); ) {
        if (ctx.byKey.find(it->first) == ctx.byKey.end()) {
            it = launchOrderByKey_.erase(it);
        } else {
            ++it;
        }
    }

    // Diff against previous snapshot so unchanged refreshes cause zero repaints!
    auto sameSnapshot = [&]() -> bool {
        if (nextGroups.size() != groups_.size()) return false;
        for (size_t i = 0; i < nextGroups.size(); ++i) {
            const auto& a = nextGroups[i];
            const auto& b = groups_[i];
            if (a.appKey != b.appKey || a.hasForeground != b.hasForeground ||
                a.allMinimized != b.allMinimized || a.windows.size() != b.windows.size()) {
                return false;
            }
            for (size_t j = 0; j < a.windows.size(); ++j) {
                if (a.windows[j].hwnd != b.windows[j].hwnd ||
                    a.windows[j].minimized != b.windows[j].minimized ||
                    a.windows[j].title != b.windows[j].title) {
                    return false;
                }
            }
        }
        return true;
    };

    const bool changed = !sameSnapshot();
    groups_ = std::move(nextGroups);
    return changed;
}

const RunningAppsTracker::PinnedMatchKeys& RunningAppsTracker::GetPinnedMatchKeys(const GridItem& item) {
    const std::string ckey = item.CacheKey();
    auto it = pinnedKeyCache_.find(ckey);
    if (it != pinnedKeyCache_.end()) {
        return it->second;
    }

    PinnedMatchKeys info{};
    if (item.isVirtual && !item.pidlBase64.empty()) {
        if (PIDLIST_ABSOLUTE pidl = ResolveItemPidl(item)) {
            ComPtr<IShellItem2> sh2;
            if (SUCCEEDED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&sh2))) && sh2) {
                PWSTR aumid = nullptr;
                if (SUCCEEDED(sh2->GetString(PKEY_AppUserModel_ID, &aumid)) && aumid && aumid[0] != L'\0') {
                    info.exactAppKey = NormalizeUwpKey(aumid);
                    info.validApp = true;
                    CoTaskMemFree(aumid);
                } else if (aumid) {
                    CoTaskMemFree(aumid);
                }
            }
            ILFree(pidl);
        }
    } else if (!item.filePath.empty()) {
        std::filesystem::path fp(item.filePath);
        std::wstring ext = ToLowerCopy(fp.extension().wstring());

        if (ext == L".exe") {
            info.exactAppKey = NormalizeExeKey(item.filePath);
            info.stemLower = GetFileStemLower(item.filePath);
            info.validApp = true;
        } else if (ext == L".lnk") {
            ComPtr<IShellLinkW> link;
            if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && link) {
                ComPtr<IPersistFile> pf;
                if (SUCCEEDED(link.As(&pf)) && pf && SUCCEEDED(pf->Load(item.filePath.c_str(), STGM_READ))) {
                    // 1. Check UWP / Packaged App AUMID stored on the shortcut's PropertyStore
                    ComPtr<IPropertyStore> propStore;
                    if (SUCCEEDED(link.As(&propStore)) && propStore) {
                        PROPVARIANT pv{};
                        PropVariantInit(&pv);
                        if (SUCCEEDED(propStore->GetValue(PKEY_AppUserModel_ID, &pv))) {
                            if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0] != L'\0') {
                                info.exactAppKey = NormalizeUwpKey(pv.pwszVal);
                                info.validApp = true;
                            }
                            PropVariantClear(&pv);
                        }
                    }

                    // 2. Resolve standard Win32 target .exe path (without triggering broken-link search!)
                    if (!info.validApp) {
                        wchar_t targetPath[MAX_PATH * 2]{};
                        if (SUCCEEDED(link->GetPath(targetPath, static_cast<int>(std::size(targetPath)), nullptr, SLGP_RAWPATH)) &&
                            targetPath[0] != L'\0') {
                            wchar_t expanded[MAX_PATH * 4]{};
                            DWORD n = ExpandEnvironmentStringsW(targetPath, expanded, static_cast<DWORD>(std::size(expanded)));
                            std::wstring resolved = (n > 0 && n < std::size(expanded)) ? expanded : targetPath;
                            std::wstring targetExt = ToLowerCopy(std::filesystem::path(resolved).extension().wstring());
                            if (targetExt == L".exe") {
                                info.exactAppKey = NormalizeExeKey(resolved);
                                info.stemLower = GetFileStemLower(resolved);
                                info.validApp = true;

                                // Handle Squirrel/Electron launcher stubs like "Update.exe --processStart Discord.exe"
                                if (info.stemLower == L"update" || info.stemLower == L"launcher") {
                                    wchar_t args[512]{};
                                    if (SUCCEEDED(link->GetArguments(args, static_cast<int>(std::size(args)))) && args[0] != L'\0') {
                                        std::wstring argLow = ToLowerCopy(args);
                                        size_t pos = argLow.find(L".exe");
                                        if (pos != std::wstring::npos) {
                                            size_t start = pos;
                                            while (start > 0 && argLow[start - 1] != L' ' && argLow[start - 1] != L'"' &&
                                                   argLow[start - 1] != L'\\' && argLow[start - 1] != L'=') {
                                                --start;
                                            }
                                            std::wstring realStem = argLow.substr(start, pos - start);
                                            if (!realStem.empty()) {
                                                info.stemLower = realStem;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if (pinnedKeyCache_.size() > 256) {
        pinnedKeyCache_.clear();
    }
    return pinnedKeyCache_.emplace(ckey, std::move(info)).first->second;
}

void RunningAppsTracker::ClearPinnedKeyCache() {
    pinnedKeyCache_.clear();
}

int RunningAppsTracker::MatchPinnedToRunningGroup(const GridItem& item, const std::vector<bool>& alreadyClaimed) {
    const auto& keys = GetPinnedMatchKeys(item);
    if (!keys.validApp) return -1;

    // Pass 1: Exact canonical exe path or exact UWP AUMID match
    if (!keys.exactAppKey.empty()) {
        for (int i = 0; i < static_cast<int>(groups_.size()); ++i) {
            if (i < static_cast<int>(alreadyClaimed.size()) && alreadyClaimed[static_cast<size_t>(i)]) continue;
            if (groups_[static_cast<size_t>(i)].appKey == keys.exactAppKey) {
                return i;
            }
        }
    }

    // Pass 2: Safe non-generic executable stem match (handles versioned install paths & Squirrel stubs)
    if (!IsGenericHostStem(keys.stemLower)) {
        for (int i = 0; i < static_cast<int>(groups_.size()); ++i) {
            if (i < static_cast<int>(alreadyClaimed.size()) && alreadyClaimed[static_cast<size_t>(i)]) continue;
            const auto& g = groups_[static_cast<size_t>(i)];
            if (!g.exeStemLower.empty() && g.exeStemLower == keys.stemLower) {
                return i;
            }
        }
    }

    return -1;
}

void RunningAppsTracker::ActivateSpecificWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;

    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    } else if (!IsWindowVisible(hwnd)) {
        ShowWindow(hwnd, SW_SHOW);
    }

    HWND curFg = GetForegroundWindow();
    DWORD curThread = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
    DWORD targetThread = GetWindowThreadProcessId(hwnd, nullptr);
    DWORD myThread = GetCurrentThreadId();

    bool attachedCur = false;
    bool attachedTarget = false;
    if (curThread && curThread != myThread) {
        attachedCur = AttachThreadInput(myThread, curThread, TRUE) != FALSE;
    }
    if (targetThread && targetThread != myThread && targetThread != curThread) {
        attachedTarget = AttachThreadInput(myThread, targetThread, TRUE) != FALSE;
    }

    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);

    if (attachedTarget) AttachThreadInput(myThread, targetThread, FALSE);
    if (attachedCur) AttachThreadInput(myThread, curThread, FALSE);
}

void RunningAppsTracker::ActivateOrCycleGroup(const RunningAppGroup& group, HWND lastExternalForeground) {
    if (group.windows.empty()) return;

    if (group.windows.size() == 1) {
        const auto& w = group.windows.front();
        if (!IsWindow(w.hwnd)) return;
        if (IsIconic(w.hwnd)) {
            ActivateSpecificWindow(w.hwnd);
        } else if (w.hwnd == lastExternalForeground || w.hwnd == GetForegroundWindow()) {
            // Classic macOS/Windows toggle: clicking the already-active single window minimizes it cleanly to Taskbar!
            ShowWindow(w.hwnd, SW_MINIMIZE);
        } else {
            ActivateSpecificWindow(w.hwnd);
        }
        return;
    }

    // Multi-window app: if one of its windows is active, cycle smoothly to the next window;
    // otherwise activate its top-most / first window!
    int activeIdx = -1;
    HWND fgNow = GetForegroundWindow();
    for (int i = 0; i < static_cast<int>(group.windows.size()); ++i) {
        HWND h = group.windows[static_cast<size_t>(i)].hwnd;
        if (!IsIconic(h) && (h == lastExternalForeground || h == fgNow)) {
            activeIdx = i;
            break;
        }
    }

    const int nextIdx = (activeIdx >= 0)
        ? ((activeIdx + 1) % static_cast<int>(group.windows.size()))
        : 0;
    ActivateSpecificWindow(group.windows[static_cast<size_t>(nextIdx)].hwnd);
}

void RunningAppsTracker::CloseGroupWindows(const RunningAppGroup& group) {
    for (const auto& w : group.windows) {
        if (w.hwnd && IsWindow(w.hwnd)) {
            PostMessageW(w.hwnd, WM_CLOSE, 0, 0);
        }
    }
}

bool RunningAppsTracker::LaunchNewInstance(const RunningAppGroup& group) {
    if (!group.aumid.empty()) {
        std::wstring target = L"shell:AppsFolder\\" + group.aumid;
        HINSTANCE h = ShellExecuteW(nullptr, L"open", L"explorer.exe", target.c_str(), nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(h) > 32;
    }
    if (!group.exePath.empty()) {
        HINSTANCE h = ShellExecuteW(nullptr, L"open", group.exePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(h) > 32;
    }
    return false;
}

std::optional<GridItem> RunningAppsTracker::CreatePinnedItemForGroup(const RunningAppGroup& group) {
    // Packaged / UWP app -> resolve PIDL of shell:AppsFolder\<AUMID> as virtual shell item (clean, zero extra files!)
    if (!group.aumid.empty()) {
        std::wstring parse = L"shell:AppsFolder\\" + group.aumid;
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(parse.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            auto item = CreateItemFromPidl(pidl, L"", false, nullptr);
            ILFree(pidl);
            if (item) {
                if (!group.displayName.empty()) item->displayName = group.displayName;
                return item;
            }
        }
    }

    if (!group.exePath.empty()) {
        auto item = CreateItemFromPath(group.exePath, L"", false, nullptr);
        if (item) {
            if (!group.displayName.empty()) item->displayName = group.displayName;
            return item;
        }
    }
    return std::nullopt;
}

} // namespace deskgrid::shell
