#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace deskgrid::math {

// ============================================================================
// 1. Rubber-Banding (Asymptotic Overscroll Damping)
// ============================================================================
// Maps raw overscroll distance d >= 0 to visual displaced distance f(d) in [0, maxDist).
// Standard iOS UIScrollView model: f(d) = (c * d * D) / (c * d + D).
// - When c = 0.55 and D = viewportHeight, f'(0) = 0.55 gives immediate tactile resistance.
// - Strictly monotonic, smooth, and has an exact closed-form inverse for pointer handoff.
inline double RubberBandForward(double overscroll, double dimension, double coeff = 0.55) noexcept {
    if (overscroll <= 0.0 || dimension <= 0.0 || coeff <= 0.0) {
        return 0.0;
    }
    const double cd = coeff * overscroll;
    return (cd * dimension) / (cd + dimension);
}

inline double RubberBandInverse(double visualOverscroll, double dimension, double coeff = 0.55) noexcept {
    if (visualOverscroll <= 0.0 || dimension <= 0.0 || coeff <= 0.0) {
        return 0.0;
    }
    const double clamped = std::min(visualOverscroll, dimension * 0.999);
    return (clamped * dimension) / (coeff * (dimension - clamped));
}

// ============================================================================
// 2. Analytical Damped Harmonic Oscillator (Exact Closed-Form Spring Solver)
// ============================================================================
// Solves:  u''(t) + 2 * zeta * omega0 * u'(t) + omega0^2 * u(t) = 0
// where u(t) = x(t) - target.
//
// Why exact analytical solution instead of Euler/Verlet integration?
// - Unconditionally stable at ANY refresh rate (60Hz / 120Hz / 144Hz / 240Hz)
//   and immune to frame drops / lag spikes.
// - Preserves exact C1 continuity (position + velocity) when interrupted mid-flight
//   or when target changes dynamically (e.g., rapid mouse wheel bursts).
struct SpringParams {
    double omega0 = 22.0;          // Natural angular frequency (rad/s). ~20-26 gives crisp ~250-320ms settle.
    double dampingRatio = 1.0;     // zeta: 1.0 = critical (zero overshoot), 0.85 = subtle bounce, >1.0 = overdamped.
    double posEpsilon = 0.20;      // px threshold to settle & stop rendering (0% idle CPU/GPU)
    double velEpsilon = 4.0;       // px/s threshold to settle
};

struct SpringState {
    double position = 0.0;
    double velocity = 0.0;
    double target = 0.0;
    bool active = false;

    void SnapTo(double value) noexcept {
        position = value;
        target = value;
        velocity = 0.0;
        active = false;
    }

    void SetTarget(double newTarget) noexcept {
        target = newTarget;
        if (std::abs(position - target) > 1e-4 || std::abs(velocity) > 1e-3) {
            active = true;
        }
    }

