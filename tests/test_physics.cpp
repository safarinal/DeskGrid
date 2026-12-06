#include "math/ScrollPhysics.h"
#include "math/DockPhysics.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace deskgrid::math;

namespace {

int g_failed = 0;

void Expect(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failed;
    } else {
        std::cout << "[PASS] " << msg << "\n";
    }
}

void ExpectNear(double a, double b, double tol, const std::string& msg) {
    if (std::abs(a - b) > tol) {
        std::cerr << "[FAIL] " << msg << " (got=" << a << ", expected=" << b << ", diff=" << std::abs(a - b) << ")\n";
        ++g_failed;
    } else {
        std::cout << "[PASS] " << msg << "\n";
    }
}

// High-precision RK4 reference integrator for u'' + 2*zeta*w*u' + w^2*u = 0
void SimulateRK4(double& u, double& v, double w, double zeta, double totalTime, int steps) {
    const double h = totalTime / steps;
    auto acc = [&](double pos, double vel) {
        return -2.0 * zeta * w * vel - w * w * pos;
    };
    for (int i = 0; i < steps; ++i) {
        double k1u = v;
        double k1v = acc(u, v);
        double k2u = v + 0.5 * h * k1v;
        double k2v = acc(u + 0.5 * h * k1u, v + 0.5 * h * k1v);
        double k3u = v + 0.5 * h * k2v;
        double k3v = acc(u + 0.5 * h * k2u, v + 0.5 * h * k2v);
        double k4u = v + h * k3v;
        double k4v = acc(u + h * k3u, v + h * k3v);
        u += (h / 6.0) * (k1u + 2.0 * k2u + 2.0 * k3u + k4u);
        v += (h / 6.0) * (k1v + 2.0 * k2v + 2.0 * k3v + k4v);
    }
}

void TestAnalyticalSpringVsRK4() {
    const double regimes[] = { 0.70, 0.88, 1.0, 1.35 };
    for (double zeta : regimes) {
        SpringParams p{ 22.0, zeta, 1e-9, 1e-9 };
        SpringState s;
        s.position = 180.0;
        s.velocity = -950.0;
        s.target = 40.0;
        s.active = true;

        double uRef = 180.0 - 40.0;
        double vRef = -950.0;
        constexpr double T = 0.12;
        s.Step(T, p);
        SimulateRK4(uRef, vRef, p.omega0, zeta, T, 20000);

        ExpectNear(s.position - s.target, uRef, 1e-5, "Analytical spring pos matches RK4 (zeta=" + std::to_string(zeta) + ")");
        ExpectNear(s.velocity, vRef, 1e-3, "Analytical spring vel matches RK4 (zeta=" + std::to_string(zeta) + ")");
    }
}

void TestFrameRateInvariance() {
    // Stepping 0.20s in 12 steps (60Hz), 24 steps (120Hz), 29 steps (145Hz), or jittery steps must match identically!
    SpringParams p{ 20.0, 0.92, 1e-9, 1e-9 };
    auto runAt = [&](int steps) {
        SpringState s;
        s.position = 0.0;
        s.velocity = 1200.0;
        s.target = 264.0;
        s.active = true;
        double dt = 0.20 / steps;
        for (int i = 0; i < steps; ++i) s.Step(dt, p);
        return s;
    };

    SpringState s60 = runAt(12);
    SpringState s120 = runAt(24);
    SpringState s240 = runAt(48);

    // Variable jittery frame deltas summing to 0.20s
    SpringState sVar;
    sVar.position = 0.0;
    sVar.velocity = 1200.0;
    sVar.target = 264.0;
    sVar.active = true;
    const double dts[] = { 0.004, 0.031, 0.007, 0.055, 0.013, 0.090 };
    for (double dt : dts) sVar.Step(dt, p);

    ExpectNear(s60.position, s120.position, 1e-7, "60Hz vs 120Hz position invariant");
    ExpectNear(s60.position, s240.position, 1e-7, "60Hz vs 240Hz position invariant");
    ExpectNear(s60.position, sVar.position, 1e-7, "60Hz vs lag-spike variable dt position invariant");
    ExpectNear(s60.velocity, sVar.velocity, 1e-5, "60Hz vs lag-spike variable dt velocity invariant");
}

