#!/usr/bin/env python3
"""Concept diagrams for the slides (vector PDF, Chinese labels)."""
import os

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Rectangle

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "assets")

# Chinese font available on this host
plt.rcParams["font.sans-serif"] = ["Noto Sans CJK SC", "Noto Sans CJK JP",
                                   "DejaVu Sans"]
plt.rcParams["axes.unicode_minus"] = False

HOT = "#2f6db5"
COLD = "#b8c0cc"
WARN = "#c0392b"
SOFT = "#e8eef7"


def box(ax, x, y, w, h, text, fc, tc="white", fs=9, ec="none", lw=0):
    ax.add_patch(FancyBboxPatch((x, y), w, h,
                                boxstyle="round,pad=0.02,rounding_size=0.06",
                                fc=fc, ec=ec, lw=lw))
    ax.text(x + w / 2, y + h / 2, text, ha="center", va="center",
            fontsize=fs, color=tc)


def arrow(ax, x1, y1, x2, y2, color="#444", lw=1.4, style="-|>", ls="-"):
    ax.add_patch(FancyArrowPatch((x1, y1), (x2, y2), arrowstyle=style,
                                 mutation_scale=12, color=color, lw=lw,
                                 linestyle=ls,
                                 shrinkA=2, shrinkB=2))


def fig_lru():
    """A cold scan walks the whole cache and evicts every hot block."""
    fig, ax = plt.subplots(figsize=(7.4, 2.5))
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 3.4)
    ax.axis("off")

    ax.text(0.05, 3.15, "全局 LRU：一次冷扫描把热点全部挤出去",
            fontsize=11, fontweight="bold", color=WARN)

    # buffer row
    n = 10
    x0, w, gap = 0.35, 0.72, 0.12
    y = 1.55
    for i in range(n):
        hot = i < 6
        box(ax, x0 + i * (w + gap), y, w, 0.62,
            "热" if hot else "冷", HOT if hot else COLD,
            "white" if hot else "#333", fs=8)

    ax.text(0.35, y - 0.28, "缓存中原本驻留的热点块（30 块全满）",
            fontsize=7.5, color="#444")

    # scanner arrow
    arrow(ax, 0.1, 2.55, 9.7, 2.55, color=WARN, lw=1.8, style="-|>")
    ax.text(5.0, 2.72, "顺序扫描 200 个冷块（每个只用一次）",
            ha="center", fontsize=8, color=WARN)

    # evicted marks
    for i in range(n):
        ax.plot([x0 + i * (w + gap) + w / 2] * 2,
                [y - 0.05, y + 0.67], color=WARN, lw=1.0, alpha=0.55)
    ax.text(5.0, 0.72, "结果：36 块的工作集 > 30 块缓存，循环扫描时命中率跌到 0%",
            ha="center", fontsize=8.5, color=WARN, fontweight="bold")

    fig.tight_layout()
    fig.savefig(os.path.join(OUT, "diag_lru.pdf"), bbox_inches="tight")
    plt.close(fig)


