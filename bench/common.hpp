// 모든 벤치가 함께 쓰는 도구: 시계, 최적화 방지, 난수, 통계, CSV 기록, 비교 실행기.
// 표준 라이브러리만 사용한다.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace bench {

// ---------------------------------------------------------------- 시계
// steady_clock: 시스템 시각을 조정해도 거꾸로 가지 않는 시계. Linux에서는 clock_gettime(CLOCK_MONOTONIC).
inline std::uint64_t now_ns() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

// ---------------------------------------------------------------- 최적화 방지
// 컴파일러는 "결과를 아무도 안 쓰는 계산"을 통째로 지운다. 벤치마크에서는 그러면 0 ns가 나온다.
// 빈 인라인 어셈블리에 값을 넘겨 "이 값은 밖에서 쓰인다"고 알려 주면 계산이 지워지지 않는다.
template <class T>
inline void do_not_optimize(const T& value) {
    asm volatile("" : : "r,m"(value) : "memory");
}

// ---------------------------------------------------------------- 난수 (고정 시드)
// splitmix64. 시드가 같으면 언제 돌려도 같은 수열이 나오므로 작업 부하를 그대로 재현할 수 있다.
struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed) : state(seed) {}

    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::uint64_t below(std::uint64_t n) { return next() % n; }             // 0 .. n-1
    double uniform() { return (next() >> 11) * (1.0 / 9007199254740992.0); } // 0.0 .. 1.0
    bool chance(double p) { return uniform() < p; }
};

// 체크섬에 쓰는 비트 섞기 함수 (splitmix64의 마무리 단계)
inline std::uint64_t mix64(std::uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// ---------------------------------------------------------------- 통계
struct Stats {
    double min = 0, median = 0, p90 = 0, p99 = 0, p999 = 0, max = 0, mean = 0;
    std::size_t count = 0;
};

// 정렬한 뒤 "가장 가까운 순위" 방식으로 백분위를 고른다. (보간하지 않는다)
inline Stats compute_stats(std::vector<double> v) {
    Stats s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) {
        std::size_t rank = static_cast<std::size_t>(std::ceil(p * static_cast<double>(v.size())));
        if (rank < 1) rank = 1;
        return v[rank - 1];
    };
    double sum = 0;
    for (double x : v) sum += x;
    s.count = v.size();
    s.min = v.front();
    s.median = pct(0.50);
    s.p90 = pct(0.90);
    s.p99 = pct(0.99);
    s.p999 = pct(0.999);
    s.max = v.back();
    s.mean = sum / static_cast<double>(v.size());
    return s;
}

// 반복 횟수. 환경변수 BENCH_REPS로 바꿀 수 있다 (빠른 점검용).
inline int default_reps() {
    const char* env = std::getenv("BENCH_REPS");
    if (env != nullptr && std::atoi(env) > 0) return std::atoi(env);
    return 9;
}

// ---------------------------------------------------------------- 시계 자체의 비용
// now_ns()를 연달아 두 번 부르면 그 사이에 한 일이 없어도 시간이 흐른다. 그 값이 시계 비용이다.
// 연산 하나하나를 시계로 감싸는 측정(01번 insert, 03번)에서는 이 값이 모든 표본에 더해져 있다.
// 큰 버퍼를 할당하지 않도록 간격(ns)별 횟수만 센다. (측정 전에 힙을 건드리지 않기 위해서다)
inline Stats measure_timer_overhead() {
    const int n = 1'000'000;
    const int kMaxGap = 4095;  // 이보다 큰 간격은 마지막 칸에 모은다
    static std::uint32_t histogram[kMaxGap + 1] = {};
    for (int i = 0; i < n; ++i) {
        std::uint64_t t0 = now_ns();
        std::uint64_t t1 = now_ns();
        std::uint64_t gap = t1 - t0;
        ++histogram[gap < kMaxGap ? gap : kMaxGap];
    }
    Stats s;
    s.count = n;
    bool seen_any = false;
    std::uint64_t seen = 0;
    for (int gap = 0; gap <= kMaxGap; ++gap) {
        if (histogram[gap] == 0) continue;
        if (!seen_any) s.min = gap;
        seen_any = true;
        if (seen < n / 2 && seen + histogram[gap] >= n / 2) s.median = gap;
        if (seen < n * 99ull / 100 && seen + histogram[gap] >= n * 99ull / 100) s.p99 = gap;
        seen += histogram[gap];
        s.max = gap;
    }
    return s;
}

// ---------------------------------------------------------------- CSV 기록
// 모든 벤치가 같은 열을 쓴다. 한 줄 = (실험, 조건, 구현, 크기, 지표)에 대한 rep 간 최소/중앙/최대.
class Csv {
public:
    Csv(const std::string& dir, const std::string& bench_name) : bench_(bench_name) {
        std::string path = dir + "/" + bench_name + ".csv";
        file_ = std::fopen(path.c_str(), "w");
        if (file_ == nullptr) {
            std::fprintf(stderr, "cannot open %s (run from the project folder or pass an output dir)\n",
                         path.c_str());
            std::exit(1);
        }
        std::fprintf(file_, "bench,case,variant,n,metric,reps,min,median,max\n");
    }
    ~Csv() { std::fclose(file_); }
    Csv(const Csv&) = delete;
    Csv& operator=(const Csv&) = delete;