void TestRubberBandMonotonicityAndInverse() {
    const double D = 352.0;
    double prev = 0.0;
    for (double d = 1.0; d <= 5000.0; d *= 1.5) {
        double vis = RubberBandForward(d, D, 0.55);
        Expect(vis > prev && vis < D, "RubberBand monotonic & strictly bounded < D at d=" + std::to_string(d));
        double inv = RubberBandInverse(vis, D, 0.55);
        ExpectNear(inv, d, 1e-6 * d + 1e-6, "RubberBand inverse exact round-trip at d=" + std::to_string(d));
        prev = vis;
    }
}

void TestVelocityTracker() {
    VelocityTracker vt;
    // Constant velocity motion at 800 px/s with tiny jitter
    for (int i = 0; i <= 10; ++i) {
        double t = i * 0.008;
        double jitter = (i % 2 == 0) ? 0.3 : -0.3;
        vt.AddSample(t, 800.0 * t + jitter);
    }
    double v = vt.EstimateVelocity(0.080);
    ExpectNear(v, 800.0, 20.0, "VelocityTracker recovers steady 800 px/s despite polling jitter");

    // Stationary pause > 85ms before release must zero out velocity
    double vPaused = vt.EstimateVelocity(0.200);
    ExpectNear(vPaused, 0.0, 1e-6, "VelocityTracker zeroes velocity after stationary pause");
}

void TestScrollControllerFlickSnapAndSettle() {
    ScrollController sc;
    sc.enableRowSnap = true;
    // 4x4 viewport (352 dip), 7 rows content (616 dip), row height 88 dip => maxScroll = 264 dip (3 extra rows)
    sc.SetGeometry(352.0, 616.0, 88.0);

    // Flick upward (dragging pointer from y=300 up to y=200 over 0.05s => +2000 px/s scroll velocity)
    sc.BeginDrag(300.0, 0.0);
    for (int i = 1; i <= 5; ++i) {
        sc.UpdateDrag(300.0 - i * 20.0, i * 0.010);
    }
    sc.EndDrag(0.050);

    Expect(sc.IsAnimating(), "ScrollController engages spring after flick");
    // Projected travel = 100 + 2000 / 6.0 = 433.3 -> clamped to maxScroll = 264.0
    ExpectNear(sc.Target(), 264.0, 1e-6, "High-speed flick projects and clamps to exact maxScroll");

    int frames = 0;
    while (sc.Step(1.0 / 120.0) && frames < 600) {
        ++frames;
    }
    Expect(!sc.IsAnimating(), "ScrollController cleanly terminates animation (0% idle CPU)");
    ExpectNear(sc.Position(), 264.0, 1e-6, "ScrollController settles precisely on bottom row boundary");

    // Test rubber-band pull past top boundary (0) and snap back
    sc.ScrollTo(0.0, false);
    sc.BeginDrag(100.0, 1.0);
    sc.UpdateDrag(220.0, 1.02); // Pull down 120px past top
    Expect(sc.Position() < 0.0 && sc.Position() > -120.0, "Pulling past top produces damped negative rubber-band offset");
    sc.EndDrag(1.02);
    frames = 0;
    while (sc.Step(1.0 / 120.0) && frames < 600) {
        ++frames;
    }
    ExpectNear(sc.Position(), 0.0, 1e-6, "Overscroll rebounds smoothly to exact 0.0");
}

