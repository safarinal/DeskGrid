#include <windows.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "ui/AppManager.h"
#include "util/WinUtil.h"

namespace {

constexpr wchar_t kSingleInstanceMutex[] = L"Local\\DeskGrid_4x4_SingleInstance_v1";

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int) {
    // 1. Per-Monitor DPI V2 awareness for razor-sharp icons & text across mixed-DPI monitors
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Optional smoke-test mode (--smoke-test-windows N --smoke-exit-ms M) for automated CI & memory verification
    int smokeWindows = 0;
    int smokeExitMs = 0;
    if (lpCmdLine && lpCmdLine[0] != L'\0') {
        std::wstring cmd(lpCmdLine);
        auto parseArg = [&](const wchar_t* flag, int& outVal) {
            size_t pos = cmd.find(flag);
            if (pos != std::wstring::npos) {
                pos += wcslen(flag);
                while (pos < cmd.size() && cmd[pos] == L' ') ++pos;
                outVal = _wtoi(cmd.c_str() + pos);
            }
        };
        parseArg(L"--smoke-windows", smokeWindows);
        parseArg(L"--smoke-exit-ms", smokeExitMs);
    }

    // 2. Single-process multi-window enforcement:
    // Launching DeskGrid.exe while already running spawns an additional 4x4 window inside the SAME lightweight process!
    HANDLE hMutex = nullptr;
    if (smokeExitMs <= 0) {
        hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
        if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            if (HWND existing = FindWindowW(L"DeskGrid_TrayHost_Class", L"DeskGridHost")) {
                PostMessageW(existing, deskgrid::ui::WM_DESKGRID_NEW_WINDOW, 0, 0);
            }
            CloseHandle(hMutex);
            return 0;
        }
    }

    // 3. Initialize OLE/COM (STA required for RegisterDragDrop / DoDragDrop / IContextMenu / IFileOperation)
    if (FAILED(OleInitialize(nullptr))) {
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    {
        deskgrid::ui::AppManager app;
        const std::wstring customDir = (smokeExitMs > 0) ? L"E:\\tmp\\deskgrid_smoke_data" : L"";
        if (!app.Initialize(hInst, customDir)) {
            OleUninitialize();
            if (hMutex) CloseHandle(hMutex);
            return 2;
        }

        // In smoke test mode, optionally open multiple 4x4 windows to benchmark multi-instance RAM usage
        if (smokeWindows > 1) {
            for (int i = 1; i < smokeWindows; ++i) {
                app.CreateNewWindow(L"测试窗口 " + std::to_wstring(i + 1), 80 + i * 390, 90);
            }
        }

        // 4. Event-Driven Hardware-VSync Frame Loop:
        // - Active animation => locked to exact DWM monitor refresh rate via DwmFlush() (60/120/144/240Hz)
        // - Idle => blocks in GetMessageW() => 0.00% CPU & 0.00% GPU, auto-trims DXGI staging buffers!
        MSG msg{};
        bool running = true;
        double startSec = deskgrid::util::NowSeconds();
        double lastFrameSec = startSec;
        bool gpuTrimmedSinceIdle = false;
        bool deepTrimScheduled = false;

        constexpr UINT_PTR kSmokeExitTimerId = 9001;
        constexpr UINT_PTR kDeepTrimTimerId = 9002;

        if (smokeExitMs > 0) {
            SetTimer(app.TrayHwnd(), kSmokeExitTimerId, static_cast<UINT>(smokeExitMs), nullptr);
        }

        while (running) {
            const bool animating = app.AnyAnimating();
            if (animating) {
                gpuTrimmedSinceIdle = false;
                if (deepTrimScheduled) {
                    KillTimer(app.TrayHwnd(), kDeepTrimTimerId);
                    deepTrimScheduled = false;
                }
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) {
                        running = false;
                        break;
                    }
                    if (smokeExitMs > 0 && msg.message == WM_TIMER && msg.wParam == kSmokeExitTimerId) {
                        running = false;
                        break;
                    }
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (!running) break;

                const double nowSec = deskgrid::util::NowSeconds();
                const double dtSec = std::clamp(nowSec - lastFrameSec, 0.0005, 0.05);
                lastFrameSec = nowSec;

                app.StepAllWindows(nowSec, dtSec);

                // Synchronize smoothly with DWM hardware VSync (works on 60Hz, 120Hz, 144Hz, 240Hz)
                if (FAILED(DwmFlush())) {
                    Sleep(8);
                }
            } else {
                if (!gpuTrimmedSinceIdle) {
                    app.OnIdleTrim(false);
                    gpuTrimmedSinceIdle = true;
                    // Schedule deep working-set trim after 8s idle (or 1.2s during short smoke test)
                    SetTimer(app.TrayHwnd(), kDeepTrimTimerId, smokeExitMs > 0 ? 1200u : 8000u, nullptr);
                    deepTrimScheduled = true;
                }
                BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
                if (gm <= 0) {
                    running = false;
                    break;
                }
                if (smokeExitMs > 0 && msg.message == WM_TIMER && msg.wParam == kSmokeExitTimerId) {
                    running = false;
                    break;
                }
                if (msg.message == WM_TIMER && msg.wParam == kDeepTrimTimerId) {
                    KillTimer(app.TrayHwnd(), kDeepTrimTimerId);
                    deepTrimScheduled = false;
                    app.OnIdleTrim(true);
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                lastFrameSec = deskgrid::util::NowSeconds();
            }
        }

        app.Shutdown();
    }

    OleUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
