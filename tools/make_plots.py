"""Generate assets/spring_damping.svg and assets/rubber_band.svg using the exact
formulas of src/math/ScrollPhysics.h (SpringState::Step, RubberBandForward/Inverse)."""
import math, sys
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

out = sys.argv[1]
BG, FG, GRID, CYAN = "#0b1220", "#e2e8f0", "#1e293b", "#22d3ee"
plt.rcParams.update({
    "svg.fonttype": "path", "font.family": "DejaVu Sans",
    "figure.facecolor": BG, "axes.facecolor": BG, "savefig.facecolor": BG,
    "axes.edgecolor": "#334155", "axes.labelcolor": FG, "text.color": FG,
    "xtick.color": "#94a3b8", "ytick.color": "#94a3b8", "grid.color": GRID,
})

def step(u0, v0, w, z, dt):
    """Exact closed-form of SpringState::Step (u = x - target)."""
    z = max(0.05, z)
    if abs(z - 1.0) < 1e-5:
        e = math.exp(-w*dt); A = u0; B = v0 + w*u0
        return (A + B*dt)*e
    if z < 1.0:
        wd = w*math.sqrt(1 - z*z); dec = math.exp(-z*w*dt)
        A = u0; B = (v0 + z*w*u0)/wd
        return dec*(A*math.cos(wd*dt) + B*math.sin(wd*dt))
    sq = math.sqrt(z*z - 1); r1 = -w*(z - sq); r2 = -w*(z + sq)
    c1 = (v0 - r2*u0)/(r1 - r2); c2 = u0 - c1
    return c1*math.exp(r1*dt) + c2*math.exp(r2*dt)

# ---- spring plot ----
w = 22.0  # SpringParams::omega0 default
t = np.linspace(0, 0.8, 600)
cases = [(0.40, "underdamped  ζ = 0.40", "#f472b6"),
         (0.85, "subtle bounce  ζ = 0.85", "#a78bfa"),
         (1.00, "critical  ζ = 1.00 (default)", CYAN),
         (2.00, "overdamped  ζ = 2.00", "#fbbf24")]
fig, ax = plt.subplots(figsize=(8.4, 4.4))
ax.axhline(0, color="#475569", lw=1, ls="--")
for z, lab, c in cases:
    ax.plot(t*1000, [step(1.0, 0.0, w, z, ti) for ti in t], color=c, lw=2.4, label=lab)
ax.set_xlabel("time  t  (ms)"); ax.set_ylabel("normalised displacement  u(t) / u₀")
ax.set_title("Closed-form damped spring  (ω₀ = 22 rad/s, u′(0) = 0)", color=FG, fontsize=12, pad=10)
ax.grid(True, lw=0.6); ax.set_xlim(0, 800)
leg = ax.legend(frameon=True, facecolor="#111a2e", edgecolor="#334155", fontsize=9)
for tx in leg.get_texts(): tx.set_color(FG)
fig.tight_layout(); fig.savefig(f"{out}/spring_damping.svg", format="svg", metadata={"Date": None}); plt.close(fig)

# ---- rubber band ----
def fwd(d, D, c=0.55):
    cd = c*d; return cd*D/(cd + D)
D, c = 352.0, 0.55
d = np.linspace(0, 1500, 800)
fig, ax = plt.subplots(figsize=(8.4, 4.4))
ax.plot(d, d, color="#64748b", lw=1.6, ls=":", label="no damping  f(d) = d")
ax.axhline(D, color="#f472b6", lw=1.4, ls="--", label="asymptote  f → D")
ax.plot(d, fwd(d, D, c), color=CYAN, lw=2.8, label="f(d) = c·d·D / (c·d + D),  c = 0.55")
ax.annotate("slope f′(0) = c = 0.55", xy=(60, fwd(60, D, c)), xytext=(260, 70), color=FG, fontsize=9,
            arrowprops=dict(arrowstyle="->", color="#94a3b8"))
ax.set_xlabel("raw overscroll  d  (px)"); ax.set_ylabel("visual overscroll  f(d)  (px)")
ax.set_title("Rubber-band damping  (illustrative D = 352 px viewport)", color=FG, fontsize=12, pad=10)
ax.set_xlim(0, 1500); ax.set_ylim(0, 420); ax.grid(True, lw=0.6)
leg = ax.legend(frameon=True, facecolor="#111a2e", edgecolor="#334155", fontsize=9, loc="lower right")
for tx in leg.get_texts(): tx.set_color(FG)
fig.tight_layout(); fig.savefig(f"{out}/rubber_band.svg", format="svg", metadata={"Date": None}); plt.close(fig)
print("ok")
