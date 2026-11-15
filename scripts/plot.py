#!/usr/bin/env python3
"""results/run1 의 CSV에서 차트 7장을 만들어 docs/img/ 에 저장한다. matplotlib이 필요하다.

    python scripts/plot.py            # run1 사용
    python scripts/plot.py run2

차트에 쓰인 값은 전부 CSV의 median 열(rep 간 중앙값)이다. 같은 값이 results/summary.md 표에 있다.
"""
import csv
import glob
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = sys.argv[1] if len(sys.argv) > 1 else "run1"
OUT = os.path.join(ROOT, "docs", "img")

# 색: 계열 구분용 고정 순서 (색각 이상 구분 검증을 통과한 조합). 글자는 항상 먹색 계열.
SERIES = ["#2a78d6", "#eb6834", "#1baf7a", "#eda100", "#e87ba4"]
SURFACE, INK, INK2, GRID = "#fcfcfb", "#0b0b0b", "#52514e", "#e4e3df"

plt.rcParams.update({
    "figure.facecolor": SURFACE, "axes.facecolor": SURFACE, "savefig.facecolor": SURFACE,
    "font.size": 10, "text.color": INK, "axes.labelcolor": INK2, "axes.edgecolor": GRID,
    "xtick.color": INK2, "ytick.color": INK2, "axes.grid": True, "grid.color": GRID, "grid.linewidth": 0.8,
    "axes.spines.top": False, "axes.spines.right": False, "axes.titlesize": 12, "axes.titleweight": "bold",
    "axes.titlelocation": "left", "legend.frameon": False, "axes.axisbelow": True,
})