    // Advance by dt seconds using the exact analytical solution of the 2nd-order LTI ODE.
    // Returns true if still animating, false once cleanly settled at target.
    bool Step(double dt, const SpringParams& p) noexcept {
        if (!active) {
            position = target;
            velocity = 0.0;
            return false;
        }
        if (dt <= 0.0) {
            return true;
        }
        // Guard against extreme OS sleep/suspend pauses while preserving physical stability.
        if (dt > 0.25) {
            dt = 0.25;
        }

        const double u0 = position - target;
        const double v0 = velocity;
        const double w = p.omega0;
        const double z = std::max(0.05, p.dampingRatio);

        double u = 0.0;
        double v = 0.0;

        if (std::abs(z - 1.0) < 1e-5) {
            // Critically damped: zeta == 1
            // u(t) = (A + B*t) * exp(-w*t),  A = u0, B = v0 + w*u0
            const double expTerm = std::exp(-w * dt);
            const double A = u0;
            const double B = v0 + w * u0;
            u = (A + B * dt) * expTerm;
            v = (B - w * (A + B * dt)) * expTerm;
        } else if (z < 1.0) {
            // Underdamped: 0 < zeta < 1
            // u(t) = exp(-z*w*t) * (A*cos(wd*t) + B*sin(wd*t))
            const double wd = w * std::sqrt(1.0 - z * z);
            const double decay = std::exp(-z * w * dt);
            const double c = std::cos(wd * dt);
            const double s = std::sin(wd * dt);
            const double A = u0;
            const double B = (v0 + z * w * u0) / wd;
            u = decay * (A * c + B * s);
            v = decay * ((-z * w * A + wd * B) * c + (-z * w * B - wd * A) * s);
        } else {
            // Overdamped: zeta > 1
            // r1, r2 = -w * (z -/+ sqrt(z^2 - 1))
            const double sq = std::sqrt(z * z - 1.0);
            const double r1 = -w * (z - sq);
            const double r2 = -w * (z + sq);
            const double c1 = (v0 - r2 * u0) / (r1 - r2);
            const double c2 = u0 - c1;
            const double e1 = std::exp(r1 * dt);
            const double e2 = std::exp(r2 * dt);
            u = c1 * e1 + c2 * e2;
            v = c1 * r1 * e1 + c2 * r2 * e2;
        }

        position = target + u;
        velocity = v;

        if (std::abs(u) < p.posEpsilon && std::abs(v) < p.velEpsilon) {
            position = target;
            velocity = 0.0;
            active = false;
            return false;
        }
        return true;
    }
};

// ============================================================================
// 3. Velocity Estimator (Sliding Window Weighted Linear Regression)
// ============================================================================
// Smooths high-frequency / irregular mouse polling (125-1000Hz) against display VSync.
// Automatically zeroes velocity if pointer paused > pauseCutoffSec before release.
class VelocityTracker {
public:
    static constexpr std::size_t kCapacity = 24;
    static constexpr double kWindowSec = 0.090;       // Use last 90ms of pointer history
    static constexpr double kPauseCutoffSec = 0.085;  // Pause > 85ms => user stopped before releasing

    void Reset() noexcept {
        count_ = 0;
        head_ = 0;
    }

    void AddSample(double timeSec, double pos) noexcept {
        samples_[head_] = { timeSec, pos };
        head_ = (head_ + 1) % kCapacity;
        if (count_ < kCapacity) {
            ++count_;
        }
    }

    // Returns estimated velocity in px/s at releaseTimeSec.
    double EstimateVelocity(double releaseTimeSec, double maxAbsVelocity = 6500.0) const noexcept {
        if (count_ < 2) {
            return 0.0;
        }

        const std::size_t newestIdx = (head_ + kCapacity - 1) % kCapacity;
        const double newestTime = samples_[newestIdx].t;
        if ((releaseTimeSec - newestTime) > kPauseCutoffSec) {
            return 0.0;
        }

        // Gather samples inside [newestTime - kWindowSec, newestTime] and compute
        // exponentially weighted linear regression slope dx/dt (newer samples weigh more).
        double sw = 0.0;
        double st = 0.0;
        double sx = 0.0;
        double stt = 0.0;
        double stx = 0.0;
        int used = 0;

        for (std::size_t i = 0; i < count_; ++i) {
            const std::size_t idx = (head_ + kCapacity - 1 - i) % kCapacity;
            const auto& smp = samples_[idx];
            const double age = newestTime - smp.t;
            if (age < 0.0 || age > kWindowSec) {
                continue;
            }
            const double dt = -age; // relative to newestTime for numerical conditioning
            // Exponential recency weight: half-life ~35ms
            const double w = std::exp(-age / 0.050);
            sw += w;
            st += w * dt;
            sx += w * smp.x;
            stt += w * dt * dt;
            stx += w * dt * smp.x;
            ++used;
        }

        if (used < 2 || sw <= 1e-9) {
            return 0.0;
        }

        const double denom = sw * stt - st * st;
        if (std::abs(denom) < 1e-9) {
            return 0.0;
        }

        const double v = (sw * stx - st * sx) / denom;
        return std::clamp(v, -maxAbsVelocity, maxAbsVelocity);
    }

private:
    struct Sample {
        double t = 0.0;
        double x = 0.0;
    };

