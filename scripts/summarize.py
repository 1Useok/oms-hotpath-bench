#!/usr/bin/env python3
"""results/run*/NN_*.csv 를 읽어 results/summary.md 를 만든다. 표준 라이브러리만 쓴다.

표의 값은 "rep 간 중앙값"이고, 기본 표는 run1의 값이다. 문서(README, docs/results.md)의 표는
모두 이 파일이 만든 summary.md 에서 옮긴 것이다.

    python3 scripts/summarize.py
"""
import csv
import glob
import os
import statistics

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RESULTS = os.path.join(ROOT, "results")


def load(run_dir):
    """{(bench, case, variant, n, metric): {"min":..,"median":..,"max":..,"reps":..}} (입력 순서 유지)"""
    rows = {}
    for path in sorted(glob.glob(os.path.join(run_dir, "*.csv"))):
        with open(path, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                key = (r["bench"], r["case"], r["variant"], int(r["n"]), r["metric"])
                rows[key] = {k: float(r[k]) for k in ("min", "median", "max")}
                rows[key]["reps"] = int(r["reps"])
    return rows


def fmt(x):
    if x >= 1000:
        return f"{x:,.0f}"
    if x >= 100:
        return f"{x:.0f}"
    if x >= 10:
        return f"{x:.1f}"
    return f"{x:.2f}"


def ordered(seq):
    out = []
    for x in seq:
        if x not in out:
            out.append(x)
    return out


def table(header, lines):
    out = ["| " + " | ".join(header) + " |", "|" + "|".join(["---"] + ["---:"] * (len(header) - 1)) + "|"]
    out += ["| " + " | ".join(line) + " |" for line in lines]
    return "\n".join(out) + "\n"


def pivot(rows, bench, case, metric="ns_per_op", n_label="N"):
    """행 = variant, 열 = n. 칸 = 중앙값 (첫 variant 대비 몇 배 빠른가)."""
    keys = [k for k in rows if k[0] == bench and k[1] == case and k[4] == metric]
    variants = ordered(k[2] for k in keys)
    ns = ordered(k[3] for k in keys)
    header = [f"구현 \\ {n_label}"] + [f"{n:,}" for n in ns]
    lines = []
    for v in variants:
        line = [f"`{v}`"]
        for n in ns:
            cell = rows.get((bench, case, v, n, metric))
            base = rows.get((bench, case, variants[0], n, metric))
            if cell is None:
                line.append("-")
            elif v == variants[0] or base is None:
                line.append(fmt(cell["median"]))
            else:
                line.append(f"{fmt(cell['median'])} (x{base['median'] / cell['median']:.1f})")
        lines.append(line)
    return table(header, lines)


def distribution(rows, bench, case, n):
    """행 = variant, 열 = p50/p99/p99.9/max. 값은 rep별 백분위의 중앙값, 마지막 열만 rep 중 최악."""
    keys = [k for k in rows if k[0] == bench and k[1] == case and k[3] == n and k[4] == "p50_ns"]
    lines = []
    for k in keys:
        v = k[2]
        get = lambda m: rows[(bench, case, v, n, m)]
        lines.append([f"`{v}`", fmt(get("p50_ns")["median"]), fmt(get("p99_ns")["median"]),
                      fmt(get("p999_ns")["median"]), fmt(get("max_ns")["median"]), fmt(get("max_ns")["max"]),
                      fmt(get("mean_ns")["median"])])
    return table(["구현", "p50", "p99", "p99.9", "max (rep 중앙값)", "max (최악 rep)", "평균"], lines)


def simple(rows, bench, case, metric="ns_per_op", unit="ns/op"):
    keys = [k for k in rows if k[0] == bench and k[1] == case and k[4] == metric]
    base = rows[keys[0]]["median"]
    lines = []
    for k in keys:
        r = rows[k]
        lines.append([f"`{k[2]}`", fmt(r["median"]), f"{fmt(r['min'])} – {fmt(r['max'])}", f"x{base / r['median']:.2f}"])
    return table(["구현", f"{unit} (중앙값)", "rep 최소 – 최대", "첫 행 대비"], lines)


def stability(run1, run2):
    """run1과 run2의 ns_per_op 중앙값 차이를 실험별로 요약한다."""
    per_bench = {}
    worst = {}
    for k, r in run1.items():
        if k[4] != "ns_per_op" or k not in run2:
            continue
        diff = abs(run2[k]["median"] / r["median"] - 1.0) * 100
        per_bench.setdefault(k[0], []).append(diff)
        if k[0] not in worst or diff > worst[k[0]][0]:
            worst[k[0]] = (diff, k, r["median"], run2[k]["median"])
    lines = []
    for bench in sorted(per_bench):
        d = per_bench[bench]
        w = worst[bench]
        lines.append([f"`{bench}`", str(len(d)), f"{statistics.median(d):.1f}%", f"{max(d):.1f}%",
                      f"`{w[1][1]}` / `{w[1][2]}` / n={w[1][3]:,}: {fmt(w[2])} → {fmt(w[3])}"])
    return table(["실험", "비교한 값 수", "차이의 중앙값", "가장 큰 차이", "가장 크게 달랐던 항목 (run1 → run2)"], lines)


def ladder(rows, bench, case, n=None, ladder_len=None, base_label="v0 대비", extra=()):
    """사다리 표. 행 = 버전 (CSV 순서). ladder_len개까지는 앞 단계 대비 차이를 적고, 그 뒤 행은 비워 둔다.
    extra = [(metric, 열 이름)]: 같은 버전의 다른 지표를 열로 붙인다."""
    keys = [k for k in rows if k[0] == bench and k[1] == case and k[4] == "ns_per_op" and (n is None or k[3] == n)]
    if ladder_len is None:
        ladder_len = len(keys)
    base = rows[keys[0]]["median"]
    prev = base
    lines = []
    for i, k in enumerate(keys):
        m = rows[k]
        step = f"{m['median'] - prev:+.1f}" if i < ladder_len else ""
        line = [f"`{k[2]}`", fmt(m["median"]), f"{fmt(m['min'])} – {fmt(m['max'])}", f"x{base / m['median']:.2f}", step]
        line += [fmt(rows[(bench, case, k[2], k[3], metric)]["median"]) for metric, _ in extra]
        lines.append(line)
        if i < ladder_len:
            prev = m["median"]
    return table(["버전", "ns/메시지", "rep 최소 – 최대", base_label, "앞 단계 대비 (ns)"] + [h for _, h in extra], lines)


def section_matching(r, w):
    b = "09_matching"
    w("## 9. 매칭 엔진 (`09_matching`)\n")
    w("### 사다리: 기본 작업 부하 (ladder, 종목 100, 계좌 50, 킬 스위치 포함)\n")
    w(ladder(r, b, "ladder", extra=[("batch_p50_ns", "묶음 p50"), ("batch_p99_ns", "묶음 p99"),
                                    ("batch_max_ns", "묶음 max")]))
    w("묶음 = 메시지 1,024개. 묶음 값은 그 묶음의 메시지 1건당 ns입니다.\n")

    cases = ["ladder", "book_narrow", "book_wide"]
    w("### 작업 부하의 모양 (v1으로 4,096 메시지마다 본 값)\n")
    shape = lambda case, metric: next(v for k, v in r.items()
                                      if k[0] == b and k[1] == f"shape_{case}" and k[4] == metric)
    lines = []
    for metric, label, pct in [("new_share", "신규 주문 비율", True), ("cancel_share", "취소 비율", True),
                               ("kill_msgs", "킬 스위치 메시지 수", False),
                               ("trade_msg_share", "체결이 난 메시지 비율", True), ("trades", "체결 건수", False),
                               ("kill_canceled", "킬 스위치가 취소한 주문", False)]:
        cells = []
        for case in cases:
            v = shape(case, metric)["median"]
            cells.append(f"{100 * v:.1f}%" if pct else f"{v:,.0f}")
        lines.append([label] + cells)
    for metric, label, f in [("live_orders", "호가창의 주문 수", lambda x: f"{x:,.0f}"),
                             ("price_levels", "가격 레벨 수", lambda x: f"{x:,.0f}"),
                             ("orders_per_level", "칸당 주문 수", fmt)]:
        cells = []
        for case in cases:
            s = shape(case, metric)
            cells.append(f"{f(s['median'])} ({f(s['min'])} – {f(s['max'])})")
        lines.append([label + ", 중앙값 (최소 – 최대)"] + cells)
    w(table(["항목"] + cases, lines))

    w("### 호가창 모양별 ns/메시지 (book_narrow, book_wide는 킬 스위치 없음)\n")
    variants = ordered(k[2] for k in r if k[0] == b and k[1] == "ladder" and k[4] == "ns_per_op")
    get = lambda case, v: next(val for k, val in r.items() if k[:3] == (b, case, v) and k[4] == "ns_per_op")
    lines = []
    for v in variants:
        line = [f"`{v}`"]
        for case in cases:
            m, base = get(case, v)["median"], get(case, variants[0])["median"]
            line.append(fmt(m) if v == variants[0] else f"{fmt(m)} (x{base / m:.1f})")
        lines.append(line)
    w(table(["버전"] + cases, lines))
    w("### 호가창 모양별 가장 느린 묶음 (묶음 max, ns/메시지)\n")
    getm = lambda case, v: next(val for k, val in r.items() if k[:3] == (b, case, v) and k[4] == "batch_max_ns")
    w(table(["버전"] + cases, [[f"`{v}`"] + [fmt(getm(case, v)["median"]) for case in cases] for v in variants]))

    w("### 메시지 처리 결과 분포 (모든 버전이 같음)\n")
    names = ordered(k[2] for k in r if k[0] == b and k[1] == "counts_ladder")
    lines = []
    for name in names:
        line = [f"`{name}`"]
        for case in cases:
            ks = [k for k in r if k[0] == b and k[1] == f"counts_{case}"]
            total = sum(r[k]["median"] for k in ks)
            c = next(r[k]["median"] for k in ks if k[2] == name)
            line.append(f"{c:,.0f} ({100.0 * c / total:.2f}%)")
        lines.append(line)
    w(table(["결과"] + cases, lines))

    w("### 킬 스위치 한 건 (Kill ON, 살아 있는 주문 1,000건, µs)\n")
    w("열은 저장소에 이미 있는 끝난 주문(체결 또는 취소) 수입니다. 시계는 Kill ON 메시지 1건 앞뒤에서만 찍습니다.\n")
    w(pivot_scaled(r, b, "kill", "kill_ns", "끝난 주문 수", 1 / 1000))
    w("rep 중 가장 느린 값 (µs):\n")
    w(pivot_scaled(r, b, "kill", "kill_ns", "끝난 주문 수", 1 / 1000, field="max"))


def pivot_scaled(rows, bench, case, metric, n_label, scale, field="median"):
    """pivot과 같은 모양. 값에 scale을 곱하고, field(median/min/max) 열을 쓴다."""
    keys = [k for k in rows if k[0] == bench and k[1] == case and k[4] == metric]
    variants = ordered(k[2] for k in keys)
    ns = ordered(k[3] for k in keys)
    lines = []
    for v in variants:
        line = [f"`{v}`"]
        for n in ns:
            cell = rows[(bench, case, v, n, metric)][field] * scale
            base = rows[(bench, case, variants[0], n, metric)][field] * scale
            line.append(fmt(cell) if v == variants[0] else f"{fmt(cell)} (x{base / cell:.1f})")
        lines.append(line)
    return table([f"구현 \\ {n_label}"] + [f"{n:,}" for n in ns], lines)


def section_gateway(r, w):
    b = "10_gateway"
    w("## 10. 게이트웨이 수신 경로 (`10_gateway`)\n")
    stream = {k[2]: v["median"] for k, v in r.items() if k[0] == b and k[1] == "stream"}
    n_msgs = next(k[3] for k in r if k[0] == b and k[1] == "stream")
    w(f"스트림: {stream['bytes']:,.0f} 바이트 ({stream['bytes'] / 1e6:.1f} MB), 메시지 {n_msgs:,}건 "
      f"(메시지당 {stream['bytes'] / n_msgs:.2f} 바이트). 정상 메시지 종류: 신규 {stream['new']:,.0f}, "
      f"취소 {stream['cancel']:,.0f}, 체결 {stream['fill']:,.0f}.\n")
    w(table(["결과", "건수", "비율"], [[f"`{name}`", f"{stream[name]:,.0f}", f"{100 * stream[name] / n_msgs:.3f}%"]
                                    for name in ("ok", "gap", "duplicate", "too_low", "bad")]))
    w("### 사다리: 1,460바이트 조각 (chunk_fixed 1460)\n")
    w("`g0x_erase_each`는 사다리 밖의 비교 대상이라 앞 단계 대비를 적지 않습니다.\n")
    ladder_len = len([k for k in r if k[0] == b and k[1] == "chunk_fixed" and k[3] == 1460 and k[4] == "ns_per_op"
                      and not k[2].startswith("g0x")])
    w(ladder(r, b, "chunk_fixed", n=1460, ladder_len=ladder_len, base_label="g0 대비",
             extra=[("mb_per_s", "MB/s"), ("batch_p99_ns", "묶음 p99"), ("batch_max_ns", "묶음 max")]))
    w("묶음 = 메시지 1,024건 이상 (조각 경계에서 끊음). 묶음 값은 그 묶음의 메시지 1건당 ns입니다.\n")

    w("### 조각 크기별 ns/메시지\n")
    w("`random`은 1 ~ 2,920바이트에서 무작위로 고른 조각입니다.\n")
    cols = [(k[1], k[3]) for k in r if k[0] == b and k[1] in ("chunk_fixed", "chunk_random") and k[4] == "ns_per_op"]
    cols = ordered(cols)
    variants = ordered(k[2] for k in r if k[0] == b and k[1] == "chunk_fixed" and k[4] == "ns_per_op")
    lines = []
    for v in variants:
        line = [f"`{v}`"]
        for case, n in cols:
            m = r[(b, case, v, n, "ns_per_op")]["median"]
            base = r[(b, case, variants[0], n, "ns_per_op")]["median"]
            line.append(fmt(m) if v == variants[0] else f"{fmt(m)} (x{base / m:.1f})")
        lines.append(line)
    w(table(["구현 \\ 조각 (바이트)"] + [f"{n:,}" if case == "chunk_fixed" else "random" for case, n in cols], lines))

    w("### 비용 나누기: g4, 1,460바이트 조각 (split)\n")
    w(simple(r, b, "split", unit="ns/메시지"))
    fo = r[(b, "split", "g4_framing_only", 1460, "ns_per_op")]["median"]
    full = r[(b, "split", "g4_full", 1460, "ns_per_op")]["median"]
    w(f"잘라내기만: {fmt(fo)} ns, 순번 검사 + 몸통 해석: {fmt(full - fo)} ns (= {fmt(full)} − {fmt(fo)}).\n")


def main():
    run_dirs = sorted(glob.glob(os.path.join(RESULTS, "run*")))
    if not run_dirs:
        raise SystemExit("no results/run* directories")
    runs = [load(d) for d in run_dirs]
    r = runs[0]
    out = []
    w = out.append

    w("# 측정 결과 요약 (자동 생성)\n")
    w("`scripts/summarize.py`가 `results/run*/` 의 CSV에서 만든 파일입니다. 손으로 고치지 않습니다.\n")
    w("- 값은 모두 rep 간 **중앙값**이고, 따로 적지 않으면 **run1**의 값입니다. 단위는 ns입니다.")
    w("- 괄호 안 `x배수`는 같은 열의 첫 행(기준 구현)이 그 구현보다 몇 배 느린지입니다.")
    w("- 측정 환경은 [environment.txt](environment.txt), 원본은 `run1/`, `run2/` 의 CSV와 `log.txt`입니다.\n")

    w("## 1. 주문 ID 조회 (`01_order_lookup`)\n")
    w("### 조회 1건, 서로 무관한 조회를 연달아 (uniform)\n")
    w(pivot(r, "01_order_lookup", "uniform", n_label="주문 수"))
    w("### 조회 1건, 앞 조회가 끝나야 다음 조회를 시작 (uniform_chained)\n")
    w(pivot(r, "01_order_lookup", "uniform_chained", n_label="주문 수"))
    w("### 조회 1건, 최근 1% 주문에 90%가 몰림 (recent)\n")
    w(pivot(r, "01_order_lookup", "recent", n_label="주문 수"))
    w("### 삽입 1건의 분포, 100만 건을 순서대로 삽입 (insert)\n")
    w(f"표본마다 시계 비용 약 {fmt(r[('01_order_lookup', 'timer', 'steady_clock', 0, 'overhead_ns')]['median'])} ns가 더해져 있습니다.\n")
    w(distribution(r, "01_order_lookup", "insert", 1_000_000))

    w("## 2. 호가창 가격 레벨 (`02_price_levels`)\n")
    w("### 연산이 최우선가 근처에 몰린 경우 (near_best)\n")
    w(pivot(r, "02_price_levels", "near_best", n_label="레벨 수"))
    w("### 연산이 호가창 전체에 퍼진 경우 (whole_book)\n")
    w(pivot(r, "02_price_levels", "whole_book", n_label="레벨 수"))

    w("## 3. 할당 (`03_allocation`)\n")
    t = r[("03_allocation", "timer", "steady_clock", 0, "overhead_ns")]["median"]
    w(f"연산별 표본에는 시계 비용 약 {fmt(t)} ns가 더해져 있습니다. `churn_bulk`만 시계 없이 통째로 잰 값입니다.\n")
    for n in ordered(k[3] for k in r if k[0] == "03_allocation" and k[1] == "fill"):
        w(f"### 칸 수 N = {n:,}\n")
        w("처음 N개 할당 (fill)\n")
        w(distribution(r, "03_allocation", "fill", n))
        w("정상 상태의 할당 (churn_alloc)\n")
        w(distribution(r, "03_allocation", "churn_alloc", n))
        w("정상 상태의 해제 (churn_free)\n")
        w(distribution(r, "03_allocation", "churn_free", n))
    w("### 시계 없이 잰 평균 (churn_bulk, ns/연산)\n")
    w(pivot(r, "03_allocation", "churn_bulk", n_label="칸 수"))
    w("### 살아 있는 주문 훑기 (traverse, ns/주문)\n")
    w(pivot(r, "03_allocation", "traverse", n_label="칸 수"))
    w("### 풀을 만드는 비용 (pool_build, ns/칸, 시작할 때 한 번)\n")
    w(pivot(r, "03_allocation", "pool_build", metric="ns_per_slot", n_label="칸 수"))

    w("## 4. 구조체 배치 (`04_struct_layout`)\n")
    sizes = [(k[2], int(v["median"])) for k, v in r.items() if k[0] == "04_struct_layout" and k[1] == "sizeof"]
    w("주문 1개의 크기: " + ", ".join(f"`{name}` {b} B" for name, b in sizes) + "\n")
    w("### 가격*수량 합 (risk_scan, ns/원소)\n")
    w(pivot(r, "04_struct_layout", "risk_scan", n_label="원소 수"))
    w("### 문자 필드 한 글자 읽기 (tag_scan, ns/원소)\n")
    w(pivot(r, "04_struct_layout", "tag_scan", n_label="원소 수"))

    w("## 5. 종목 키 (`05_symbol_key`)\n")
    w("### 종목이 고르게 나오는 시세 (uniform, ns/시세)\n")
    w(pivot(r, "05_symbol_key", "uniform", n_label="종목 수"))
    w("### 일부 종목에 몰린 시세 (skewed, ns/시세)\n")
    w(pivot(r, "05_symbol_key", "skewed", n_label="종목 수"))

    w("## 6. 파싱과 숫자 출력 (`06_parse_format`)\n")
    w("### 주문 한 줄 파싱 (parse_order_line)\n")
    w(simple(r, "06_parse_format", "parse_order_line", unit="ns/줄"))
    w("### 고정 폭 9자리 숫자 필드 → 정수 (fixed_field_to_int)\n")
    w(simple(r, "06_parse_format", "fixed_field_to_int", unit="ns/필드"))
    w("### 주문 메시지 만들기 (build_order_message)\n")
    w(simple(r, "06_parse_format", "build_order_message", unit="ns/메시지"))
    w("### 정수 → 글자 (format_int, ns/회)\n")
    w(pivot(r, "06_parse_format", "format_int", n_label="자릿수"))

    w("## 7. 스레드 (`07_threads`)\n")
    w("### false sharing (ns/증가 1회)\n")
    w(simple(r, "07_threads", "false_sharing", unit="ns/증가"))
    w("### 스레드 사이 큐 (ns/메시지)\n")
    w(simple(r, "07_threads", "queue", unit="ns/메시지"))

    w("## 8. 전체 경로 (`08_end_to_end`)\n")
    keys = [k for k in r if k[0] == "08_end_to_end" and k[1] == "ladder" and k[4] == "ns_per_op"]
    base = r[keys[0]]["median"]
    prev = base
    lines = []
    for k in keys:
        v, n = k[2], k[3]
        m = r[k]
        g = lambda metric: r[("08_end_to_end", "ladder", v, n, metric)]
        lines.append([f"`{v}`", fmt(m["median"]), f"{fmt(m['min'])} – {fmt(m['max'])}", f"x{base / m['median']:.2f}",
                      f"{m['median'] - prev:+.1f}", fmt(g("batch_p50_ns")["median"]), fmt(g("batch_p99_ns")["median"]),
                      fmt(g("batch_max_ns")["median"])])
        prev = m["median"]
    w(table(["버전", "ns/메시지", "rep 최소 – 최대", "v0 대비", "앞 단계 대비 (ns)", "묶음 p50", "묶음 p99", "묶음 max"],
            lines))
    w("묶음 = 메시지 1,024개. 묶음 값은 그 묶음의 메시지 1건당 ns입니다.\n")
    w("### 메시지 처리 결과 분포 (모든 버전이 같음)\n")
    counts = [(k[2], int(v["median"]), k[3]) for k, v in r.items() if k[0] == "08_end_to_end" and k[1] == "counts"]
    total = sum(c for _, c, _ in counts)
    w(table(["결과", "건수", "비율"], [[f"`{name}`", f"{c:,}", f"{100.0 * c / total:.2f}%"] for name, c, _ in counts]))

    if any(k[0] == "09_matching" for k in r):
        section_matching(r, w)
    if any(k[0] == "10_gateway" for k in r):
        section_gateway(r, w)

    if len(runs) > 1:
        w("## 실행 간 차이 (run1 대 run2)\n")
        w("같은 전체 측정을 두 번 돌렸을 때 `ns_per_op` 중앙값이 얼마나 달랐는지입니다.\n")
        w(stability(runs[0], runs[1]))
        w("### 주요 값의 run1 / run2\n")
        picks = [
            ("01_order_lookup", "uniform_chained", 1_000_000), ("02_price_levels", "near_best", 1_000),
            ("03_allocation", "churn_bulk", 100_000), ("04_struct_layout", "risk_scan", 1 << 20),
            ("05_symbol_key", "uniform", 1_000), ("06_parse_format", "parse_order_line", None),
            ("07_threads", "false_sharing", None), ("07_threads", "queue", None),
            ("08_end_to_end", "ladder", None), ("09_matching", "ladder", None),
            ("10_gateway", "chunk_fixed", 1460),
        ]
        lines = []
        for bench, case, n in picks:
            for k in r:
                if k[0] == bench and k[1] == case and k[4] == "ns_per_op" and (n is None or k[3] == n):
                    a, b = r[k]["median"], runs[1].get(k, {}).get("median")
                    if b is None:
                        continue
                    lines.append([f"`{bench}` {case} n={k[3]:,}", f"`{k[2]}`", fmt(a), fmt(b), f"{(b / a - 1) * 100:+.1f}%"])
        w(table(["실험 / 조건", "구현", "run1", "run2", "차이"], lines))
        w("### 분포 지표의 run1 / run2 (ns)\n")
        lines = []
        for bench, case, n in [("01_order_lookup", "insert", 1_000_000), ("03_allocation", "fill", 100_000),
                               ("03_allocation", "churn_alloc", 100_000)]:
            for k in r:
                if k[0] == bench and k[1] == case and k[3] == n and k[4] in ("p50_ns", "p99_ns", "p999_ns", "max_ns"):
                    b = runs[1].get(k, {}).get("median")
                    if b is not None:
                        lines.append([f"`{bench}` {case}", f"`{k[2]}`", k[4].replace("_ns", "").replace("p999", "p99.9"),
                                      fmt(r[k]["median"]), fmt(b)])
        w(table(["실험 / 조건", "구현", "지표", "run1", "run2"], lines))
        kill = [k for k in r if k[0] == "09_matching" and k[1] == "kill" and k[4] == "kill_ns"]
        if kill:
            w("### 실험 9 킬 스위치 한 건의 run1 / run2 (µs)\n")
            lines = []
            for k in kill:
                b = runs[1].get(k, {}).get("median")
                if b is not None:
                    a = r[k]["median"]
                    lines.append([f"끝난 주문 {k[3]:,}", f"`{k[2]}`", fmt(a / 1000), fmt(b / 1000),
                                  f"{(b / a - 1) * 100:+.1f}%"])
            w(table(["조건", "구현", "run1", "run2", "차이"], lines))

    probe = os.path.join(RESULTS, "first_touch_probe.txt")
    if os.path.exists(probe):
        w("## 보조: 새 메모리를 처음 건드리는 비용 (`tools/first_touch_probe.cpp`)\n")
        w("```")
        w(open(probe, encoding="utf-8").read().rstrip())
        w("```\n")

    with open(os.path.join(RESULTS, "summary.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))
    print("wrote results/summary.md from", ", ".join(os.path.basename(d) for d in run_dirs))


if __name__ == "__main__":
    main()
