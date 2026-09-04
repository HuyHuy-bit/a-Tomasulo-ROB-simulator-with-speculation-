#!/usr/bin/env python3
"""Plots docs/ipc.png from live sim_inorder / sim_tomasulo / sim_rob runs."""

import re
import subprocess
import sys

import matplotlib
matplotlib.use("Agg")  # no display in CI or over ssh
import matplotlib.pyplot as plt

DENSITIES = [10, 30, 50, 70, 90]
WIDTHS = [1, 2, 4, 8]
ROB_SIZE = 64
TRACE = "traces/trace_dep{}.txt"

INORDER = "src/inorder/sim_inorder"
TOMASULO = "src/tomasulo/sim_tomasulo"
ROB = "src/rob_spec/sim_rob"


def ipc(*cmd):
    out = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, check=True).stdout
    m = re.search(r"^IPC: ([\d.]+)", out, re.M)
    if not m:
        sys.exit("no IPC line from: " + " ".join(str(c) for c in cmd))
    return float(m.group(1))


def main():
    dep_series = {
        "in-order": [ipc(INORDER, TRACE.format(d)) for d in DENSITIES],
        "Tomasulo": [ipc(TOMASULO, TRACE.format(d)) for d in DENSITIES],
        "ROB + speculation": [ipc(ROB, TRACE.format(d)) for d in DENSITIES],
    }
    trace50 = TRACE.format(50)
    width_series = {
        "Tomasulo": [ipc(TOMASULO, trace50, w, w, w) for w in WIDTHS],
        "ROB, disambiguated": [ipc(ROB, trace50, w, w, w, ROB_SIZE, 1) for w in WIDTHS],
        "ROB, in-order memory": [ipc(ROB, trace50, w, w, w, ROB_SIZE, 0) for w in WIDTHS],
    }
    inorder50 = ipc(INORDER, trace50)

    # one colour per engine across both panels
    colour = {"in-order": "#4c72b0", "Tomasulo": "#dd8452", "ROB + speculation": "#55a868"}

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(11, 4.2))

    for label, ys in dep_series.items():
        ax1.plot(DENSITIES, ys, marker="o", color=colour[label], label=label)
    ax1.annotate(
        f"{dep_series['ROB + speculation'][2] / dep_series['in-order'][2]:.2f}x in-order",
        xy=(50, dep_series["ROB + speculation"][2]), xytext=(44, 0.95),
        fontsize=8, arrowprops=dict(arrowstyle="->", lw=0.8))
    ax1.set_xlabel("dep_percent (chance a source reuses a recent dst)")
    ax1.set_ylabel("IPC")
    ax1.set_title("IPC vs dependency density (1-wide)")
    ax1.set_xticks(DENSITIES)
    ax1.set_ylim(0, 1.15)

    styles = {"Tomasulo": ("#dd8452", "-"), "ROB, disambiguated": ("#55a868", "-"),
              "ROB, in-order memory": ("#55a868", "--")}
    for label, ys in width_series.items():
        c, ls = styles[label]
        ax2.plot(WIDTHS, ys, marker="o", color=c, ls=ls, label=label)
    ax2.axhline(inorder50, ls=":", lw=1.2, color=colour["in-order"], label="in-order (1-wide)")
    gain = width_series["ROB, disambiguated"][2] / width_series["ROB, in-order memory"][2] - 1
    ax2.annotate(f"+{gain * 100:.1f}% from\nmemory disambiguation",
                 xy=(4, width_series["ROB, disambiguated"][2]), xytext=(1.6, 2.25),
                 fontsize=8, arrowprops=dict(arrowstyle="->", lw=0.8))
    ax2.set_xlabel("issue = CDB width = RS scale")
    ax2.set_ylabel("IPC")
    ax2.set_title(f"IPC vs machine width (dep50, ROB={ROB_SIZE})")
    ax2.set_xscale("log", base=2)
    ax2.set_xticks(WIDTHS)
    ax2.set_xticklabels([str(w) for w in WIDTHS])
    ax2.set_ylim(0, 2.7)

    for ax in (ax1, ax2):
        ax.grid(alpha=0.3)
        ax.legend(fontsize=8, loc="lower left")
    fig.suptitle("Synthetic traces with controlled dependency density, 5000 instructions, seed 42", fontsize=9)
    fig.tight_layout()
    fig.savefig("docs/ipc.png", dpi=140)
    print("wrote docs/ipc.png")


if __name__ == "__main__":
    main()
