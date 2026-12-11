#!/usr/bin/env python3
"""Render the AI-Lab result figures from docs/ai-lab/results/summary.json.

Figures (PDF vector, embedded in the LaTeX report and the slides):
  fig_hitrate.pdf    hit rate per workload per policy
  fig_diskread.pdf   disk-read reduction relative to LRU
  fig_time.pdf       wall time (r_time) per workload per policy
"""
import json
import os

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "assets")
RES = os.path.join(HERE, "results", "summary.json")

POLICY_LABEL = {
    "lru": "LRU (baseline)",
    "sieve": "SIEVE",
    "s3fifo10": "S3-FIFO (10%)",
    "s3fifo20": "S3-FIFO (20%)",
}
POLICY_COLOR = {
    "lru": "#9aa4b2",
    "sieve": "#4aa3c7",
    "s3fifo10": "#2f6db5",
    "s3fifo20": "#1b3f73",
}
WORKLOAD_LABEL = {
    1: "W1 RAG mix",
    2: "W2 KVCache burst",
    3: "W3 loop scan",
    4: "W4 4-core",
}


def load():
    with open(RES) as f:
        return json.load(f)


def grouped_bars(summary, metric_key, ylabel, fname, scale=1.0, title=None):
    policies = [p for p in POLICY_LABEL if p in summary]
    workloads = [1, 2, 3, 4]
    n = len(policies)
    width = 0.8 / n
    x = np.arange(len(workloads))
    fig, ax = plt.subplots(figsize=(7.2, 3.6))
    for i, pol in enumerate(policies):
        vals = [summary[pol][str(w)][metric_key] / scale for w in workloads]
        offs = x - 0.4 + width * (i + 0.5)
        bars = ax.bar(offs, vals, width, label=POLICY_LABEL[pol],
                      color=POLICY_COLOR[pol])
        for b, v in zip(bars, vals):
            ax.text(b.get_x() + b.get_width() / 2,
                    b.get_height() + (1.2 if v >= 0 else -4.2),
                    f"{v:.0f}", ha="center", va="bottom", fontsize=7)
    ax.set_xticks(x)
    ax.set_xticklabels([WORKLOAD_LABEL[w] for w in workloads])
    ax.set_ylabel(ylabel)
    if title:
        ax.set_title(title)
    ax.legend(fontsize=8, ncol=len(policies), loc="upper center",
              bbox_to_anchor=(0.5, -0.12), frameon=False)
    ax.spines[["top", "right"]].set_visible(False)
    ax.grid(axis="y", linestyle=":", alpha=0.4)
    fig.tight_layout()
    path = os.path.join(OUT, fname)
    fig.savefig(path, bbox_inches="tight")
    plt.close(fig)
    print("wrote", path)


def diskread_reduction(summary):
    if "lru" not in summary:
        return
    policies = [p for p in POLICY_LABEL if p in summary]
    workloads = [1, 2, 3, 4]
    n = len(policies)
    width = 0.8 / n
    x = np.arange(len(workloads))
    fig, ax = plt.subplots(figsize=(7.2, 3.6))
    for i, pol in enumerate(policies):
        vals = []
        for w in workloads:
            base = summary["lru"][str(w)]["disk_reads"]
            cur = summary[pol][str(w)]["disk_reads"]
            vals.append((base - cur) / base * 100 if base else 0)
        offs = x - 0.4 + width * (i + 0.5)
        bars = ax.bar(offs, vals, width, label=POLICY_LABEL[pol],
                      color=POLICY_COLOR[pol])
        for b, v in zip(bars, vals):
            if v >= 0:
                ax.text(b.get_x() + b.get_width() / 2, v + 1.0,
                        f"{v:.0f}%", ha="center", va="bottom", fontsize=7)
            else:
                # put the label just inside the (small) negative bar
                ax.text(b.get_x() + b.get_width() / 2, v + 0.6,
                        f"{v:.0f}%", ha="center", va="bottom", fontsize=7)
    ax.axhline(0, color="black", linewidth=0.8)
    lo = min(0, min(ax.get_ylim()))
    ax.set_ylim(lo - 4, ax.get_ylim()[1])
    ax.set_xticks(x)
    ax.set_xticklabels([WORKLOAD_LABEL[w] for w in workloads])
    ax.set_ylabel("Disk read reduction vs LRU (%)")
    ax.legend(fontsize=8, ncol=len(policies), loc="upper center",
              bbox_to_anchor=(0.5, -0.12), frameon=False)
    ax.spines[["top", "right"]].set_visible(False)
    ax.grid(axis="y", linestyle=":", alpha=0.4)
    fig.tight_layout()
    path = os.path.join(OUT, "fig_diskread.pdf")
    fig.savefig(path, bbox_inches="tight")
    plt.close(fig)
    print("wrote", path)


def main():
    os.makedirs(OUT, exist_ok=True)
    summary = load()
    grouped_bars(summary, "hit_pct", "Hit rate (%)", "fig_hitrate.pdf")
    grouped_bars(summary, "lock_tas", "bcache lock #test-and-set",
                 "fig_locktas.pdf")
    diskread_reduction(summary)


if __name__ == "__main__":
    main()
