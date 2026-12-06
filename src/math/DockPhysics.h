#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "math/ScrollPhysics.h"

namespace deskgrid::math {

// ============================================================================
// macOS-Style Floating Dock Magnification & Launch Bounce Physics Engine
// ============================================================================
// Mathematical model:
// 1. Compact-support Raised-Cosine magnification kernel (C1 continuous, zero distant jitter):
//      q_i = min(1, |x_eff - c_i^(0)| / R)
//      S_i* = 1 + (M - 1) * cos^2(pi * q_i / 2)
//    where x_eff = x_cursor * (W_rest / W_current) maps cursor position onto rest coordinates
//    so cursor stays locked over the magnified icon across the entire width with ZERO feedback oscillation!
// 2. Per-icon exact analytical damped spring tracks S_i(t) -> S_i* at any refresh rate (60-240Hz).
// 3. Zero-overlap bottom-aligned layout:
//      W_dyn = sum(s_0 * S_i) + (N - 1) * gap
//      Every adjacent icon pair maintains exact separation == gap on every frame.
// 4. Ballistic damped launch bounce (gravity + coefficient of restitution) for crisp 2-hop macOS click feedback.

struct DockMetrics {
    double baseIconSize = 46.0;       // Resting icon size in DIP (adaptively scales down if Dock gets very wide)
    double maxScale = 1.56;           // Peak magnification factor (46 -> ~72 DIP)
    double iconGap = 10.0;            // Exact gap between adjacent icons in DIP
    double dividerExtraGap = 16.0;    // Extra breathing space around Pinned | Running vertical divider
    double padX = 14.0;               // Capsule horizontal inner padding
    double padY = 8.0;                // Capsule vertical inner padding
    double influenceSlots = 2.35;     // Magnification wave half-width in icon slots
    double topHeadroom = 58.0;        // Transparent headroom above capsule for upward growth + tooltip + bounce
    double sideHeadroom = 96.0;       // Pre-allocated transparent horizontal headroom so SwapChain never resizes during hover!
};

struct DockBounce {
    double height = 0.0;      // Upward bounce offset in DIP (>= 0)
    double velocity = 0.0;    // Upward velocity in DIP/s
    bool active = false;

    void Trigger(double impulseVel = 310.0) noexcept {
        velocity = impulseVel;
        active = true;
    }

    // Ballistic gravity + restitution bounce (2 crisp playful macOS-style hops, then settles to exact 0)
    bool Step(double dt) noexcept {
        if (!active) return false;
        if (dt <= 0.0) return true;
        if (dt > 0.05) dt = 0.05;

        constexpr double kGravity = 1900.0;     // DIP/s^2
        constexpr double kRestitution = 0.46;   // Second hop ~21% height of first
        constexpr double kStopVel = 45.0;

        velocity -= kGravity * dt;
        height += velocity * dt;

        if (height <= 0.0) {
            height = 0.0;
            if (std::abs(velocity) * kRestitution < kStopVel) {
                velocity = 0.0;
                active = false;
                return false;
            }
            velocity = std::abs(velocity) * kRestitution;
        }
        return true;
    }
};

struct DockIconSlot {
    double left = 0.0;     // Relative to center = 0
    double right = 0.0;
    double size = 46.0;
    double scale = 1.0;
    double bounceY = 0.0;  // Upward offset >= 0
};

// Evaluates compact-support C1 raised-cosine magnification kernel in [1.0, maxScale].
inline double DockMagnificationKernel(double distance, double radius, double maxScale) noexcept {
    if (radius <= 1e-6 || maxScale <= 1.0) return 1.0;
    const double q = std::abs(distance) / radius;
    if (q >= 1.0) return 1.0;
    constexpr double kHalfPi = 1.57079632679489661923;
    const double c = std::cos(kHalfPi * q);
    return 1.0 + (maxScale - 1.0) * (c * c);
}

class DockPhysicsController {
public:
    DockMetrics metrics{};
    SpringParams scaleSpringParams{ 28.0, 0.92, 0.002, 0.02 };