    // per_rep: rep마다 얻은 값 하나씩
    Stats row(const std::string& case_name, const std::string& variant, long long n,
              const std::string& metric, const std::vector<double>& per_rep) {
        Stats s = compute_stats(per_rep);
        std::fprintf(file_, "%s,%s,%s,%lld,%s,%zu,%.4f,%.4f,%.4f\n", bench_.c_str(), case_name.c_str(),
                     variant.c_str(), n, metric.c_str(), s.count, s.min, s.median, s.max);
        std::fflush(file_);
        return s;
    }

private:
    std::string bench_;
    std::FILE* file_;
};

// 연산 하나하나를 잰 표본(ns)의 분포를 기록한다. reps에는 rep마다의 표본 배열을 넣는다.
// rep마다 p50/p90/p99/p99.9/max/평균을 구한 뒤, 그 값들의 rep 간 최소/중앙/최대를 CSV에 쓴다.
inline void write_distribution(Csv& csv, const std::string& case_name, const std::string& variant, long long n,
                               const std::vector<const std::vector<std::uint32_t>*>& reps) {
    std::vector<double> p50, p90, p99, p999, max, mean;
    for (const std::vector<std::uint32_t>* samples : reps) {
        Stats s = compute_stats(std::vector<double>(samples->begin(), samples->end()));
        p50.push_back(s.median);
        p90.push_back(s.p90);
        p99.push_back(s.p99);
        p999.push_back(s.p999);
        max.push_back(s.max);
        mean.push_back(s.mean);
    }
    Stats a = csv.row(case_name, variant, n, "p50_ns", p50);
    csv.row(case_name, variant, n, "p90_ns", p90);
    Stats c = csv.row(case_name, variant, n, "p99_ns", p99);
    Stats d = csv.row(case_name, variant, n, "p999_ns", p999);
    Stats e = csv.row(case_name, variant, n, "max_ns", max);
    csv.row(case_name, variant, n, "mean_ns", mean);
    std::printf("  %-14s n=%-9lld %-24s p50 %5.0f  p99 %6.0f  p99.9 %7.0f  max %9.0f (worst rep %.0f) ns\n",
                case_name.c_str(), n, variant.c_str(), a.median, c.median, d.median, e.median, e.max);
    std::fflush(stdout);
}

// ---------------------------------------------------------------- 비교 실행기
// variant 하나 = "같은 일을 하는 구현 하나".
//   setup: 매 실행 전에 상태를 처음으로 되돌린다 (시간에 넣지 않는다). 필요 없으면 비워 둔다.
//   run  : 미리 만들어 둔 작업을 한 번 처리하고 체크섬을 돌려준다 (이 구간만 시간을 잰다).
struct Variant {
    std::string name;
    std::function<std::uint64_t()> run;
    std::function<void()> setup;
};

// 1) 모든 variant가 같은 체크섬을 내는지 확인한다. 다르면 측정하지 않고 끝낸다.
// 2) 워밍업으로 한 번씩 더 돌린다 (캐시, 분기 예측기, 페이지 매핑을 데운다).
// 3) rep마다 variant를 번갈아 실행한다. 한 구현만 몰아서 재면 그 시간대의 잡음이 한쪽에 몰린다.
// 반환값: variant별 ns/op의 rep 간 통계 (첫 variant가 기준).
inline std::vector<Stats> compare(Csv& csv, const std::string& case_name, long long n, double ops_per_run,
                                  std::vector<Variant>& variants, int reps = default_reps()) {
    auto run_once = [&](Variant& v, double* ns_per_op) {
        if (v.setup) v.setup();
        std::uint64_t t0 = now_ns();
        std::uint64_t checksum = v.run();
        std::uint64_t t1 = now_ns();
        do_not_optimize(checksum);
        if (ns_per_op != nullptr) *ns_per_op = static_cast<double>(t1 - t0) / ops_per_run;
        return checksum;
    };

    std::uint64_t expected = run_once(variants[0], nullptr);
    for (Variant& v : variants) {
        for (int warm = 0; warm < 2; ++warm) {
            std::uint64_t got = run_once(v, nullptr);
            if (got != expected) {
                std::fprintf(stderr, "CHECKSUM MISMATCH in %s n=%lld: %s=%llu, %s=%llu\n", case_name.c_str(), n,
                             variants[0].name.c_str(), static_cast<unsigned long long>(expected),
                             v.name.c_str(), static_cast<unsigned long long>(got));
                std::exit(1);
            }
        }
    }

    std::vector<std::vector<double>> samples(variants.size());
    for (int rep = 0; rep < reps; ++rep) {
        for (std::size_t i = 0; i < variants.size(); ++i) {
            double ns = 0;
            std::uint64_t got = run_once(variants[i], &ns);
            if (got != expected) {
                std::fprintf(stderr, "CHECKSUM CHANGED in %s (%s)\n", case_name.c_str(), variants[i].name.c_str());
                std::exit(1);
            }
            samples[i].push_back(ns);
        }
    }

    std::vector<Stats> result;
    for (std::size_t i = 0; i < variants.size(); ++i) {
        result.push_back(csv.row(case_name, variants[i].name, n, "ns_per_op", samples[i]));
    }
    for (std::size_t i = 0; i < variants.size(); ++i) {
        std::printf("  %-14s n=%-9lld %-24s %9.2f ns/op  (min %.2f, max %.2f)  x%.2f\n", case_name.c_str(), n,
                    variants[i].name.c_str(), result[i].median, result[i].min, result[i].max,
                    result[0].median / result[i].median);
    }
    std::fflush(stdout);
    return result;
}

inline std::string output_dir(int argc, char** argv) { return argc > 1 ? argv[1] : "results"; }

}  // namespace bench