void TestDynamicExpansionGeometry() {
    // 15 items: slot 16 still open in 4x4 => no expansion needed
    Expect(!NeedsNewRowForIncomingItem(15, 4, 4), "15 items -> 16th fits in 4x4 (no expansion)");
    // 16 items: full 4x4 => 17th triggers +1 row downward expansion!
    Expect(NeedsNewRowForIncomingItem(16, 4, 4), "16 items -> 17th triggers +1 row expansion");
    // 17..19 items: row 5 already has empty slots => scroll to bottom, no new row height needed
    Expect(!NeedsNewRowForIncomingItem(17, 4, 4), "17 items -> 18th fits in row 5");
    // 20 items: row 5 full => 21st triggers +1 row expansion!
    Expect(NeedsNewRowForIncomingItem(20, 4, 4), "20 items -> 21st triggers +1 row expansion");

    // Normal mid-screen position: expands purely downward without shifting top Y
    auto mid = ComputeExpansionTarget(16, 100.0, 392.0, 88.0, 0.0, 1040.0);
    Expect(mid.shouldExpand, "Mid-screen 16->17 expands");
    ExpectNear(mid.targetExtraHeight, 88.0, 1e-6, "Expands by exact 1 rowHeight");
    ExpectNear(mid.targetWindowTop, 100.0, 1e-6, "Mid-screen keeps window top fixed");

    // Near taskbar bottom edge: shifts upward smoothly so expanded 5th row is never clipped behind taskbar!
    auto bottom = ComputeExpansionTarget(16, 620.0, 392.0, 88.0, 0.0, 1040.0);
    Expect(bottom.shouldExpand, "Bottom-edge 16->17 expands");
    // 620 + 392 + 88 = 1100 > 1040 => overflow = 60 => top shifts to 620 - 60 = 560
    ExpectNear(bottom.targetWindowTop, 560.0, 1e-6, "Near taskbar shifts top upward by exact overflow (60px)");
}

void TestDockMagnificationAndBounce() {
    // 1. Raised-Cosine compact-support kernel checks
    ExpectNear(DockMagnificationKernel(0.0, 120.0, 1.56), 1.56, 1e-9, "Dock kernel peaks at exact maxScale at d=0");
    ExpectNear(DockMagnificationKernel(120.0, 120.0, 1.56), 1.0, 1e-9, "Dock kernel hits exact 1.0 at radius");
    ExpectNear(DockMagnificationKernel(300.0, 120.0, 1.56), 1.0, 1e-9, "Dock kernel is exact 1.0 outside radius (zero distant jitter)");
    ExpectNear(DockMagnificationKernel(60.0, 120.0, 1.56), 1.28, 1e-9, "Dock kernel midpoint is exact half-amplitude (cos^2(pi/4)=0.5)");

    // 2. Zero-overlap bell-curve wave layout across 7 icons
    DockPhysicsController dock;
    dock.SetItemCount(7);
    dock.SetHover(true, 0.0); // Hover exact center icon (#3)
    for (int f = 0; f < 180; ++f) {
        dock.Step(1.0 / 120.0);
    }
    const auto& slots = dock.Slots();
    Expect(slots.size() == 7, "Dock layout maintains 7 slots");
    ExpectNear(slots[3].scale, 1.56, 0.01, "Center hovered icon settles at ~1.56x");
    Expect(slots[2].scale > 1.20 && slots[2].scale < slots[3].scale, "Adjacent neighbor magnifies smoothly below peak");
    ExpectNear(slots[2].scale, slots[4].scale, 1e-4, "Left and right neighbors magnify symmetrically");
    ExpectNear(slots[0].scale, 1.0, 0.02, "Distant icon stays near 1.0x");

    // Verify exact zero-overlap spacing invariant across ALL adjacent pairs!
    for (size_t i = 0; i + 1 < slots.size(); ++i) {
        ExpectNear(slots[i + 1].left - slots[i].right, dock.metrics.iconGap, 1e-6,
            "Dock icons maintain exact gap with zero overlap between slot " + std::to_string(i) + " and " + std::to_string(i + 1));
    }

    // 3. Ballistic macOS click bounce reaches positive apex and cleanly settles to 0
    dock.TriggerBounce(3);
    double peakBounce = 0.0;
    int bounceFrames = 0;
    while (dock.Step(1.0 / 120.0) && bounceFrames < 400) {
        peakBounce = std::max(peakBounce, dock.Slots()[3].bounceY);
        ++bounceFrames;
    }
    Expect(peakBounce > 18.0 && peakBounce < 40.0, "Dock launch bounce reaches crisp upward apex (~25 DIP)");
    ExpectNear(dock.Slots()[3].bounceY, 0.0, 1e-6, "Dock launch bounce settles cleanly to 0.0");

    // Leaving hover returns all icons smoothly to 1.0 and stops animation (0% idle CPU)
    dock.SetHover(false, 0.0);
    int leaveFrames = 0;
    while (dock.Step(1.0 / 120.0) && leaveFrames < 400) {
        ++leaveFrames;
    }
    Expect(!dock.IsAnimating(), "Dock cleanly terminates animation on hover leave");
    ExpectNear(dock.Slots()[3].scale, 1.0, 1e-6, "Dock icons return to exact 1.0x rest scale");
}

