#!/usr/bin/env bash
# 전체 측정: 빌드 -> 환경 기록 -> 모든 벤치를 RUNS번 실행 -> 요약표 생성
#
#   bash run_all.sh                # 2회 실행 (results/run1, results/run2). 이 PC에서 합쳐서 약 10분
#   RUNS=1 bash run_all.sh         # 1회만
#   ONLY="09 10" bash run_all.sh   # 고른 벤치만 (번호나 이름의 앞부분, 09와 10이면 약 5분). 다른 벤치의 CSV와 로그는 그대로 둔다
#   CORE=4 CORE_B=2 bash run_all.sh
#
# 단일 스레드 벤치는 taskset으로 CORE 하나에 고정한다. 07번만 CORE와 CORE_B 두 코어를 쓴다.
# CORE와 CORE_B는 서로 다른 물리 코어여야 한다 (lscpu -e 로 확인. 이 PC는 0-1, 2-3, 4-5 ... 가 짝이다).
# 메모리를 최대 약 3.5 GB 쓴다 (04번).
#
# ONLY를 주면: environment.txt는 덮어쓰지 않고 날짜 한 줄만 덧붙인다. first_touch_probe는 건너뛴다.
# log.txt는 비우지 않고 끝에 제목 줄과 함께 덧붙인다. 고른 벤치의 CSV만 새로 쓴다.
set -euo pipefail
cd "$(dirname "$0")"

BUILD="${BUILD:-$HOME/oms-hotpath-bench-build}"
RUNS="${RUNS:-2}"
CORE="${CORE:-4}"
CORE_B="${CORE_B:-2}"
CXX="${CXX:-g++}"
CXXFLAGS="${CXXFLAGS:--std=c++20 -O2}"
ONLY="${ONLY:-}"

SINGLE="01_order_lookup 02_price_levels 03_allocation 04_struct_layout 05_symbol_key 06_parse_format 08_end_to_end 09_matching 10_gateway"

# ONLY가 비어 있으면 모두, 아니면 ONLY의 낱말 중 하나로 시작하는 벤치만
selected() {
    [ -z "$ONLY" ] && return 0
    local w
    for w in $ONLY; do
        case "$1" in "$w"*) return 0 ;; esac
    done
    return 1
}

make all BUILD="$BUILD" CXX="$CXX" CXXFLAGS="$CXXFLAGS"
mkdir -p results

if [ -z "$ONLY" ]; then
    {
        echo "date:      $(date '+%Y-%m-%d %H:%M:%S %z')"
        echo "cpu:       $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | sed 's/^ *//')"
        echo "cores:     $(lscpu | awk -F: '/^Core\(s\) per socket/ {gsub(/ /,"",$2); c=$2} /^Thread\(s\) per core/ {gsub(/ /,"",$2); t=$2} END {print c " cores x " t " threads"}')"
        echo "caches:"
        lscpu -C=NAME,ONE-SIZE,ALL-SIZE,WAYS,LEVEL,COHERENCY-SIZE | sed 's/^/    /'
        echo "memory:    $(free -h | awk '/^Mem:/ {print $2}') (visible to WSL2)"
        echo "kernel:    $(uname -r)"
        echo "os:        $(. /etc/os-release && echo "$PRETTY_NAME") on WSL2 (Windows 11 host)"
        echo "compiler:  $($CXX --version | head -1)"
        echo "glibc:     $(ldd --version | head -1)"
        echo "flags:     $CXXFLAGS   (07_threads: + -pthread)"
        echo "pinning:   taskset -c $CORE (single-thread benches); cpu $CORE_B and cpu $CORE (07_threads)"
        echo "clock:     std::chrono::steady_clock, clocksource $(cat /sys/devices/system/clocksource/clocksource0/current_clocksource 2>/dev/null || echo unknown)"
        echo "thp:       $(cat /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null || echo unknown)"
        echo "reps:      ${BENCH_REPS:-9} per measurement, suite runs: $RUNS"
    } > results/environment.txt
    cat results/environment.txt

    # 보조 측정: 새 메모리를 처음 건드리는 비용 (먼저 아무것도 안 건드린 상태, 1 GiB를 건드린 뒤, 다시 그대로)
    {
        taskset -c "$CORE" "$BUILD/first_touch_probe" 0
        taskset -c "$CORE" "$BUILD/first_touch_probe" 1024
        taskset -c "$CORE" "$BUILD/first_touch_probe" 0
    } | tee results/first_touch_probe.txt
else
    line="date:      $(date '+%Y-%m-%d %H:%M:%S %z')  (ONLY=\"$ONLY\": kernel $(uname -r), $($CXX --version | head -1), reps ${BENCH_REPS:-9}, suite runs $RUNS)"
    echo "$line" >> results/environment.txt
    echo "$line"
fi

for run in $(seq 1 "$RUNS"); do
    out="results/run$run"
    mkdir -p "$out"
    if [ -z "$ONLY" ]; then
        : > "$out/log.txt"
    else
        printf '\n===== ONLY="%s" (%s) =====\n' "$ONLY" "$(date '+%Y-%m-%d %H:%M:%S %z')" | tee -a "$out/log.txt"
    fi
    for b in $SINGLE; do
        selected "$b" || continue
        taskset -c "$CORE" "$BUILD/$b" "$out" | tee -a "$out/log.txt"
    done
    if selected 07_threads; then
        "$BUILD/07_threads" "$out" "$CORE_B" "$CORE" | tee -a "$out/log.txt"
    fi
done

python3 scripts/summarize.py
echo "done: results/summary.md"