def fig_s3fifo():
    """Small / Main / Ghost layout."""
    fig, ax = plt.subplots(figsize=(7.4, 2.9))
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 4.0)
    ax.axis("off")

    ax.text(0.05, 3.75, "S3-FIFO：新块先进“试用区”，反复访问才晋升“常住区”",
            fontsize=11, fontweight="bold", color=HOT)

    # new block
    box(ax, 0.15, 2.35, 1.15, 0.75, "新块\n读入", "#f0f3f8", "#333", fs=8)
    arrow(ax, 1.32, 2.72, 1.85, 2.72)

    # Small queue (3 slots)
    ax.text(1.95, 3.28, "Small 试用区（约 10%，3 块）", fontsize=8, color="#444")
    for i in range(3):
        box(ax, 1.95 + i * 0.86, 2.35, 0.78, 0.75, "冷", COLD, "#333", fs=8)

    # promotion arrow
    arrow(ax, 4.65, 2.72, 5.55, 2.72, color=HOT, lw=1.6)
    ax.text(5.10, 2.86, "再访问\n晋升", ha="center", fontsize=7.5, color=HOT)

    # Main queue (7 slots)
    ax.text(5.65, 3.28, "Main 常住区（约 90%，27 块）", fontsize=8, color=HOT)
    for i in range(7):
        box(ax, 5.65 + i * 0.58, 2.35, 0.52, 0.75, "热", HOT, "white", fs=7)

    # ghost queue
    box(ax, 1.95, 1.05, 2.35, 0.62, "Ghost 幽灵队列\n只存块号，不占 1KB 数据",
        "#fdf3e3", "#8a5a00", fs=7.5)
    arrow(ax, 2.35, 2.33, 2.35, 1.70, color="#8a5a00", lw=1.3)
    ax.text(2.48, 2.0, "没被再访问\n直接降级", fontsize=7, color="#8a5a00")

    # ghost hit back to main
    arrow(ax, 4.35, 1.36, 6.0, 2.33, color="#8a5a00", lw=1.3, ls="--")
    ax.text(5.2, 1.62, "幽灵命中 → 直接进 Main", fontsize=7, color="#8a5a00")

    ax.text(0.15, 0.35,
            "效果：一次性冷块在 Small 里停留很短，不会污染 Main 中的热点",
            fontsize=8.5, color="#333")
    fig.tight_layout()
    fig.savefig(os.path.join(OUT, "diag_s3fifo.pdf"), bbox_inches="tight")
    plt.close(fig)


def fig_workloads():
    """The four workload shapes, so the audience can read Table 1."""
    fig, axes = plt.subplots(1, 4, figsize=(7.6, 1.95),
                             gridspec_kw={"wspace": 0.32})
    titles = ["W1 RAG 混合\n70% 热点 + 30% 冷扫",
              "W2 突发\n热 70 / 冷 50 交替",
              "W3 循环扫描\n36 块 > 缓存 30",
              "W4 四核并发\n4 进程"]
    for ax, t in zip(axes, titles):
        ax.set_title(t, fontsize=8.2, pad=4, linespacing=1.35)
        ax.set_xticks([]); ax.set_yticks([])
        for s in ax.spines.values():
            s.set_visible(False)

    # W1: hot spikes + occasional cold
    axes[0].bar(range(20),
                [8, 6, 9, 5, 7, 8, 6, 9, 5, 7, 8, 6, 9, 5, 7, 8, 6, 9, 5, 7],
                color=HOT, width=0.7)
    axes[0].bar([20], [2], color=COLD, width=0.7)
    axes[0].set_ylim(0, 10)

    # W2: alternating bursts
    heights = []
    colors = []
    for i in range(20):
        if (i // 5) % 2 == 0:
            heights.append(8); colors.append(HOT)
        else:
            heights.append(3); colors.append(COLD)
    axes[1].bar(range(20), heights, color=colors, width=0.7)
    axes[1].set_ylim(0, 10)

    # W3: sawtooth, each round re-reads the same 36 blocks
    axes[2].bar(range(20), [6] * 20, color=COLD, width=0.7)
    axes[2].axhline(5, color=WARN, lw=1, ls="--")
    axes[2].text(1, 5.15, "缓存容量", fontsize=6, color=WARN)
    axes[2].set_ylim(0, 10)

    # W4: four lanes
    for i, (y, c) in enumerate([(7.5, HOT), (5.5, HOT), (3.5, HOT), (1.5, HOT)]):
        axes[3].add_patch(Rectangle((0, y - 0.8), 20, 1.6, fc=c, alpha=0.75))
        axes[3].text(10, y, f"CPU{i}", ha="center", va="center",
                     fontsize=6, color="white")
    axes[3].set_ylim(0, 10)

    fig.subplots_adjust(left=0.01, right=0.99, top=0.74, bottom=0.03)
    fig.savefig(os.path.join(OUT, "diag_workloads.pdf"))
    plt.close(fig)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    fig_lru()
    fig_s3fifo()
    fig_workloads()
    print("diagrams written to", OUT)
