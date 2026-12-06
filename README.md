<div align="center">

<img src="assets/banner.svg" alt="DeskGrid — feather-light 4×4 sliding desktop organizer for Windows 11" width="100%"/>

<br/>

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)](CMakeLists.txt)
[![Win32](https://img.shields.io/badge/Win32-native-0078D4?style=for-the-badge&logo=windows&logoColor=white)](#architecture)
[![Direct2D](https://img.shields.io/badge/Direct2D-DirectComposition-22D3EE?style=for-the-badge)](#architecture)
[![Windows 11](https://img.shields.io/badge/Windows-11-0078D4?style=for-the-badge&logo=windows11&logoColor=white)](#why-deskgrid)
[![License](https://img.shields.io/badge/license-TBD-lightgrey?style=for-the-badge)](#license)

**English** · [中文](#deskgrid-中文)

</div>

---

# DeskGrid

> A native Windows 11 desktop organizer: glassy **4×4 icon windows** that live on your desktop layer, scroll with real physics, and cost **0% CPU while idle**. One small `.exe`, no web runtime.

- [Why DeskGrid](#why-deskgrid)
- [Features](#features)
- [Screenshots](#screenshots)
- [Architecture](#architecture)
- [Motion engine](#motion-engine)
- [Controls](#controls)
- [Build](#build) · [Tests](#tests) · [Roadmap](#roadmap) · [License](#license)

## Why DeskGrid

| | |
|---|---|
| 🪶 **Feather-light** | Pure C++20 + Win32 + Direct2D / DirectWrite / DirectComposition. No Electron, Chromium, WebView2 or Python runtime. |
| 😴 **Truly idle** | With no animation running, the message loop blocks in `GetMessageW` — 0% CPU, and the GPU device is trimmed with `IDXGIDevice3::Trim()`. |
| 🧈 **Buttery motion** | Closed-form damped springs, rubber-band overscroll and a regression-based velocity tracker — stable at any refresh rate (60 / 120 / 144 / 240 Hz). |
| 🖥️ **Belongs on the desktop** | Attached to the desktop host (`Progman` / `WorkerW`): above the wallpaper, below your apps, not on the taskbar or Alt+Tab, and **not minimized by `Win+D`**. |
| 🗂️ **Understands everything the Shell does** | Files, folders, `.lnk` / `.url`, thumbnails, UWP apps and virtual objects (This PC, Recycle Bin, Control Panel…) via Shell PIDLs. |

## Features

<table>
<tr>
<td width="50%" valign="top">

### ⚡ Single-exe, 0% idle
One process hosts any number of 4×4 windows and shares a single `ID3D11Device` / `ID2D1Device` / `IDCompositionDevice` plus an async **LRU icon cache** (capped at 256 GPU bitmaps, ≈ 4 MB). Launching `DeskGrid.exe` again just asks the running process for another window.

</td>
<td width="50%" valign="top">

### 🌊 Physics-based scrolling
Wheel, touchpad, drag, right-button drag or the thin scrollbar all feed one spring-driven controller: rubber-band edges, flick momentum with landing-row prediction, optional row snap. See [Motion engine](#motion-engine).

</td>
</tr>
<tr>
<td valign="top">

### 🧩 4×4 grid, 17th item and beyond
A window is a fixed 4 × 4 (16 slots). Dragging in an item that needs a new row (17th, 21st, 25th…) springs the window open by one row and shows a dashed target slot. If the window sits near the taskbar it borrows space upward instead; after the drop it springs back to 4×4.

</td>
<td valign="top">

### 🌸 Auto-fold 1×1 tile
By default a window rests as a compact **1×1 mosaic tile** (first four items as a 2×2 preview) and blossoms into the full 4×4 grid with a staggered radial animation. Controlled by `autoFold` in the window config.

</td>
</tr>
<tr>
<td valign="top">

### 🖥️ Desktop-layer embedding
Owned by the desktop host window and pinned to `HWND_BOTTOM`, so it stays visible on `Win+D` / `Win+M`. Listens for `TaskbarCreated` and desktop changes to re-attach automatically. Target: Windows 11 (24H2 / 25H2).

</td>
<td valign="top">

### 🗃️ Full Shell PIDL support
Understands `CFSTR_SHELLIDLIST`, `CF_HDROP` and `UniformResourceLocatorW` drops: files, folders, `.lnk`, `.url`, image / video thumbnails, Microsoft Store (UWP) apps and system virtual objects.

</td>
</tr>
<tr>
<td valign="top">

### 📋 Native context menu
Right-click an icon to get the real system **`IContextMenu`** — archiver entries, *Open with*, *Properties*, *Empty Recycle Bin* and everything else installed shell extensions add.

</td>
<td valign="top">

### 🔐 Safe vault mode
Items dragged from your desktop are *moved* into a per-window vault folder under the data directory (the desktop icon disappears). Drag back to the desktop or choose **Move back to Windows desktop** to restore. Items from other drives are kept as **references only** — the original file is never moved.

</td>
</tr>
<tr>
<td valign="top" colspan="2">

### 🍎 Floating Dock (optional)
A macOS-style dock with cosine-kernel **magnification**, a ballistic launch bounce, and a *pinned | running apps* divider driven by an event-driven running-app tracker. Three display modes (**desktop-only** (default), **auto-hide**, **always-on-top**), magnification presets (1.35 / 1.56 / 1.78×), four backdrop styles, auto / dark / light theme, and an option to hide duplicate taskbar buttons via `ITaskbarList`. Toggle it from the tray menu.

</td>
</tr>
</table>

## Screenshots

> 📸 **Screenshots: coming soon.** The image below is a hand-drawn **illustration** of the layout (folded tile → expanded 4×4 window → temporary 5th row → dock). It is **not** a screenshot of the running application.

<div align="center">
<img src="assets/mockup.svg" alt="Illustration of DeskGrid's UI — not a real screenshot" width="92%"/>
<br/><sub><i>Illustration only — not a real screenshot.</i></sub>
</div>

## Architecture

One process, one set of GPU devices, many lightweight windows. The code is split into four layers:

```mermaid
flowchart TB
    main["main.cpp<br/>wWinMain · single-instance mutex · VSync-aware frame loop"]

    subgraph ui["ui/ — windows & rendering"]
        AM["AppManager<br/>tray host · window registry · layout.json load/save"]
        GW["GridWindow<br/>4×4 grid · fold / expand · scrolling"]
        DW["DockWindow<br/>magnifying dock · running apps"]
        D2D["D2DResources<br/>shared D3D11 / D2D / DComp devices"]
    end

    subgraph shell["shell/ — Windows Shell integration"]
        DH["DesktopHost<br/>Progman/WorkerW attach · Z-order · acrylic"]
        SIM["ShellItemModel<br/>PIDL items · vault · JSON model"]
        DD["DragDrop<br/>IDropTarget / IDropSource"]
        IC["IconCache<br/>async LRU icons & thumbnails"]
        RT["RunningAppsTracker<br/>event-driven app groups"]
    end

    subgraph math["math/ — header-only physics"]
        SP["ScrollPhysics.h<br/>spring · rubber band · velocity · fold"]
        DP["DockPhysics.h<br/>magnification · bounce · layout"]
    end

    subgraph util["util/"]
        JL["JsonLite.h"]
        WU["WinUtil.h"]
    end

    main --> AM
    AM --> GW
    AM --> DW
    AM --> D2D
    GW --> DH
    GW --> DD
    GW --> IC
    GW --> SIM
    GW --> SP
    DW --> DH
    DW --> RT
    DW --> DP
    DW --> IC
    DP --> SP
    DD --> SIM
    IC --> SIM
    RT --> SIM
    SIM --> JL
    main --> WU
```

| Layer | Responsibility |
|---|---|
| `src/ui/` | `AppManager` (tray, window lifetime, persistence), `GridWindow` (4×4 window), `DockWindow` (floating dock), `D2DResources` (shared GPU devices). |
| `src/shell/` | Desktop-layer attachment and acrylic styling, PIDL-based item model and vault, drag & drop, async icon / thumbnail cache, running-app tracking. |
| `src/math/` | Header-only, dependency-free physics (springs, rubber band, velocity estimation, dock magnification) — unit-testable without a window. |
| `src/util/` | A small JSON reader/writer and Win32 helpers. |

## Motion engine

All animation maths lives in [`src/math/ScrollPhysics.h`](src/math/ScrollPhysics.h) (and [`DockPhysics.h`](src/math/DockPhysics.h)). It is header-only and covered by deterministic unit tests.

### 1. Closed-form damped spring

Every animated value (scroll position, row expansion, fold progress, dock icon scale) follows a damped harmonic oscillator, with $u(t) = x(t) - x_\text{target}$:

$$\ddot{u} + 2\zeta\omega_0\,\dot{u} + \omega_0^{2}\,u = 0$$

Rather than integrating numerically (Euler / Verlet), `SpringState::Step` evaluates the **exact solution** for the elapsed frame time $\Delta t$, with $A=u_0$:

$$
u(\Delta t)=\begin{cases}
(A + B\,\Delta t)\,e^{-\omega_0\Delta t}, \;\; B = v_0+\omega_0 u_0 & \zeta = 1\ \text{(critical)}\\[4pt]
e^{-\zeta\omega_0\Delta t}\big(A\cos\omega_d\Delta t + B\sin\omega_d\Delta t\big), \;\; \omega_d=\omega_0\sqrt{1-\zeta^{2}},\; B=\tfrac{v_0+\zeta\omega_0 u_0}{\omega_d} & \zeta < 1\ \text{(under)}\\[4pt]
c_1 e^{r_1\Delta t} + c_2 e^{r_2\Delta t}, \;\; r_{1,2} = -\omega_0\big(\zeta \mp \sqrt{\zeta^{2}-1}\big) & \zeta > 1\ \text{(over)}
\end{cases}
$$

Because the result is analytic, it is **unconditionally stable at any refresh rate or dropped frame**, and position *and* velocity stay continuous ($C^1$) when the target changes mid-flight. The default is `ω₀ = 22 rad/s`, `ζ = 1` (critical, zero overshoot). The plot below is generated from these exact formulas (`python tools/make_plots.py assets`, needs `matplotlib`):

<div align="center">
<img src="assets/spring_damping.svg" alt="Under-damped, critical and over-damped spring responses" width="82%"/>
</div>

### 2. Rubber-band overscroll

Dragging past the end of the content maps the raw overscroll distance $d$ to a visual distance $f(d)$ that approaches, but never reaches, the viewport size $D$:

$$f(d) = \frac{c\,d\,D}{c\,d + D},\qquad c = 0.55,\qquad f'(0)=c$$

It is strictly monotonic and has an exact inverse, which lets a drag be grabbed again mid-bounce without a jump:

$$d = f^{-1}(v) = \frac{v\,D}{c\,(D - v)}$$

<div align="center">
<img src="assets/rubber_band.svg" alt="Rubber band function f(d) = c d D / (c d + D) with c = 0.55" width="82%"/>
</div>

### 3. Velocity & landing prediction

- **`VelocityTracker`** keeps a 24-sample ring buffer and fits an exponentially-weighted linear regression over the last ≈ 90 ms of pointer history, which removes jitter from high-polling-rate mice. If the pointer paused for more than 85 ms before release, the release velocity is zeroed so a stationary release never flicks.
- **Landing prediction** (`ScrollController::EndDrag`): with exponential deceleration the projected resting point is

  $$x_\text{proj} = x_0 + \frac{v_0}{\gamma}$$

  which is clamped to the scroll range and, if row snap is on, rounded to the nearest row boundary before the spring takes over.

### 4. Dock magnification

For icon $i$ at rest position $c_i$ and cursor position $x$ (mapped to rest coordinates), with influence radius $R$ and peak scale $M$:

$$q_i = \min\!\Big(1,\tfrac{|x - c_i|}{R}\Big),\qquad S_i^{*} = 1 + (M-1)\cos^{2}\!\Big(\tfrac{\pi q_i}{2}\Big)$$

Each icon's scale then chases $S_i^{*}$ with the same closed-form spring, and layout keeps the gap between neighbours constant, so icons never overlap.

## Controls

| Action | Result |
|---|---|
| Drag an empty slot / gap, or `Alt` + left-drag anywhere | Move the window (snaps to 12 px screen edges and sibling 4×4 windows) |
| Mouse wheel / touchpad / **hold right button and drag** / 3 px scrollbar on the right | Inertial vertical scrolling |
| Click / double-click an icon, or `Enter` | Select / open any file, app, URL or system object |
| Drag an icon | Reorder in the window, move between 4×4 windows, drop on the Windows desktop to restore, or drop into another app (e.g. a chat window or Explorer) |
| `Alt` + drop onto an existing icon | Drop external files into that folder, program or the Recycle Bin |
| Short right-click on an icon / on empty space | Native shell context menu / window menu (4 opacity levels, show or hide window name, new / close window) |
| `F2` on a selected icon | Inline rename (IME-friendly) |
| `Delete` on a selected icon | Vaulted items go to the Recycle Bin (undoable); external references are only removed from the window |
| **New 4×4 window** in the menu, double-click the tray icon, or launch `DeskGrid.exe` again | Open another 4×4 window in the same lightweight process |

## Build

**Requirements:** Windows 10/11 SDK, MSVC with C++20 support, CMake ≥ 3.20 (the Windows 11 desktop-layer behaviour is targeted at 24H2 / 25H2).

**One command** — works from any directory and assumes nothing about where you cloned the repo:

```bat
build.cmd
```

The script finds MSVC through `vswhere` (or use an *x64 Native Tools Command Prompt*), configures with the NMake generator in Release mode, builds, and runs both test executables. Optional environment variables:

| Variable | Meaning | Default |
|---|---|---|
| `VCVARS64` | Full path to `vcvars64.bat` | auto-detected via `vswhere` |
| `CMAKE_EXE` | Full path to `cmake.exe` | `cmake` from `PATH` |
| `BUILD_DIR` | Output directory | `<repo>\build` |

**Manual build:**

```bat
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build
build\DeskGrid.exe
```

**Data directory.** Window layout (`layout.json`) and per-window vaults are stored in a `data\` folder **next to the executable** (for a `build\Release` / `build\Debug` layout, in `<repo>\data`), so a portable copy keeps its settings and the repo stays clean — `data/` is git-ignored. `AppManager::Initialize` accepts a custom data directory, and the tray menu has an *Open config & vault folder* entry; a command-line option for it is on the [roadmap](#roadmap).

## Tests

`build.cmd` builds and runs two executables (also registered as CMake targets `test_physics` and `test_storage`):

| Target | What it checks |
|---|---|
| `test_physics` | Analytical spring vs. an RK4 reference integrator, frame-rate invariance, rubber-band monotonicity and exact inverse round-trip, velocity tracker (jitter, pause cut-off), flick / snap / settle, dynamic row-expansion geometry, dock magnification & bounce, 1×1 → 4×4 fold transition, dock divider & running-app layout. |
| `test_storage` | Real Windows Shell folder and file format preservation through `ShellItemModel`. |

## Roadmap

- [ ] Real screenshots and a short demo GIF
- [ ] Command-line option / setting for the data directory (currently next to the executable)
- [ ] Installer or portable zip via GitHub Releases
- [ ] Make the test scratch directory configurable (`test_storage` currently writes to a fixed path)
- [ ] English UI strings (the in-app menus are currently Chinese)
- [ ] Choose and add a license

## License

License: **TBD** — no license has been chosen yet, so all rights are reserved by default until one is added.

---

<a id="deskgrid-中文"></a>

<div align="center">

# DeskGrid 中文

**[English](#deskgrid)** · 中文

</div>

> 极致轻量的 Windows 11 原生 **4×4 滑动桌面收纳**：毛玻璃图标窗口贴合桌面层级，物理级惯性滑动，**静止时 0% CPU**。单个小巧 `.exe`，无 Web 运行时。

## 为什么选择 DeskGrid

| | |
|---|---|
| 🪶 **极致轻量** | 纯 **C++20 + Win32 + Direct2D / DirectWrite / DirectComposition**，无 Electron / Chromium / WebView2 / Python 依赖。 |
| 😴 **静止零占用** | 无动画时阻塞在 `GetMessageW`，CPU 0%，并调用 `IDXGIDevice3::Trim()` 释放多余显存。 |
| 🧈 **丝滑动效** | 闭式解阻尼弹簧 + 橡皮筋越界 + 回归测速，任意刷新率（60 / 120 / 144 / 240 Hz）下都稳定一致。 |
| 🖥️ **真正属于桌面** | 贴合桌面宿主窗口（`Progman` / `WorkerW`）：在壁纸之上、普通窗口之下；不占任务栏与 `Alt+Tab`；**按 `Win+D` 不会被最小化**。 |
| 🗂️ **支持 Shell 全部对象** | 基于 Shell `PIDL`：文件、文件夹、`.lnk` / `.url`、缩略图、UWP 应用以及“此电脑”“回收站”“控制面板”等虚拟对象。 |

## 功能

1. **极致轻量化与多开架构**
   - 单 `.exe`；单进程多窗口共享同一个 `ID3D11Device` / `ID2D1Device` / `IDCompositionDevice` 和异步 **LRU 图标缓存**（上限 256 张 GPU 位图，约 4 MB）。
   - **静止 0% CPU / GPU**：无动画时阻塞于 `GetMessageW`；滑动 / 展开时切换为 `DwmFlush()` 锁定显示器 VSync。
   - 再次运行 `DeskGrid.exe` 会让已运行的进程新开一个 4×4 窗口。
2. **物理滑动引擎**（[`src/math/ScrollPhysics.h`](src/math/ScrollPhysics.h)）
   - `VelocityTracker`：约 90 ms 时间窗的指数加权线性回归，消除高回报率鼠标抖动；松手前停顿 > 85 ms 则初速度清零，避免误翻页。
   - 橡皮筋阻尼：$f(d)=\frac{c\,d\,D}{c\,d+D}$，$c=0.55$，带精确反函数，回弹途中再次抓取可无缝接管。
   - 落点预测：$x_\text{proj}=x_0+v_0/\gamma$，可选按行吸附（Row Snap）。
   - 精确解析解阻尼弹簧：临界、欠阻尼、过阻尼三种情形都使用闭式解，任意刷新率与掉帧下均数值稳定。
3. **4×4 网格 + 第 17 项起临时向下拓展**：平时固定 16 格；拖入需要新开一行的条目（第 17、21、25 项…）时，窗口以弹簧向下展开一行并显示虚线目标槽；若紧贴任务栏则向上借位；松手后弹回 4×4。
4. **自动折叠 1×1 磁贴**：默认静息为 1×1 马赛克小磁贴（前 4 项 2×2 预览），悬停时以错落的放射动画绽放为完整 4×4（配置项 `autoFold`）。
5. **桌面层级贴合**：归属桌面宿主窗口并置于 `HWND_BOTTOM`；`Win+D` / `Win+M` 不会隐藏；监听 `TaskbarCreated` 与桌面切换事件自动恢复（面向 Windows 11 24H2 / 25H2）。
6. **完整 Shell `PIDL` 支持**：解析 `CFSTR_SHELLIDLIST`、`CF_HDROP`、`UniformResourceLocatorW`，支持文件、文件夹、`.lnk`、`.url`、图片 / 视频缩略图、Microsoft Store 应用及系统虚拟对象。
7. **原生右键菜单**：直接弹出系统 `IContextMenu`（压缩软件、打开方式、属性、清空回收站等完整保留）。
8. **安全收纳模式**：从桌面拖入的文件 / 快捷方式会被**移动**到数据目录下的每窗口收纳库中（桌面图标随之消失）；拖回桌面或右键「移回 Windows 桌面」即可还原。从其他磁盘拖入的只保留**引用**，不会移动原文件。
9. **悬浮 Dock（可选）**：类 macOS 的悬浮栏，余弦核**放大**、弹跳启动反馈、「固定 | 运行中」分隔；三种显示模式（**贴桌面**（默认）/ **自动隐藏** / **始终置顶**），放大档位 1.35 / 1.56 / 1.78×，四种背景样式，自动 / 深色 / 浅色主题，并可通过 `ITaskbarList` 隐藏任务栏上的重复按钮。可在托盘菜单中开关。

> 📸 **截图即将补充。** 上方的 [示意图](#screenshots) 是手绘**示意插画**，不是程序的真实截图。

## 运动引擎（数学原理）

完整公式、对比曲线见上方 [Motion engine](#motion-engine)：

- 阻尼弹簧 $\ddot u + 2\zeta\omega_0\dot u + \omega_0^2 u = 0$ 的闭式解（见 `assets/spring_damping.svg`）；
- 橡皮筋 $f(d)=\dfrac{c\,d\,D}{c\,d+D}$，$c=0.55$（见 `assets/rubber_band.svg`）；
- Dock 放大核 $S_i^{*}=1+(M-1)\cos^{2}(\pi q_i/2)$。

## 键鼠操作

| 操作 | 功能 |
|---|---|
| 拖动**空位 / 图标间隙**，或任意处 `Alt + 左键拖动` | 移动窗口（12 px 屏幕边缘与兄弟 4×4 窗口磁吸） |
| 鼠标滚轮 / 触控板 / **右键按住上下拖** / 右侧 3px 细滚动条 | 物理惯性纵向滑动 |
| 左键单击 / 双击图标 / `Enter` | 选中 / 打开任意文件、软件、网页或系统对象 |
| 左键按住图标拖动 | 窗内重排、跨 4×4 窗口转移、拖回桌面还原、或拖给其他软件 |
| `Alt + 拖入` 到已有图标上 | 将外部文件投入该文件夹、程序或回收站 |
| 短按右键（图标上 / 空白处） | 系统原生右键菜单 / 窗口菜单（4 档透明度、显示窗口名称、新建 / 关闭窗口） |
| 选中图标按 `F2` | 内联重命名（支持中文输入法） |
| 选中图标按 `Delete` | 收纳项移入回收站（可撤销）；外部引用仅从窗口移除 |
| 菜单「新建 4×4 窗口」/ 托盘双击 / 再次运行 `DeskGrid.exe` | 在同一进程内新开 4×4 窗口 |

## 编译与测试

```bat
build.cmd
```

脚本会通过 `vswhere` 自动查找 MSVC（也可在 *x64 Native Tools 命令提示符* 中运行），以 NMake + Release 配置、构建并依次运行 `test_physics` 与 `test_storage`。可选环境变量：`VCVARS64`（`vcvars64.bat` 路径）、`CMAKE_EXE`（`cmake.exe` 路径）、`BUILD_DIR`（输出目录，默认 `<repo>\build`）。

- 主程序：`build\DeskGrid.exe`
- 物理单元测试：`build\test_physics.exe`
- 收纳存储测试：`build\test_storage.exe`

**数据目录：** 窗口布局（`layout.json`）与各窗口收纳库保存在**可执行文件旁的 `data\` 目录**中（`build\Release` / `build\Debug` 布局时为 `<repo>\data`），已被 `.gitignore` 排除。托盘菜单提供「打开配置与收纳目录」；命令行参数指定数据目录在路线图中。

## 路线图

- [ ] 补充真实截图与演示 GIF
- [ ] 提供数据目录的命令行参数 / 设置项
- [ ] 通过 GitHub Releases 发布安装包或便携版
- [ ] 测试临时目录可配置
- [ ] 英文界面文案（当前菜单为中文）
- [ ] 选定并添加开源许可证

## 许可证

**待定** —— 尚未选择许可证，在添加之前默认保留所有权利。