    std::array<Sample, kCapacity> samples_{};
    std::size_t head_ = 0;
    std::size_t count_ = 0;
};

// ============================================================================
// 4. Unified Vertical Scroll Physics Controller
// ============================================================================
// Supports:
//   - Direct 1:1 pointer drag with asymptotic rubber-banding past bounds
//   - Release velocity projection x_proj = x0 + v0 / gamma (exponential deceleration)
//   - Optional Row-Snap (lands cleanly aligned to icon rows, never slicing icons in half)
//   - Crisp mouse-wheel / smooth touchpad scroll accumulation with C1 spring handover
//   - Programmatic spring scroll (e.g., auto-scrolling to bottom during 17th-icon drag-over)
class ScrollController {
public:
    // Deceleration constant gamma (1/s) corresponding to iOS decelerationRate r per ms:
    // gamma = -1000 * ln(r). r = 0.994 => gamma ~= 6.02/s (smooth, natural desktop list).
    double decelerationGamma = 6.0;
    double rubberBandCoeff = 0.55;
    bool enableRowSnap = true;
    SpringParams snapSpring { 20.0, 0.96, 0.20, 4.0 };
    SpringParams bounceSpring { 24.0, 0.88, 0.20, 4.0 };
    SpringParams wheelSpring { 26.0, 1.00, 0.15, 3.0 };

    void SetGeometry(double viewportHeight, double contentHeight, double rowHeight) noexcept {
        viewportHeight_ = std::max(1.0, viewportHeight);
        contentHeight_ = std::max(0.0, contentHeight);
        rowHeight_ = std::max(1.0, rowHeight);
        maxScroll_ = std::max(0.0, contentHeight_ - viewportHeight_);

        if (!dragging_) {
            const double clampedTarget = std::clamp(spring_.target, 0.0, maxScroll_);
            if (clampedTarget != spring_.target) {
                spring_.SetTarget(clampedTarget);
            }
            if (!spring_.active) {
                const double clampedPos = std::clamp(spring_.position, 0.0, maxScroll_);
                spring_.SnapTo(clampedPos);
            }
        }
    }

    double Position() const noexcept { return spring_.position; }
    double Target() const noexcept { return spring_.target; }
    double Velocity() const noexcept { return spring_.velocity; }
    double MaxScroll() const noexcept { return maxScroll_; }
    bool IsDragging() const noexcept { return dragging_; }
    bool IsAnimating() const noexcept { return spring_.active; }

    // Programmatic smooth scroll (e.g. jump to bottom when 17th item enters)
    void ScrollTo(double targetY, bool animated = true) noexcept {
        const double clamped = std::clamp(targetY, 0.0, maxScroll_);
        if (!animated) {
            dragging_ = false;
            spring_.SnapTo(clamped);
            return;
        }
        dragging_ = false;
        activeSpringParams_ = &snapSpring;
        spring_.SetTarget(clamped);
    }

    // Begin pointer drag scroll (seamless C1 interruption of any running spring)
    void BeginDrag(double pointerY, double timeSec) noexcept {
        dragging_ = true;
        spring_.active = false;
        spring_.velocity = 0.0;
        dragStartPointerY_ = pointerY;

        // Convert current visual position (possibly in rubber-band overscroll) back to virtual offset
        // so grabbing mid-bounce never jumps!
        if (spring_.position < 0.0) {
            dragStartVirtualScroll_ = -RubberBandInverse(-spring_.position, viewportHeight_, rubberBandCoeff);
        } else if (spring_.position > maxScroll_) {
            dragStartVirtualScroll_ = maxScroll_ + RubberBandInverse(spring_.position - maxScroll_, viewportHeight_, rubberBandCoeff);
        } else {
            dragStartVirtualScroll_ = spring_.position;
        }

        tracker_.Reset();
        tracker_.AddSample(timeSec, dragStartVirtualScroll_);
    }