    void SetItemCount(int count) {
        SetLayout(count, -1);
    }

    void SetLayout(int count, int dividerAfterIndex) {
        const int n = std::max(0, count);
        const int newDiv = (dividerAfterIndex >= 0 && dividerAfterIndex < n - 1) ? dividerAfterIndex : -1;
        const bool sameCount = (static_cast<int>(scales_.size()) == n);
        const bool sameDiv = (dividerAfterIndex_ == newDiv);
        dividerAfterIndex_ = newDiv;
        if (!sameCount) {
            scales_.resize(static_cast<size_t>(n));
            bounces_.resize(static_cast<size_t>(n));
            slots_.resize(static_cast<size_t>(n));
            for (int i = 0; i < n; ++i) {
                if (scales_[static_cast<size_t>(i)].position < 0.5) {
                    scales_[static_cast<size_t>(i)].SnapTo(1.0);
                }
            }
        }
        if (!sameCount || !sameDiv) {
            RecomputeLayout();
        }
    }

    void ForceRelayout() noexcept {
        RecomputeLayout();
    }

    int ItemCount() const noexcept { return static_cast<int>(scales_.size()); }
    bool HasDivider() const noexcept { return dividerAfterIndex_ >= 0 && dividerAfterIndex_ < ItemCount() - 1; }
    int DividerAfterIndex() const noexcept { return dividerAfterIndex_; }
    double DividerX() const noexcept { return dividerX_; }

    // cursorRelCenterX is cursor X relative to the horizontal center of the Dock bar (in DIP).
    void SetHover(bool active, double cursorRelCenterX) noexcept {
        hoverActive_ = active;
        cursorRelCenterX_ = cursorRelCenterX;
        UpdateTargetScales();
    }

    void TriggerBounce(int index, double impulseVel = 310.0) noexcept {
        if (index >= 0 && index < static_cast<int>(bounces_.size())) {
            bounces_[static_cast<size_t>(index)].Trigger(impulseVel);
        }
    }

    bool Step(double dt) noexcept {
        UpdateTargetScales();
        bool anyActive = false;
        for (auto& s : scales_) {
            if (s.Step(dt, scaleSpringParams)) {
                anyActive = true;
            }
        }
        for (auto& b : bounces_) {
            if (b.Step(dt)) {
                anyActive = true;
            }
        }
        RecomputeLayout();
        return anyActive;
    }

    bool IsAnimating() const noexcept {
        for (const auto& s : scales_) {
            if (s.active) return true;
        }
        for (const auto& b : bounces_) {
            if (b.active) return true;
        }
        return false;
    }

    double RestContentWidth() const noexcept {
        const int n = ItemCount();
        if (n <= 0) return metrics.baseIconSize;
        return n * metrics.baseIconSize + (n - 1) * metrics.iconGap + (HasDivider() ? metrics.dividerExtraGap : 0.0);
    }

    double CurrentContentWidth() const noexcept { return currentContentWidth_; }
    double CurrentCapsuleWidth() const noexcept { return std::max(metrics.baseIconSize, currentContentWidth_) + 2.0 * metrics.padX; }
    double CapsuleHeight() const noexcept { return metrics.baseIconSize + 2.0 * metrics.padY; }

    // Pre-allocated transparent window canvas dimensions (constant during hover -> ZERO SwapChain resize!)
    double MaxDynamicGrowthWidth() const noexcept {
        // Integral of cos^2(pi*q/2) over [-1, 1] is 1.0, so peak extra width <= influenceSlots * baseIconSize * (maxScale - 1)
        return std::max(metrics.sideHeadroom * 2.0,
            (metrics.influenceSlots + 1.0) * metrics.baseIconSize * std::max(0.0, metrics.maxScale - 1.0) + 48.0);
    }

    const std::vector<DockIconSlot>& Slots() const noexcept { return slots_; }