void TestFold1x1To4x4Transition() {
    // 1. Mid-screen anchor: expands rightward & downward from 1x1 (78x82) to 4x4 (342x358)
    auto r0 = ComputeFoldWindowRect(0.0, 100.0, 80.0, 78.0, 82.0, 342.0, 358.0, 0.0, 0.0, 0.0, 1536.0, 864.0);
    ExpectNear(r0.left, 100.0, 1e-6, "Fold p=0 preserves anchor X");
    ExpectNear(r0.width, 78.0, 1e-6, "Fold p=0 width is exact 1x1 (78)");
    ExpectNear(r0.height, 82.0, 1e-6, "Fold p=0 height is exact 1x1 (82)");

    auto r1 = ComputeFoldWindowRect(1.0, 100.0, 80.0, 78.0, 82.0, 342.0, 358.0, 0.0, 0.0, 0.0, 1536.0, 864.0);
    ExpectNear(r1.left, 100.0, 1e-6, "Mid-screen fold p=1 keeps anchor X");
    ExpectNear(r1.width, 342.0, 1e-6, "Fold p=1 width is exact 4x4 (342)");
    ExpectNear(r1.height, 358.0, 1e-6, "Fold p=1 height is exact 4x4 (358)");

    // 2. Right-bottom edge anchor (e.g. x=1458, y=750 on 1536x864 screen): MUST expand leftward & upward without going off-screen!
    auto edgeMid = ComputeFoldWindowRect(0.5, 1458.0, 750.0, 78.0, 82.0, 342.0, 358.0, 0.0, 0.0, 0.0, 1536.0, 864.0);
    auto edgeFull = ComputeFoldWindowRect(1.0, 1458.0, 750.0, 78.0, 82.0, 342.0, 358.0, 0.0, 0.0, 0.0, 1536.0, 864.0);
    Expect(edgeFull.left + edgeFull.width <= 1536.0 + 1e-6, "Right-edge 1x1->4x4 stays strictly inside right screen edge");
    Expect(edgeFull.top + edgeFull.height <= 864.0 + 1e-6, "Bottom-edge 1x1->4x4 stays strictly inside bottom screen edge");
    Expect(edgeMid.left < 1458.0 && edgeMid.left > edgeFull.left, "Right-edge anchor smoothly glides leftward during expansion");

    // 3. Icon morph: first 4 icons form crisp non-overlapping 2x2 mosaic at p=0 and land on exact Row-1 cells at p=1!
    auto m0 = ComputeFoldIconMorph(0, 16, 0.0, 78.0, 82.0, 18.0, 6.0, 42.0);
    auto m1 = ComputeFoldIconMorph(1, 16, 0.0, 78.0, 82.0, 106.0, 6.0, 42.0);
    auto m2 = ComputeFoldIconMorph(2, 16, 0.0, 78.0, 82.0, 194.0, 6.0, 42.0);
    auto m4 = ComputeFoldIconMorph(4, 16, 0.0, 78.0, 82.0, 18.0, 98.0, 42.0);
    ExpectNear(m0.iconSize, 26.0, 1e-6, "Cover icon 0 starts at 26px mini-mosaic size");
    Expect(m0.iconLeft + m0.iconSize < m1.iconLeft, "2x2 cover icons 0 and 1 have clean horizontal gap at p=0");
    Expect(m0.iconTop + m0.iconSize < m2.iconTop, "2x2 cover icons 0 and 2 have clean vertical gap at p=0");
    ExpectNear(m0.labelAlpha, 0.0, 1e-6, "Labels completely hidden at 1x1 collapsed state (zero squished text)");
    ExpectNear(m4.iconAlpha, 0.0, 1e-6, "Row 2+ icons start hidden at p=0");

    auto m1Full = ComputeFoldIconMorph(1, 16, 1.0, 78.0, 82.0, 106.0, 6.0, 42.0);
    auto m4Full = ComputeFoldIconMorph(4, 16, 1.0, 78.0, 82.0, 18.0, 98.0, 42.0);
    ExpectNear(m1Full.iconLeft, 106.0, 1e-6, "Cover icon 1 lands on exact 4x4 cell X at p=1");
    ExpectNear(m1Full.iconSize, 42.0, 1e-6, "Cover icon 1 lands on exact 42px size at p=1");
    ExpectNear(m4Full.iconAlpha, 1.0, 1e-6, "Row 2+ icons fully visible at p=1");
    ExpectNear(m4Full.labelAlpha, 1.0, 1e-6, "Labels fully visible at p=1");
}