def load():
    rows = {}
    for path in sorted(glob.glob(os.path.join(ROOT, "results", RUN, "*.csv"))):
        with open(path, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                rows[(r["bench"], r["case"], r["variant"], int(r["n"]), r["metric"])] = float(r["median"])
    return rows


def series(rows, bench, case, variant, metric="ns_per_op"):
    pts = sorted((k[3], v) for k, v in rows.items() if k[:3] == (bench, case, variant) and k[4] == metric)
    return [p[0] for p in pts], [p[1] for p in pts]


def fmt(v):
    return f"{v:,.0f}" if v >= 100 else (f"{v:.1f}" if v >= 10 else f"{v:.2f}")


def end_labels(ax, items, min_gap=0.085):
    """선의 오른쪽 끝에 이름과 값을 적는다. 글자가 겹치지 않게 세로 간격을 벌린다 (로그 축 기준)."""
    import math
    items = sorted(items, key=lambda it: it[1])
    placed = []
    for x, y, text in items:
        ly = math.log10(y)
        if placed and ly - placed[-1] < min_gap:
            ly = placed[-1] + min_gap
        placed.append(ly)
        ax.annotate(text, xy=(x, y), xytext=(x * 1.35, 10 ** ly), va="center", fontsize=9, color=INK,
                    annotation_clip=False)


def cache_marks(ax, positions):
    for x, label in positions:
        ax.axvline(x, color=INK2, linewidth=0.8, alpha=0.5)
        ax.text(x, 1.01, label, transform=ax.get_xaxis_transform(), ha="center", va="bottom", fontsize=8, color=INK2)


def chart_struct_layout(rows):
    fig, ax = plt.subplots(figsize=(8.6, 4.6))
    variants = [("fat_aos", "fat_aos  152 B"), ("fixed_aos", "fixed_aos  96 B"), ("padded_aos", "padded_aos  40 B"),
                ("packed_aos", "packed_aos  24 B"), ("hot_only", "hot_only  16 B")]
    labels = []
    for (name, label), color in zip(variants, SERIES):
        x, y = series(rows, "04_struct_layout", "risk_scan", name)
        ax.plot(x, y, color=color, linewidth=2, solid_capstyle="round", label=label)
        ax.plot(x[-1], y[-1], "o", color=color, markersize=7, markeredgecolor=SURFACE, markeredgewidth=1.5)
        labels.append((x[-1], y[-1], f"{label.split()[0]}  {fmt(y[-1])}"))
    end_labels(ax, labels)
    ax.set_xscale("log", base=2)
    ax.set_yscale("log")
    ax.set_yticks([0.25, 0.5, 1, 2, 4, 8])
    ax.set_yticklabels(["0.25", "0.5", "1", "2", "4", "8"])
    ax.set_xticks([2 ** e for e in range(8, 24, 3)])
    ax.set_xticklabels(["256", "2K", "16K", "131K", "1M", "8.4M"])
    ax.set_xlabel("orders scanned (N)")
    ax.set_ylabel("ns per order (median of reps)")
    ax.set_title("Risk scan: sum of price x qty over N orders, by struct layout", pad=14)
    ax.legend(loc="upper left", fontsize=9)
    ax.margins(x=0.02)
    fig.subplots_adjust(right=0.80)
    fig.savefig(os.path.join(OUT, "struct_layout_sweep.png"), dpi=150)
    plt.close(fig)


def chart_order_lookup(rows):
    fig, ax = plt.subplots(figsize=(8.6, 4.6))
    variants = ["unordered_map", "flat_table", "dense_vector"]
    labels = []
    for name, color in zip(variants, SERIES):
        x, y = series(rows, "01_order_lookup", "uniform_chained", name)
        ax.plot(x, y, color=color, linewidth=2, marker="o", markersize=7, markeredgecolor=SURFACE,
                markeredgewidth=1.5, label=name)
        labels.append((x[-1], y[-1], f"{name}  {fmt(y[-1])}"))
    end_labels(ax, labels, min_gap=0.11)
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_yticks([2, 5, 10, 20, 50, 100, 200])
    ax.set_yticklabels(["2", "5", "10", "20", "50", "100", "200"])
    ax.set_xticks([1e3, 1e4, 1e5, 1e6, 4e6])
    ax.set_xticklabels(["1K", "10K", "100K", "1M", "4M"])
    ax.set_xlabel("live orders (N)")
    ax.set_ylabel("ns per lookup (median of reps)")
    ax.set_title("Order lookup by id, one lookup at a time (chained)", pad=14)
    ax.legend(loc="upper left", fontsize=9)
    fig.subplots_adjust(right=0.78)
    fig.savefig(os.path.join(OUT, "order_lookup_chained.png"), dpi=150)
    plt.close(fig)


def chart_allocation_tail(rows):
    """백분위마다 new/delete와 pool의 값을 점 두 개로 찍고 선으로 잇는다 (로그 축)."""
    n = 100_000
    panels = [("fill", "First N allocations (heap is growing)"), ("churn_alloc", "Steady state (alloc/free interleaved)")]
    metrics = [("p50_ns", "p50"), ("p99_ns", "p99"), ("p999_ns", "p99.9"), ("max_ns", "max")]
    fig, axes = plt.subplots(1, 2, figsize=(9.6, 3.6), sharey=True)
    for ax, (case, title) in zip(axes, panels):
        for i, (metric, label) in enumerate(metrics):
            a = rows[("03_allocation", case, "new_delete", n, metric)]
            b = rows[("03_allocation", case, "pool", n, metric)]
            ypos = len(metrics) - 1 - i
            ax.plot([a, b], [ypos, ypos], color=GRID, linewidth=2, zorder=1)
            ax.plot(a, ypos, "o", color=SERIES[0], markersize=9, markeredgecolor=SURFACE, markeredgewidth=1.5,
                    zorder=3, label="new / delete" if i == 0 else None)
            ax.plot(b, ypos, "o", color=SERIES[1], markersize=9, markeredgecolor=SURFACE, markeredgewidth=1.5,
                    zorder=3, label="pool" if i == 0 else None)
            hi, lo = (a, b) if a >= b else (b, a)
            ax.annotate(f"{hi:,.0f}", xy=(hi, ypos), xytext=(7, 0), textcoords="offset points", va="center", fontsize=9)
            if hi / lo > 1.6:
                ax.annotate(f"{lo:,.0f}", xy=(lo, ypos), xytext=(-7, 0), textcoords="offset points", va="center",
                            ha="right", fontsize=9)
        ax.set_xscale("log")
        ax.set_xlim(4, 400_000)
        ax.set_yticks(range(len(metrics)))
        ax.set_yticklabels([m[1] for m in reversed(metrics)])
        ax.set_ylim(-0.6, len(metrics) - 0.4)
        ax.grid(axis="y", visible=False)
        ax.set_xlabel("ns per allocation (includes ~20 ns timer cost)")
        ax.set_title(title, fontsize=10, pad=8)
    handles, names = axes[0].get_legend_handles_labels()
    fig.legend(handles, names, loc="upper right", ncol=2, fontsize=9, bbox_to_anchor=(0.99, 0.995))
    fig.suptitle("Allocation latency distribution, 100,000 order slots", x=0.02, ha="left", fontweight="bold", fontsize=12)
    fig.tight_layout(rect=(0, 0, 1, 0.93))
    fig.savefig(os.path.join(OUT, "allocation_tail.png"), dpi=150)
    plt.close(fig)


def chart_end_to_end(rows):
    names = [("v0_naive", "v0  baseline (std library defaults)"), ("v1_from_chars", "v1  + from_chars parsing"),
             ("v2_symbol_id", "v2  + integer symbol ids"), ("v3_dense_orders", "v3  + dense order array"),
             ("v4_enum_results", "v4  + enum results")]
    vals = [next(v for k, v in rows.items() if k[0] == "08_end_to_end" and k[1] == "ladder" and k[2] == key
                 and k[4] == "ns_per_op") for key, _ in names]
    fig, ax = plt.subplots(figsize=(9.6, 3.4))
    ypos = list(range(len(names)))[::-1]
    ax.barh(ypos, vals, height=0.5, color=SERIES[0])
    for y, v in zip(ypos, vals):
        ax.annotate(f"{fmt(v)} ns  (x{vals[0] / v:.1f})" if v != vals[0] else f"{fmt(v)} ns", xy=(v, y), xytext=(6, 0),
                    textcoords="offset points", va="center", fontsize=9)
    ax.set_yticks(ypos)
    ax.set_yticklabels([label for _, label in names])
    ax.tick_params(axis="y", colors=INK, length=0)
    ax.set_xlim(0, max(vals) * 1.22)
    ax.grid(axis="y", visible=False)
    ax.set_xlabel("ns per message (median of reps, 3,000,000 messages)")
    ax.set_title("End to end: the same message stream through five OMS versions", pad=10)
    fig.tight_layout()
    fig.savefig(os.path.join(OUT, "end_to_end_ladder.png"), dpi=150)
    plt.close(fig)


def chart_matching_ladder(rows):
    names = [("v0_naive", "v0  baseline (std library defaults)"), ("v1_int_index", "v1  + integer account/symbol ids"),
             ("v2_dense_orders", "v2  + dense order array"), ("v3_intrusive_queue", "v3  + intrusive price queue"),
             ("v4_tick_array", "v4  + tick-indexed price array"), ("v5_live_list", "v5  + live-order list for kill")]
    vals = [next(v for k, v in rows.items() if k[0] == "09_matching" and k[1] == "ladder" and k[2] == key
                 and k[4] == "ns_per_op") for key, _ in names]
    n = next(k[3] for k in rows if k[0] == "09_matching" and k[1] == "ladder")
    fig, ax = plt.subplots(figsize=(9.6, 3.8))
    ypos = list(range(len(names)))[::-1]
    ax.barh(ypos, vals, height=0.5, color=SERIES[0])
    for y, v in zip(ypos, vals):
        ax.annotate(f"{fmt(v)} ns  (x{vals[0] / v:.1f})" if v != vals[0] else f"{fmt(v)} ns", xy=(v, y), xytext=(6, 0),
                    textcoords="offset points", va="center", fontsize=9)
    ax.set_yticks(ypos)
    ax.set_yticklabels([label for _, label in names])
    ax.tick_params(axis="y", colors=INK, length=0)
    ax.set_xlim(0, max(vals) * 1.22)
    ax.grid(axis="y", visible=False)
    ax.set_xlabel(f"ns per message (median of reps, {n:,} messages)")
    ax.set_title("Matching engine: the same message stream through six versions", pad=10)
    fig.tight_layout()
    fig.savefig(os.path.join(OUT, "matching_ladder.png"), dpi=150)
    plt.close(fig)


def chart_kill_switch(rows):
    fig, ax = plt.subplots(figsize=(8.6, 4.6))
    variants = [("v0_naive", "v0  scan hash map + sort"), ("v2_dense_orders", "v2  scan order array"),
                ("v5_live_list", "v5  walk live-order list")]
    labels = []
    for (name, label), color in zip(variants, SERIES):
        x, y = series(rows, "09_matching", "kill", name, metric="kill_ns")
        y = [v / 1000 for v in y]
        ax.plot(x, y, color=color, linewidth=2, marker="o", markersize=7, markeredgecolor=SURFACE,
                markeredgewidth=1.5, label=label)
        labels.append((x[-1], y[-1], f"{name.split('_')[0]}  {fmt(y[-1])} µs"))
    end_labels(ax, labels, min_gap=0.11)
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_yticks([30, 100, 300, 1000, 3000, 10000, 30000])
    ax.set_yticklabels(["30", "100", "300", "1,000", "3,000", "10,000", "30,000"])
    ax.set_ylim(25, 40000)
    ax.set_xticks([1e4, 1e5, 1e6, 4e6])
    ax.set_xticklabels(["10K", "100K", "1M", "4M"])
    ax.set_xlabel("finished orders already in the store")
    ax.set_ylabel("µs for one Kill ON (median of reps)")
    ax.set_title("Kill switch: cancel 1,000 live orders, by store size", pad=14)
    ax.legend(loc="upper left", fontsize=9)
    fig.subplots_adjust(right=0.80)
    fig.savefig(os.path.join(OUT, "kill_switch.png"), dpi=150)
    plt.close(fig)


def chart_gateway_chunks(rows):
    fig, ax = plt.subplots(figsize=(8.6, 4.6))
    variants = [("g0_naive", "g0  string buffer + substr + stoll"), ("g0x_erase_each", "g0x  g0, erase after each msg"),
                ("g1_view", "g1  + string_view messages"), ("g2_from_chars", "g2  + from_chars fields"),
                ("g3_direct_chunk", "g3  + parse straight from chunk"), ("g4_fixed_digits", "g4  + fixed-width digit loop")]
    colors = [SERIES[0], INK2, SERIES[1], SERIES[2], SERIES[3], SERIES[4]]
    labels = []
    for (name, label), color in zip(variants, colors):
        x, y = series(rows, "10_gateway", "chunk_fixed", name)
        style = "--" if name.startswith("g0x") else "-"
        ax.plot(x, y, style, color=color, linewidth=2, marker="o", markersize=6, markeredgecolor=SURFACE,
                markeredgewidth=1.5, label=label)
        labels.append((x[-1], y[-1], f"{name.split('_')[0]}  {fmt(y[-1])}"))
    end_labels(ax, labels, min_gap=0.075)
    ax.set_xscale("log", base=2)
    ax.set_yscale("log")
    ax.set_yticks([20, 50, 100, 200, 500])
    ax.set_yticklabels(["20", "50", "100", "200", "500"])
    xs = series(rows, "10_gateway", "chunk_fixed", "g0_naive")[0]
    ax.set_xticks(xs)
    ax.set_xticklabels([f"{v:,}" for v in xs])
    ax.set_xlabel("bytes per chunk handed to the receiver")
    ax.set_ylabel("ns per message (median of reps)")
    ax.set_title("Gateway receive path: framing + sequence check + parse, by chunk size", pad=14)
    ax.legend(loc="upper left", fontsize=8.5)
    fig.subplots_adjust(right=0.80)
    fig.savefig(os.path.join(OUT, "gateway_chunk_sweep.png"), dpi=150)
    plt.close(fig)


def main():
    os.makedirs(OUT, exist_ok=True)
    rows = load()
    if not rows:
        raise SystemExit(f"no CSV files in results/{RUN}")
    chart_struct_layout(rows)
    chart_order_lookup(rows)
    chart_allocation_tail(rows)
    chart_end_to_end(rows)
    count = 4
    if any(k[0] == "09_matching" for k in rows):
        chart_matching_ladder(rows)
        chart_kill_switch(rows)
        count += 2
    if any(k[0] == "10_gateway" for k in rows):
        chart_gateway_chunks(rows)
        count += 1
    print(f"wrote {count} charts to docs/img/")


if __name__ == "__main__":
    main()