    int HitTestRelCenterX(double relCenterX) const noexcept {
        for (int i = 0; i < static_cast<int>(slots_.size()); ++i) {
            const auto& sl = slots_[static_cast<size_t>(i)];
            const double halfGap = metrics.iconGap * 0.5;
            if (relCenterX >= sl.left - halfGap && relCenterX <= sl.right + halfGap) {
                return i;
            }
        }
        return -1;
    }

    int HitTestInsertionIndex(double relCenterX, int maxSlots = -1) const noexcept {
        const int total = static_cast<int>(slots_.size());
        const int n = (maxSlots >= 0) ? std::min(total, maxSlots) : total;
        if (n == 0) return 0;
        for (int i = 0; i < n; ++i) {
            const auto& sl = slots_[static_cast<size_t>(i)];
            const double mid = (sl.left + sl.right) * 0.5;
            if (relCenterX < mid) return i;
        }
        return n;
    }

private:
    void UpdateTargetScales() noexcept {
        const int n = ItemCount();
        if (n == 0) return;

        if (!hoverActive_) {
            for (auto& s : scales_) {
                s.SetTarget(1.0);
            }
            return;
        }

        const double restW = RestContentWidth();
        const double curW = std::max(restW, currentContentWidth_);
        // Map live cursor coordinate smoothly onto fixed rest coordinate system to prevent positive-feedback oscillation
        const double xEff = cursorRelCenterX_ * (restW / std::max(1.0, curW));
        const double stride = metrics.baseIconSize + metrics.iconGap;
        const double radius = metrics.influenceSlots * stride;
        const bool hasDiv = HasDivider();

        for (int i = 0; i < n; ++i) {
            const double extra = (hasDiv && i > dividerAfterIndex_) ? metrics.dividerExtraGap : 0.0;
            const double restCenter = -restW * 0.5 + metrics.baseIconSize * 0.5 + i * stride + extra;
            const double targetScale = DockMagnificationKernel(xEff - restCenter, radius, metrics.maxScale);
            scales_[static_cast<size_t>(i)].SetTarget(targetScale);
        }
    }

    void RecomputeLayout() noexcept {
        const int n = ItemCount();
        if (n == 0) {
            currentContentWidth_ = metrics.baseIconSize;
            dividerX_ = 0.0;
            return;
        }

        const bool hasDiv = HasDivider();
        double totalW = (n - 1) * metrics.iconGap + (hasDiv ? metrics.dividerExtraGap : 0.0);
        for (int i = 0; i < n; ++i) {
            const double sc = std::clamp(scales_[static_cast<size_t>(i)].position, 0.85, metrics.maxScale + 0.15);
            const double sz = metrics.baseIconSize * sc;
            slots_[static_cast<size_t>(i)].scale = sc;
            slots_[static_cast<size_t>(i)].size = sz;
            slots_[static_cast<size_t>(i)].bounceY = bounces_[static_cast<size_t>(i)].height;
            totalW += sz;
        }

        currentContentWidth_ = totalW;
        double x = -totalW * 0.5;
        for (int i = 0; i < n; ++i) {
            auto& sl = slots_[static_cast<size_t>(i)];
            sl.left = x;
            sl.right = x + sl.size;
            if (hasDiv && i == dividerAfterIndex_) {
                dividerX_ = sl.right + (metrics.iconGap + metrics.dividerExtraGap) * 0.5;
                x += sl.size + metrics.iconGap + metrics.dividerExtraGap;
            } else {
                x += sl.size + metrics.iconGap;
            }
        }
    }

    bool hoverActive_ = false;
    double cursorRelCenterX_ = 0.0;
    double currentContentWidth_ = 46.0;
    int dividerAfterIndex_ = -1;
    double dividerX_ = 0.0;
    std::vector<SpringState> scales_;
    std::vector<DockBounce> bounces_;
    std::vector<DockIconSlot> slots_;
};

} // namespace deskgrid::math