    // Update pointer drag scroll (dragging pointer UP increases scrollY, natural touch/grab direction)
    void UpdateDrag(double pointerY, double timeSec) noexcept {
        if (!dragging_) {
            return;
        }
        const double deltaPointer = dragStartPointerY_ - pointerY;
        const double virtualY = dragStartVirtualScroll_ + deltaPointer;
        tracker_.AddSample(timeSec, virtualY);

        if (virtualY < 0.0) {
            spring_.position = -RubberBandForward(-virtualY, viewportHeight_, rubberBandCoeff);
        } else if (virtualY > maxScroll_) {
            spring_.position = maxScroll_ + RubberBandForward(virtualY - maxScroll_, viewportHeight_, rubberBandCoeff);
        } else {
            spring_.position = virtualY;
        }
        spring_.target = spring_.position;
    }

    // Release pointer drag -> project resting position and engage analytical spring
    void EndDrag(double timeSec) noexcept {
        if (!dragging_) {
            return;
        }
        dragging_ = false;
        const double v0 = tracker_.EstimateVelocity(timeSec);
        spring_.velocity = v0;

        // If already in rubber-band overscroll, bounce straight back to nearest bound.
        if (spring_.position < 0.0) {
            activeSpringParams_ = &bounceSpring;
            spring_.SetTarget(0.0);
            return;
        }
        if (spring_.position > maxScroll_) {
            activeSpringParams_ = &bounceSpring;
            spring_.SetTarget(maxScroll_);
            return;
        }

        // Exponential deceleration projection: x_proj = x0 + v0 / gamma
        const double projected = spring_.position + (v0 / std::max(0.5, decelerationGamma));
        double finalTarget = std::clamp(projected, 0.0, maxScroll_);

        if (enableRowSnap && maxScroll_ > 0.0 && rowHeight_ > 1.0) {
            // Snap cleanly to nearest row boundary (while keeping 0 and maxScroll_ exact)
            const double snapped = std::round(finalTarget / rowHeight_) * rowHeight_;
            finalTarget = std::clamp(snapped, 0.0, maxScroll_);
        }

        // If projected beyond bounds with high momentum, use slightly livelier bounce spring.
        if (projected < -10.0 || projected > maxScroll_ + 10.0) {
            activeSpringParams_ = &bounceSpring;
        } else {
            activeSpringParams_ = &snapSpring;
        }
        spring_.SetTarget(finalTarget);
    }

    // Mouse wheel or high-precision touchpad vertical scroll delta.
    // wheelDeltaPx > 0 scrolls DOWN (reveals lower icons).
    void AddWheelDelta(double wheelDeltaPx) noexcept {
        if (dragging_) {
            return;
        }
        double baseTarget = spring_.active ? spring_.target : spring_.position;
        double nextTarget = baseTarget + wheelDeltaPx;

        if (nextTarget < 0.0) {
            // Gentle visual nudge at boundary when wheeling past edge
            nextTarget = 0.0;
            if (std::abs(spring_.position) < 2.0 && wheelDeltaPx < 0.0) {
                spring_.velocity = std::max(spring_.velocity - 220.0, -520.0);
            }
            activeSpringParams_ = &bounceSpring;
        } else if (nextTarget > maxScroll_) {
            nextTarget = maxScroll_;
            if (std::abs(spring_.position - maxScroll_) < 2.0 && wheelDeltaPx > 0.0) {
                spring_.velocity = std::min(spring_.velocity + 220.0, 520.0);
            }
            activeSpringParams_ = &bounceSpring;
        } else {
            if (enableRowSnap && std::abs(wheelDeltaPx) >= rowHeight_ * 0.45 && maxScroll_ > 0.0) {
                nextTarget = std::clamp(std::round(nextTarget / rowHeight_) * rowHeight_, 0.0, maxScroll_);
            }
            activeSpringParams_ = &wheelSpring;
        }
        spring_.SetTarget(nextTarget);
    }