void TestDockDividerAndRunningAppsLayout() {
    DockPhysicsController dock;
    // 4 pinned items | divider | 3 running items = 7 slots total
    dock.SetLayout(7, 3);
    Expect(dock.HasDivider(), "Dock divider activates when both pinned and running zones are non-empty");
    ExpectNear(dock.RestContentWidth(),
        7 * dock.metrics.baseIconSize + 6 * dock.metrics.iconGap + dock.metrics.dividerExtraGap,
        1e-6,
        "Dock rest width includes exact dividerExtraGap");

    // Hover right over the divider midpoint: both sides magnify smoothly with exact divider gap preserved!
    dock.SetHover(true, dock.DividerX());
    for (int f = 0; f < 60; ++f) dock.Step(1.0 / 60.0);
    const auto& slots = dock.Slots();
    const double divGap = slots[4].left - slots[3].right;
    ExpectNear(divGap, dock.metrics.iconGap + dock.metrics.dividerExtraGap, 1e-6,
        "Divider maintains exact iconGap + dividerExtraGap with zero overlap under peak wave magnification");
    ExpectNear(dock.DividerX(), (slots[3].right + slots[4].left) * 0.5, 1e-6,
        "Divider X stays centered between last pinned icon and first running icon");
    Expect(slots[3].scale > 1.30 && slots[4].scale > 1.30,
        "Magnification wave propagates cleanly across the Pinned|Running divider");

    // Insertion index clamped strictly to pinned section [0..4] even when cursor is far right over running apps!
    Expect(dock.HitTestInsertionIndex(slots[6].right, 4) == 4,
        "Drag-drop insertion clamps strictly inside Pinned zone (never corrupts dynamic running slots)");
}

} // namespace

int main() {
    TestAnalyticalSpringVsRK4();
    TestFrameRateInvariance();
    TestRubberBandMonotonicityAndInverse();
    TestVelocityTracker();
    TestScrollControllerFlickSnapAndSettle();
    TestDynamicExpansionGeometry();
    TestDockMagnificationAndBounce();
    TestFold1x1To4x4Transition();
    TestDockDividerAndRunningAppsLayout();

    if (g_failed == 0) {
        std::cout << "\nALL PHYSICS & EXPANSION UNIT TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "\nFAILED TESTS: " << g_failed << "\n";
    return 1;
}
