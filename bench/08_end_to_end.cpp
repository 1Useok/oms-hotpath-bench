// 실험 8. 전체 경로: 같은 메시지 300만 줄을 OMS 다섯 버전으로 처리한다
//
//   v0 기준선(표준 라이브러리 기본 구현) -> v1 +from_chars 파싱 -> v2 +종목 정수 번호 -> v3 +주문 배열 -> v4 +enum 결과
//
// 한 단계에 한 가지만 바꾸므로, 단계 사이의 시간 차이가 그 변경의 몫이다 (단, 적용 순서에 따라 몫은 달라진다).
// 모든 버전은 측정 전에 "결과별 건수 + 최종 상태 해시"가 v0과 같은지 확인한다.
//
// 빌드: g++ -std=c++20 -O2 bench/08_end_to_end.cpp -o 08_end_to_end
#include "common.hpp"
#include "oms/oms_v0_naive.hpp"
#include "oms/oms_v1_from_chars.hpp"
#include "oms/oms_v2_symbol_id.hpp"
#include "oms/oms_v3_dense_orders.hpp"
#include "oms/oms_v4_enum_results.hpp"
#include "oms/workload.hpp"

struct RunResult {
    oms::Summary summary;
    double ns_per_msg = 0;
    bench::Stats batch;  // 1,024줄 묶음별 ns/메시지의 분포
};

// OMS를 새로 만들어 모든 줄을 처리한다. 1,024줄 묶음마다 시계를 찍는다.
// 메시지 하나하나를 재면 시계 비용(수십 ns)이 처리 시간과 비슷해져서 묶음으로 잰다.
template <class Oms>
RunResult run_once(const std::vector<std::string>& lines) {
    const std::size_t kBatch = 1024;
    Oms oms_instance;  // 만들고 없애는 시간은 재지 않는다 (v3, v4는 여기서 주문 배열을 미리 잡는다)
    std::vector<double> batch_ns;
    batch_ns.reserve(lines.size() / kBatch + 1);
    std::uint64_t total = 0;
    for (std::size_t start = 0; start < lines.size(); start += kBatch) {
        std::size_t end = std::min(lines.size(), start + kBatch);
        std::uint64_t t0 = bench::now_ns();
        for (std::size_t i = start; i < end; ++i) oms_instance.on_line(lines[i]);
        std::uint64_t t1 = bench::now_ns();
        total += t1 - t0;
        batch_ns.push_back(static_cast<double>(t1 - t0) / static_cast<double>(end - start));
    }
    RunResult r;
    r.summary = oms_instance.summary();
    r.ns_per_msg = static_cast<double>(total) / static_cast<double>(lines.size());
    r.batch = bench::compute_stats(batch_ns);
    return r;
}

struct Version {
    std::string name;
    std::function<RunResult()> run;
    std::vector<double> ns_per_msg, batch_p50, batch_p99, batch_max;
};

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "08_end_to_end");
    const int reps = bench::default_reps();
    const std::size_t kMessages = 3'000'000;

    std::printf("[08] end to end   generating %zu messages...\n", kMessages);
    const std::vector<std::string> lines = oms::make_messages(kMessages, 8);

    std::vector<Version> versions;
    versions.push_back({oms::OmsV0::kName, [&] { return run_once<oms::OmsV0>(lines); }, {}, {}, {}, {}});
    versions.push_back({oms::OmsV1::kName, [&] { return run_once<oms::OmsV1>(lines); }, {}, {}, {}, {}});
    versions.push_back({oms::OmsV2::kName, [&] { return run_once<oms::OmsV2>(lines); }, {}, {}, {}, {}});
    versions.push_back({oms::OmsV3::kName, [&] { return run_once<oms::OmsV3>(lines); }, {}, {}, {}, {}});
    versions.push_back({oms::OmsV4::kName, [&] { return run_once<oms::OmsV4>(lines); }, {}, {}, {}, {}});

    // 1) 검증 (워밍업을 겸한다): 모든 버전의 결과가 v0과 같아야 한다.
    const oms::Summary expected = versions[0].run().summary;
    for (Version& v : versions) {
        if (!(v.run().summary == expected)) {
            std::fprintf(stderr, "RESULT MISMATCH: %s differs from %s\n", v.name.c_str(), versions[0].name.c_str());
            return 1;
        }
    }
    std::printf("  all %zu versions agree: %zu symbols, %zu stored orders, state hash %016llx\n", versions.size(),
                expected.symbols, expected.orders, static_cast<unsigned long long>(expected.state_hash));
    for (const auto& [name, count] : expected.counts) {
        std::printf("    %-26s %9lld  (%.2f%%)\n", name.c_str(), count,
                    100.0 * static_cast<double>(count) / static_cast<double>(kMessages));
        csv.row("counts", name, static_cast<long long>(kMessages), "count", {static_cast<double>(count)});
    }

    // 2) 측정: rep마다 버전을 번갈아 실행한다.
    for (int rep = 0; rep < reps; ++rep) {
        for (Version& v : versions) {
            RunResult r = v.run();
            if (!(r.summary == expected)) {
                std::fprintf(stderr, "RESULT CHANGED: %s\n", v.name.c_str());
                return 1;
            }
            v.ns_per_msg.push_back(r.ns_per_msg);
            v.batch_p50.push_back(r.batch.median);
            v.batch_p99.push_back(r.batch.p99);
            v.batch_max.push_back(r.batch.max);
        }
    }

    // 3) 기록
    double baseline = 0, previous = 0;
    for (Version& v : versions) {
        long long n = static_cast<long long>(kMessages);
        bench::Stats s = csv.row("ladder", v.name, n, "ns_per_op", v.ns_per_msg);
        bench::Stats p50 = csv.row("ladder", v.name, n, "batch_p50_ns", v.batch_p50);
        bench::Stats p99 = csv.row("ladder", v.name, n, "batch_p99_ns", v.batch_p99);
        bench::Stats mx = csv.row("ladder", v.name, n, "batch_max_ns", v.batch_max);
        if (baseline == 0) baseline = previous = s.median;
        std::printf("  %-18s %7.1f ns/msg (min %.1f, max %.1f)  x%.2f vs v0  step %+.1f ns | batch p50 %.1f  p99 %.1f  max %.1f\n",
                    v.name.c_str(), s.median, s.min, s.max, baseline / s.median, s.median - previous, p50.median,
                    p99.median, mx.median);
        previous = s.median;
    }
    return 0;
}