    // Advance physics by dt seconds. Returns true if still animating.
    bool Step(double dt) noexcept {
        if (dragging_) {
            return false;
        }
        const SpringParams& p = activeSpringParams_ ? *activeSpringParams_ : snapSpring;
        return spring_.Step(dt, p);
    }

private:
    double viewportHeight_ = 360.0;
    double contentHeight_ = 360.0;
    double rowHeight_ = 90.0;
    double maxScroll_ = 0.0;

    bool dragging_ = false;
    double dragStartPointerY_ = 0.0;
    double dragStartVirtualScroll_ = 0.0;

    VelocityTracker tracker_;
    SpringState spring_;
    const SpringParams* activeSpringParams_ = &snapSpring;
};

// ============================================================================
// 5. Dynamic +1 Row Expansion Geometry Helper
// ============================================================================
// Computes the target expanded height & anti-taskbar upward shift when dragging
// an item over a 4x4 grid that requires opening a new bottom row (e.g. 16->17, 20->21).
struct ExpansionTarget {
    bool shouldExpand = false;
    double targetExtraHeight = 0.0;
    double targetWindowTop = 0.0;
};

inline bool NeedsNewRowForIncomingItem(int existingCount, int cols = 4, int baseRows = 4) noexcept {
    if (cols <= 0 || baseRows <= 0) {
        return false;
    }
    const int baseCapacity = cols * baseRows;
    return existingCount >= baseCapacity && (existingCount % cols == 0);
}

inline ExpansionTarget ComputeExpansionTarget(
    int existingCount,
    double restWindowTop,
    double restWindowHeight,
    double rowHeight,
    double workAreaTop,
    double workAreaBottom,
    int cols = 4,
    int baseRows = 4) noexcept
{
    ExpansionTarget res{};
    res.targetWindowTop = restWindowTop;
    if (!NeedsNewRowForIncomingItem(existingCount, cols, baseRows)) {
        return res;
    }

    res.shouldExpand = true;
    res.targetExtraHeight = rowHeight;

    const double expandedBottom = restWindowTop + restWindowHeight + rowHeight;
    if (expandedBottom > workAreaBottom) {
        const double overflow = expandedBottom - workAreaBottom;
        res.targetWindowTop = std::max(workAreaTop, restWindowTop - overflow);
    }
    return res;
}

