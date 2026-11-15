// 실험 9. 매칭 엔진: 체결과 포지션, 호가 매칭, 킬 스위치, 보유 한도
//
//   v0 기준선(표준 라이브러리 기본 구현) -> v1 +계좌/종목 정수 번호 -> v2 +주문 배열 -> v3 +intrusive 대기열
//   -> v4 +틱 배열 가격 레벨 -> v5 +살아 있는 주문 리스트
//
// 실험 8이 시세 필터, 주문 전 검사, 상태 전이까지라면 이 실험은 그 다음: 접수된 주문을 호가창에 맞춰 체결하고
// 포지션을 갱신하고, 취소와 킬 스위치를 처리한다. 한 단계에 한 가지만 바꾼다.
// 모든 버전은 측정 전에 "결과별 건수 + 사건 순서 해시 + 최종 상태 해시"가 v0과 같은지 확인한다.
//
//   A. 사다리: 기본 작업 부하(300만 메시지, 종목 100, 계좌 50)에서 버전별 ns/메시지
//   B. 호가창 모양: 좁은 호가창(기준가 근처 몇 틱)과 넓은 호가창(수백 틱, 칸이 많고 대기열이 깊다)
//   C. 킬 스위치 한 건의 처리 시간: 살아 있는 주문 1,000건, 이미 끝난 주문 1만 / 10만 / 100만 / 400만 건
//
// 빌드: g++ -std=c++20 -O2 bench/09_matching.cpp -o 09_matching
#include <memory>

#include "common.hpp"
#include "match/engine_v0_naive.hpp"
#include "match/engine_v1_int_index.hpp"
#include "match/engine_v2_dense_orders.hpp"
#include "match/engine_v3_intrusive_queue.hpp"
#include "match/engine_v4_tick_array.hpp"
#include "match/engine_v5_live_list.hpp"
#include "match/workload.hpp"