// ============================================================================
// 6. 1x1 Collapsed <-> 4x4 Expanded Hover Morph Transition Mathematics
// ============================================================================
inline double SmoothStep(double edge0, double edge1, double x) noexcept {
    if (edge1 <= edge0) return x >= edge1 ? 1.0 : 0.0;
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

struct FoldWindowRect {
    double left = 0.0;
    double top = 0.0;
    double width = 0.0;
    double height = 0.0;
};

// Computes edge-safe interpolated window geometry as foldProgress transitions smoothly in [0, 1]:
// - p = 0: compact 1x1 tile at (anchorLeft, anchorTop)
// - p = 1: full 4x4 grid (plus any +1 row extraExpandH), automatically expanding leftward/upward
//          if anchored near the right or bottom edge of the monitor so it NEVER clips off-screen!
inline FoldWindowRect ComputeFoldWindowRect(
    double foldProgress,
    double anchorLeft,
    double anchorTop,
    double collapsedW,
    double collapsedH,
    double expandedW,
    double expandedH,
    double extraExpandH,
    double workLeft,
    double workTop,
    double workRight,
    double workBottom) noexcept
{
    const double p = std::clamp(foldProgress, 0.0, 1.0);
    const double fullH = expandedH + std::max(0.0, extraExpandH);

    const double expLeft = std::clamp(anchorLeft, workLeft, std::max(workLeft, workRight - expandedW));
    const double expTop = std::clamp(anchorTop, workTop, std::max(workTop, workBottom - fullH));

    FoldWindowRect out{};
    out.width = collapsedW + p * (expandedW - collapsedW);
    out.height = collapsedH + p * (expandedH - collapsedH) + std::max(0.0, extraExpandH);
    out.left = anchorLeft + p * (expLeft - anchorLeft);
    out.top = anchorTop + p * (expTop - anchorTop);
    return out;
}

struct FoldIconTransform {
    double iconLeft = 0.0;
    double iconTop = 0.0;
    double iconSize = 42.0;
    double iconAlpha = 1.0;
    double labelAlpha = 1.0;
};

// Computes smooth Apple-folder-style per-icon morph between 1x1 2x2-mosaic preview (p=0)
// and full 4x4 grid layout (p=1):
// - Items 0..3 glide smoothly from their 2x2 mini-mosaic slots directly to Row 1 full cells.
// - Items >= 4 bloom smoothly with staggered radial scale + opacity fade-in.
// - Labels stay hidden at p=0 (zero squished text) and fade cleanly in as p -> 1.
inline FoldIconTransform ComputeFoldIconMorph(
    int itemIndex,
    int totalItems,
    double foldProgress,
    double tileW,
    double tileH,
    double fullIconLeft,
    double fullIconTop,
    double fullIconSize) noexcept
{
    const double p = std::clamp(foldProgress, 0.0, 1.0);
    FoldIconTransform out{};
    out.labelAlpha = SmoothStep(0.55, 0.96, p);

    if (totalItems == 1 && itemIndex == 0) {
        const double miniSize = fullIconSize;
        const double miniLeft = (tileW - miniSize) * 0.5;
        const double miniTop = (tileH - miniSize) * 0.5;
        out.iconSize = miniSize;
        out.iconLeft = miniLeft + p * (fullIconLeft - miniLeft);
        out.iconTop = miniTop + p * (fullIconTop - miniTop);
        out.iconAlpha = 1.0;
        return out;
    }

    if (itemIndex >= 0 && itemIndex < 4) {
        constexpr double kMiniSize = 26.0;
        constexpr double kMiniGap = 6.0;
        const double mosaicW = 2.0 * kMiniSize + kMiniGap;
        const double mosaicH = 2.0 * kMiniSize + kMiniGap;
        const double startX = (tileW - mosaicW) * 0.5;
        const double startY = (tileH - mosaicH) * 0.5;
        const int mc = itemIndex % 2;
        const int mr = itemIndex / 2;
        const double miniLeft = startX + mc * (kMiniSize + kMiniGap);
        const double miniTop = startY + mr * (kMiniSize + kMiniGap);

        out.iconSize = kMiniSize + p * (fullIconSize - kMiniSize);
        out.iconLeft = miniLeft + p * (fullIconLeft - miniLeft);
        out.iconTop = miniTop + p * (fullIconTop - miniTop);
        out.iconAlpha = 1.0;
        return out;
    }

    // Remaining icons (row >= 1): radial staggered bloom
    const int row = itemIndex / 4;
    const int col = itemIndex % 4;
    const double delay = std::min(0.42, 0.06 + (row + col) * 0.055);
    const double u = SmoothStep(delay, std::min(1.0, delay + 0.42), p);
    const double scale = 0.62 + 0.38 * u;
    const double sz = fullIconSize * scale;
    const double cx = fullIconLeft + fullIconSize * 0.5;
    const double cy = fullIconTop + fullIconSize * 0.5;
    const double drift = (1.0 - u) * -10.0;

    out.iconSize = sz;
    out.iconLeft = cx - sz * 0.5 + drift;
    out.iconTop = cy - sz * 0.5 + drift;
    out.iconAlpha = u;
    return out;
}

} // namespace deskgrid::math