namespace {

struct RunResult {
    match::Summary summary;
    double ns_per_msg = 0;
    bench::Stats batch;  // 1,024 메시지 묶음별 ns/메시지의 분포
};

// 엔진을 새로 만들어 모든 메시지를 처리한다. 1,024 메시지 묶음마다 시계를 찍는다 (실험 8과 같은 방식).
template <class Engine>
RunResult run_once(const match::Workload& w) {
    const std::size_t kBatch = 1024;
    auto engine = std::make_unique<Engine>(w.setup);  // 만들고 없애는 시간은 재지 않는다 (v2+는 여기서 배열을 잡는다)
    const std::vector<match::Msg>& msgs = w.msgs;
    std::vector<double> batch_ns;
    batch_ns.reserve(msgs.size() / kBatch + 1);
    std::uint64_t total = 0;
    for (std::size_t start = 0; start < msgs.size(); start += kBatch) {
        std::size_t end = std::min(msgs.size(), start + kBatch);
        std::uint64_t t0 = bench::now_ns();
        for (std::size_t i = start; i < end; ++i) engine->on_msg(msgs[i]);
        std::uint64_t t1 = bench::now_ns();
        total += t1 - t0;
        batch_ns.push_back(static_cast<double>(t1 - t0) / static_cast<double>(end - start));
    }
    RunResult r;
    r.summary = engine->summary();
    r.ns_per_msg = static_cast<double>(total) / static_cast<double>(msgs.size());
    r.batch = bench::compute_stats(batch_ns);
    return r;
}

struct Version {
    std::string name;
    std::function<RunResult()> run;
    std::vector<double> ns_per_msg, batch_p50, batch_p99, batch_max;
};

std::vector<Version> make_versions(const match::Workload& w) {
    std::vector<Version> v;
    v.push_back({match::EngineV0::kName, [&w] { return run_once<match::EngineV0>(w); }, {}, {}, {}, {}});
    v.push_back({match::EngineV1::kName, [&w] { return run_once<match::EngineV1>(w); }, {}, {}, {}, {}});
    v.push_back({match::EngineV2::kName, [&w] { return run_once<match::EngineV2>(w); }, {}, {}, {}, {}});
    v.push_back({match::EngineV3::kName, [&w] { return run_once<match::EngineV3>(w); }, {}, {}, {}, {}});
    v.push_back({match::EngineV4::kName, [&w] { return run_once<match::EngineV4>(w); }, {}, {}, {}, {}});
    v.push_back({match::EngineV5::kName, [&w] { return run_once<match::EngineV5>(w); }, {}, {}, {}, {}});
    return v;
}

void die_mismatch(const std::string& where, const std::string& a, const std::string& b) {
    std::fprintf(stderr, "RESULT MISMATCH in %s: %s differs from %s\n", where.c_str(), b.c_str(), a.c_str());
    std::exit(1);
}

// 작업 부하의 모양: v1으로 한 번 더 돌리며(시간은 재지 않는다) 4,096 메시지마다 호가창 크기를 본다.
void print_shape(bench::Csv& csv, const std::string& case_name, const match::Workload& w, const match::Summary& s) {
    match::EngineV1 engine(w.setup);
    std::vector<double> live, levels, depth;
    for (std::size_t i = 0; i < w.msgs.size(); ++i) {
        engine.on_msg(w.msgs[i]);
        if (i % 4096 == 4095) {
            double l = static_cast<double>(engine.tally().live);
            double n = static_cast<double>(engine.level_count());
            live.push_back(l);
            levels.push_back(n);
            if (n > 0) depth.push_back(l / n);
        }
    }
    const double n_msgs = static_cast<double>(w.msgs.size());
    const long long n = static_cast<long long>(w.msgs.size());
    long long news = 0, cancels = 0, kills = 0;
    for (const match::Msg& m : w.msgs) {
        if (m.type == match::MsgType::New) ++news;
        else if (m.type == match::MsgType::Cancel) ++cancels;
        else ++kills;
    }
    bench::Stats sl = bench::compute_stats(live), sv = bench::compute_stats(levels), sd = bench::compute_stats(depth);
    const std::string shape = "shape_" + case_name;
    csv.row(shape, "workload", n, "new_share", {static_cast<double>(news) / n_msgs});
    csv.row(shape, "workload", n, "cancel_share", {static_cast<double>(cancels) / n_msgs});
    csv.row(shape, "workload", n, "kill_msgs", {static_cast<double>(kills)});
    csv.row(shape, "workload", n, "trade_msg_share", {static_cast<double>(s.tally.msgs_with_trade) / n_msgs});
    csv.row(shape, "workload", n, "trades", {static_cast<double>(s.tally.trades)});
    csv.row(shape, "workload", n, "kill_canceled", {static_cast<double>(s.tally.kill_canceled)});
    csv.row(shape, "workload", n, "live_orders", live);
    csv.row(shape, "workload", n, "price_levels", levels);
    csv.row(shape, "workload", n, "orders_per_level", depth);
    std::printf("  shape: %zu symbols, %zu accounts, max id %lld | new %.1f%%  cancel %.1f%%  kill msgs %lld\n",
                w.setup.symbols.size(), w.setup.accounts.size(), w.setup.max_id, 100.0 * news / n_msgs,
                100.0 * cancels / n_msgs, kills);
    std::printf("         messages with a trade %.1f%%, trades %lld (%.2f per trading message), kill canceled %lld\n",
                100.0 * static_cast<double>(s.tally.msgs_with_trade) / n_msgs, s.tally.trades,
                static_cast<double>(s.tally.trades) / static_cast<double>(s.tally.msgs_with_trade), s.tally.kill_canceled);
    std::printf("         live orders p50 %.0f (min %.0f, max %.0f) | price levels p50 %.0f (min %.0f, max %.0f) | orders/level p50 %.1f\n",
                sl.median, sl.min, sl.max, sv.median, sv.min, sv.max, sd.median);
    std::printf("         stored orders at end %lld, live at end %lld, event hash %016llx, state hash %016llx\n",
                s.stored_orders, s.tally.live, static_cast<unsigned long long>(s.tally.event_hash),
                static_cast<unsigned long long>(s.state_hash));
    for (int o = 0; o < match::kOutcomeCount; ++o) {
        long long c = s.tally.counts[static_cast<std::size_t>(o)];
        std::printf("    %-16s %9lld  (%.2f%%)\n", match::outcome_name(o), c, 100.0 * static_cast<double>(c) / n_msgs);
        csv.row("counts_" + case_name, match::outcome_name(o), n, "count", {static_cast<double>(c)});
    }
    std::fflush(stdout);
}

// A, B: 작업 부하 하나에서 여섯 버전을 번갈아 잰다.
void run_workload(bench::Csv& csv, const std::string& case_name, const match::Shape& shape, int reps) {
    std::printf("[09] %-12s generating %zu messages...\n", case_name.c_str(), shape.messages);
    std::fflush(stdout);
    const match::Workload w = match::make_workload(shape);
    std::vector<Version> versions = make_versions(w);

    // 1) 검증 (워밍업을 겸한다): 모든 버전의 결과가 v0과 같아야 한다.
    const match::Summary expected = versions[0].run().summary;
    for (Version& v : versions)
        if (!(v.run().summary == expected)) die_mismatch(case_name, versions[0].name, v.name);
    std::printf("  all %zu versions agree\n", versions.size());
    print_shape(csv, case_name, w, expected);

    // 2) 측정: rep마다 버전을 번갈아 실행한다.
    for (int rep = 0; rep < reps; ++rep) {
        for (Version& v : versions) {
            RunResult r = v.run();
            if (!(r.summary == expected)) die_mismatch(case_name + " (timed)", versions[0].name, v.name);
            v.ns_per_msg.push_back(r.ns_per_msg);
            v.batch_p50.push_back(r.batch.median);
            v.batch_p99.push_back(r.batch.p99);
            v.batch_max.push_back(r.batch.max);
        }
    }

    // 3) 기록
    double baseline = 0, previous = 0;
    const long long n = static_cast<long long>(w.msgs.size());
    for (Version& v : versions) {
        bench::Stats s = csv.row(case_name, v.name, n, "ns_per_op", v.ns_per_msg);
        bench::Stats p50 = csv.row(case_name, v.name, n, "batch_p50_ns", v.batch_p50);
        bench::Stats p99 = csv.row(case_name, v.name, n, "batch_p99_ns", v.batch_p99);
        bench::Stats mx = csv.row(case_name, v.name, n, "batch_max_ns", v.batch_max);
        if (baseline == 0) baseline = previous = s.median;
        std::printf("  %-20s %7.1f ns/msg (min %.1f, max %.1f)  x%.2f vs v0  step %+.1f ns | batch p50 %.1f  p99 %.1f  max %.1f (worst rep %.1f)\n",
                    v.name.c_str(), s.median, s.min, s.max, baseline / s.median, s.median - previous, p50.median,
                    p99.median, mx.median, mx.max);
        previous = s.median;
    }
    std::fflush(stdout);
}

// C: 상태를 새로 만든 뒤(시간에 넣지 않는다) Kill ON 한 건만 잰다.
const int kKillLive = 1000;
const std::uint64_t kKillSeed = 93;

template <class Engine>
double kill_once(const match::Setup& setup, long long finished, match::Summary* out) {
    auto engine = std::make_unique<Engine>(setup);
    match::kill_prep_messages(setup, finished, kKillLive, kKillSeed, [&](const match::Msg& m) { engine->on_msg(m); });
    const match::Msg kill = match::make_kill(true);
    std::uint64_t t0 = bench::now_ns();
    engine->on_msg(kill);
    std::uint64_t t1 = bench::now_ns();
    if (out != nullptr) *out = engine->summary();
    return static_cast<double>(t1 - t0);
}

void run_kill(bench::Csv& csv, int reps) {
    std::printf("[09] kill switch: one Kill ON with %d live orders, varying finished orders in the store\n", kKillLive);
    bench::Rng rng(kKillSeed);
    match::Setup setup = match::make_setup(100, 50, rng);
    struct KillVersion {
        std::string name;
        std::function<double(const match::Setup&, long long, match::Summary*)> run;
    };
    std::vector<KillVersion> versions = {
        {match::EngineV0::kName, kill_once<match::EngineV0>},
        {match::EngineV2::kName, kill_once<match::EngineV2>},
        {match::EngineV5::kName, kill_once<match::EngineV5>},
    };
    for (long long finished : {10'000LL, 100'000LL, 1'000'000LL, 4'000'000LL}) {
        setup.max_id = match::kill_prep_max_id(finished, kKillLive);
        match::Summary expected;
        versions[0].run(setup, finished, &expected);
        if (expected.tally.kill_canceled != kKillLive || expected.tally.live != 0) {
            std::fprintf(stderr, "kill setup wrong: canceled %lld, live left %lld\n", expected.tally.kill_canceled,
                         expected.tally.live);
            std::exit(1);
        }
        for (std::size_t i = 1; i < versions.size(); ++i) {
            match::Summary got;
            versions[i].run(setup, finished, &got);
            if (!(got == expected)) die_mismatch("kill " + std::to_string(finished), versions[0].name, versions[i].name);
        }
        std::vector<std::vector<double>> samples(versions.size());
        for (int rep = 0; rep < reps; ++rep)
            for (std::size_t i = 0; i < versions.size(); ++i)
                samples[i].push_back(versions[i].run(setup, finished, nullptr));
        std::printf("  finished %8lld (stored %lld):", finished, expected.stored_orders);
        for (std::size_t i = 0; i < versions.size(); ++i) {
            bench::Stats s = csv.row("kill", versions[i].name, finished, "kill_ns", samples[i]);
            std::printf("  %s p50 %.1f us max %.1f us", versions[i].name.c_str(), s.median / 1000.0, s.max / 1000.0);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
}

}  // namespace

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "09_matching");
    const int reps = bench::default_reps();

    //                    name      messages  sym  acc  live    passive cross mid  kills seed
    const match::Shape main_shape{"ladder", 3'000'000, 100, 50, 20'000, 30, 3, 10, 4, 9};
    // B는 호가창 모양만 바꿔 보려는 것이라 킬 스위치를 넣지 않는다 (킬 뒤에는 호가창이 비었다가 다시 쌓인다).
    const match::Shape narrow{"book_narrow", 2'000'000, 100, 50, 20'000, 3, 1, 2, 0, 91};
    const match::Shape wide{"book_wide", 2'000'000, 20, 500, 100'000, 300, 5, 20, 0, 92};

    run_workload(csv, main_shape.name, main_shape, reps);
    run_workload(csv, narrow.name, narrow, reps);
    run_workload(csv, wide.name, wide, reps);
    run_kill(csv, reps);
    return 0;
}
