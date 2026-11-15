// 실험 10. 게이트웨이 수신 경로: 바이트 조각 -> 메시지 잘라내기 -> 순번 검사 -> 고정 폭 필드 해석
//
//   g0 기준선(std::string 버퍼 + substr + stoll) -> g1 +view로 넘기기 -> g2 +from_chars
//   -> g3 +조각에서 바로 읽기 -> g4 +고정 폭 자릿수 루프
//   사다리 밖: g0x = g0에서 메시지마다 버퍼 앞을 지우는 형태 (조각 크기에 따른 변화를 본다)
//
// 전문 형식과 규칙은 gateway/wire.hpp, 스트림 생성은 gateway/stream.hpp에 적어 두었다.
//
// 재는 구간: 스트림 바이트는 이미 메모리에 있다 (소켓 없음). 수신 객체를 만든 뒤 시계를 시작하고,
//   미리 정해 둔 조각 크기대로 스트림을 앞에서부터 on_chunk(포인터, 길이)로 넘긴다.
//   마지막 조각까지 처리해 결과(건수, 해시)가 쌓이면 시계를 멈춘다.
//   스트림 생성, 조각 목록 만들기, 수신 객체 생성, 결과 비교는 재지 않는다. 모든 버전이 같다.
//   1,024 메시지 이상이 처리될 때마다 시계를 한 번 더 찍어 묶음별 ns/메시지를 남긴다.
//
// 측정 전 확인: 모든 버전의 결과가 "만드는 쪽이 계산한 정답"과 같아야 한다 (조각 크기마다).
//   작은 스트림으로는 1바이트 조각, 끝에 덜 온 메시지, 치명적 머리까지 확인한다.
//
// 빌드: g++ -std=c++20 -O2 bench/10_gateway.cpp -o 10_gateway
#include <string>
#include <vector>

#include "common.hpp"
#include "gateway/g0_naive.hpp"
#include "gateway/g0x_erase_each.hpp"
#include "gateway/g1_view.hpp"
#include "gateway/g2_from_chars.hpp"
#include "gateway/g3_direct_chunk.hpp"
#include "gateway/g4_fixed_digits.hpp"
#include "gateway/stream.hpp"

struct RunResult {
    gw::Result result;
    double ns_per_msg = 0;
    double mb_per_s = 0;
    bench::Stats batch;  // 1,024 메시지 이상 묶음별 ns/메시지의 분포
};

using Chunks = std::vector<std::uint32_t>;

template <class G>
RunResult run_once(const std::string& bytes, const Chunks& chunks) {
    const long long kBatch = 1024;
    G g;  // 만드는 시간은 재지 않는다
    std::vector<double> batch_ns;
    batch_ns.reserve(bytes.size() / (9 * kBatch) + 2);  // 시간 안에서 다시 할당하지 않도록
    const char* p = bytes.data();
    long long mark = kBatch, last_msgs = 0;
    std::uint64_t t0 = bench::now_ns();
    std::uint64_t t_last = t0;
    for (std::uint32_t len : chunks) {
        g.on_chunk(p, len);
        p += len;
        long long msgs = g.messages();
        if (msgs >= mark) {
            std::uint64_t t = bench::now_ns();
            batch_ns.push_back(static_cast<double>(t - t_last) / static_cast<double>(msgs - last_msgs));
            t_last = t;
            last_msgs = msgs;
            mark = msgs + kBatch;
        }
    }
    std::uint64_t t1 = bench::now_ns();
    RunResult r;
    r.result = g.result();
    bench::do_not_optimize(r.result.hash);
    double ns = static_cast<double>(t1 - t0);
    r.ns_per_msg = ns / static_cast<double>(r.result.messages > 0 ? r.result.messages : 1);
    r.mb_per_s = static_cast<double>(bytes.size()) / (ns / 1e9) / 1e6;
    r.batch = bench::compute_stats(batch_ns);
    return r;
}

struct Version {
    std::string name;
    std::function<RunResult(const std::string&, const Chunks&)> run;
};

void print_result(const char* label, const gw::Result& r) {
    std::fprintf(stderr,
                 "  %-10s messages %lld ok %lld gap %lld dup %lld too_low %lld bad %lld hash %016llx next %llu "
                 "fatal %d tail %zu\n",
                 label, r.messages, r.ok, r.gap, r.duplicate, r.too_low, r.bad,
                 static_cast<unsigned long long>(r.hash), static_cast<unsigned long long>(r.next_expected),
                 r.fatal ? 1 : 0, r.tail);
}

// 결과가 정답과 다르면 측정하지 않고 끝낸다
void require_same(const gw::Result& got, const gw::Result& expected, const std::string& version,
                  const std::string& where) {
    if (got == expected) return;
    std::fprintf(stderr, "RESULT MISMATCH: %s on %s\n", version.c_str(), where.c_str());
    print_result("expected", expected);
    print_result("got", got);
    std::exit(1);
}

// 작은 스트림으로 경계 조건 확인: 여러 조각 크기(1바이트 포함), 끝에 덜 온 메시지, 치명적 머리
void self_check(const std::vector<Version>& versions) {
    gw::Stream s = gw::make_stream(20'000, 1010);

    std::vector<std::pair<std::string, Chunks>> schedules;
    auto add_schedules = [&](std::size_t total) {
        schedules.clear();
        for (std::size_t size : {1, 2, 3, 4, 5, 7, 16, 47, 256, 1460, 65536})
            schedules.push_back({"chunk " + std::to_string(size), gw::make_chunks(total, size)});
        schedules.push_back({"random 1..9", gw::make_chunks(total, 0, 9, 4)});
        schedules.push_back({"random 1..2920", gw::make_chunks(total, 0, 2920, 3)});
    };

    // (1) 끝에 덜 온 메시지 하나(앞 30바이트)를 붙인다. 건수는 그대로, 꼬리 30바이트가 남아야 한다.
    std::string partial;
    gw::Fields f;
    f.seq = 1;
    f.type = 'N';
    f.side = 'B';
    gw::encode(partial, f, 'N');  // 47바이트짜리 신규 주문
    partial.resize(30);
    std::string bytes = s.bytes + partial;
    gw::Result expected = s.expected;
    expected.tail = 30;
    add_schedules(bytes.size());
    for (const auto& [label, chunks] : schedules)
        for (const Version& v : versions) require_same(v.run(bytes, chunks).result, expected, v.name, label);

    // (2) 치명적 머리: 그 앞까지만 처리되고 뒤의 바이트는 모두 버려져야 한다.
    for (const char* bad_header : {"00a5", "0000", "1001", "-012", " 043", "+043"}) {
        std::string fatal_bytes = s.bytes + bad_header + s.bytes.substr(0, 5000);
        gw::Result fatal_expected = s.expected;
        fatal_expected.fatal = true;
        fatal_expected.tail = 0;
        add_schedules(fatal_bytes.size());
        for (const auto& [label, chunks] : schedules)
            for (const Version& v : versions)
                require_same(v.run(fatal_bytes, chunks).result, fatal_expected, v.name,
                             label + " fatal header '" + bad_header + "'");
    }
    std::printf("  self-check passed: %zu versions x %zu chunk schedules (1 .. 65536 bytes, random), tail, 6 fatal "
                "headers\n    (small stream: %lld messages, ok %lld gap %lld duplicate %lld too_low %lld bad %lld)\n",
                versions.size(), schedules.size(), s.expected.messages, s.expected.ok, s.expected.gap,
                s.expected.duplicate, s.expected.too_low, s.expected.bad);
}

struct Samples {
    std::vector<double> ns, mbs, p99, max;
};

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "10_gateway");
    const int reps = bench::default_reps();
    const long long kMessages = 2'000'000;

    std::printf("[10] gateway receive path\n");
    std::printf("  std::string: sizeof %zu bytes, inline (SSO) capacity %zu chars; bodies are %zu/%zu/%zu bytes\n",
                sizeof(std::string), std::string().capacity(), gw::kBodyNew, gw::kBodyCancel, gw::kBodyFill);

    std::vector<Version> versions;
    versions.push_back({"g0_naive", run_once<gw::G0Naive>});
    versions.push_back({"g1_view", run_once<gw::G1View>});
    versions.push_back({"g2_from_chars", run_once<gw::G2FromChars>});
    versions.push_back({"g3_direct_chunk", run_once<gw::G3DirectChunk>});
    versions.push_back({"g4_fixed_digits", run_once<gw::G4FixedDigits>});
    versions.push_back({"g0x_erase_each", run_once<gw::G0xEraseEach>});
    const std::size_t kLadder = 5;  // 앞의 다섯 개가 사다리

    self_check(versions);

    std::printf("  generating %lld messages...\n", kMessages);
    const gw::Stream s = gw::make_stream(kMessages, 10);
    const gw::Result& e = s.expected;
    std::printf("  stream: %zu bytes (%.1f MB), %lld messages, %.2f bytes/msg\n", s.bytes.size(),
                static_cast<double>(s.bytes.size()) / 1e6, e.messages,
                static_cast<double>(s.bytes.size()) / static_cast<double>(e.messages));
    std::printf("    well-formed by type: new %lld  cancel %lld  fill %lld\n", s.count_new, s.count_cancel,
                s.count_fill);
    std::printf("    outcomes: ok %lld  gap %lld  duplicate %lld  too_low %lld  bad %lld\n", e.ok, e.gap, e.duplicate,
                e.too_low, e.bad);
    const long long n_msgs = e.messages;
    csv.row("stream", "bytes", n_msgs, "count", {static_cast<double>(s.bytes.size())});
    csv.row("stream", "new", n_msgs, "count", {static_cast<double>(s.count_new)});
    csv.row("stream", "cancel", n_msgs, "count", {static_cast<double>(s.count_cancel)});
    csv.row("stream", "fill", n_msgs, "count", {static_cast<double>(s.count_fill)});
    csv.row("stream", "ok", n_msgs, "count", {static_cast<double>(e.ok)});
    csv.row("stream", "gap", n_msgs, "count", {static_cast<double>(e.gap)});
    csv.row("stream", "duplicate", n_msgs, "count", {static_cast<double>(e.duplicate)});
    csv.row("stream", "too_low", n_msgs, "count", {static_cast<double>(e.too_low)});
    csv.row("stream", "bad", n_msgs, "count", {static_cast<double>(e.bad)});

    // 조각 크기별: 모든 버전 (g0x 포함). 1,460바이트가 사다리 표다.
    struct Case {
        std::string name;
        long long n;  // CSV n 열: 고정 크기면 그 크기, 무작위면 최댓값
        std::size_t size;
    };
    const std::vector<Case> cases = {{"chunk_fixed", 16, 16},
                                     {"chunk_fixed", 256, 256},
                                     {"chunk_fixed", 1460, 1460},
                                     {"chunk_fixed", 65536, 65536},
                                     {"chunk_random", 2920, 0}};
    std::vector<std::vector<double>> sweep(versions.size());  // 요약 표용 (중앙값)
    for (const Case& c : cases) {
        const Chunks chunks = c.size > 0 ? gw::make_chunks(s.bytes.size(), c.size)
                                         : gw::make_chunks(s.bytes.size(), 0, 2920, 1460);
        std::string where = c.name + " " + std::to_string(c.n);
        std::printf("  -- %s bytes (%zu chunks)\n", where.c_str(), chunks.size());

        // 1) 검증 (워밍업을 겸한다)
        for (const Version& v : versions) require_same(v.run(s.bytes, chunks).result, e, v.name, where);

        // 2) 측정: rep마다 버전을 번갈아 실행한다
        std::vector<Samples> samples(versions.size());
        for (int rep = 0; rep < reps; ++rep) {
            for (std::size_t i = 0; i < versions.size(); ++i) {
                RunResult r = versions[i].run(s.bytes, chunks);
                require_same(r.result, e, versions[i].name, where + " (timed rep)");
                samples[i].ns.push_back(r.ns_per_msg);
                samples[i].mbs.push_back(r.mb_per_s);
                samples[i].p99.push_back(r.batch.p99);
                samples[i].max.push_back(r.batch.max);
            }
        }

        // 3) 기록
        double baseline = 0, previous = 0;
        for (std::size_t i = 0; i < versions.size(); ++i) {
            const std::string& name = versions[i].name;
            bench::Stats ns = csv.row(c.name, name, c.n, "ns_per_op", samples[i].ns);
            bench::Stats mbs = csv.row(c.name, name, c.n, "mb_per_s", samples[i].mbs);
            bench::Stats p99 = csv.row(c.name, name, c.n, "batch_p99_ns", samples[i].p99);
            bench::Stats mx = csv.row(c.name, name, c.n, "batch_max_ns", samples[i].max);
            sweep[i].push_back(ns.median);
            if (i == 0) baseline = previous = ns.median;
            double step = i < kLadder ? ns.median - previous : ns.median - baseline;
            std::printf("  %-16s %8.1f ns/msg (min %.1f, max %.1f)  x%.2f vs g0  %s %+7.1f ns  %7.0f MB/s"
                        " | batch p99 %.1f  max %.1f\n",
                        name.c_str(), ns.median, ns.min, ns.max, baseline / ns.median,
                        i < kLadder ? "step" : "vs g0", step, mbs.median, p99.median, mx.median);
            if (i < kLadder) previous = ns.median;
        }
        std::fflush(stdout);
    }

    std::printf("  -- ns/msg by chunk size (median)\n  %-16s", "");
    for (const Case& c : cases) std::printf(" %9s", c.size > 0 ? std::to_string(c.size).c_str() : "1..2920");
    std::printf("\n");
    for (std::size_t i = 0; i < versions.size(); ++i) {
        std::printf("  %-16s", versions[i].name.c_str());
        for (double x : sweep[i]) std::printf(" %9.1f", x);
        std::printf("\n");
    }

    // 비용 나누기: 마지막 버전(g4)에서 잘라내기만 vs 잘라내기 + 몸통 해석 + 순번 검사 (1,460바이트 조각)
    {
        const Chunks chunks = gw::make_chunks(s.bytes.size(), 1460);
        auto framing = run_once<gw::G4FramingOnly>;
        auto full = run_once<gw::G4FixedDigits>;
        if (framing(s.bytes, chunks).result.messages != e.messages) {
            std::fprintf(stderr, "RESULT MISMATCH: framing-only message count\n");
            return 1;
        }
        require_same(full(s.bytes, chunks).result, e, "g4_fixed_digits", "split");
        std::vector<double> ns_framing, ns_full;
        for (int rep = 0; rep < reps; ++rep) {
            ns_framing.push_back(framing(s.bytes, chunks).ns_per_msg);
            ns_full.push_back(full(s.bytes, chunks).ns_per_msg);
        }
        bench::Stats a = csv.row("split", "g4_framing_only", 1460, "ns_per_op", ns_framing);
        bench::Stats b = csv.row("split", "g4_full", 1460, "ns_per_op", ns_full);
        std::printf("  -- cost split, g4, 1460-byte chunks\n");
        std::printf("  %-16s %8.1f ns/msg (min %.1f, max %.1f)\n", "framing only", a.median, a.min, a.max);
        std::printf("  %-16s %8.1f ns/msg (min %.1f, max %.1f)  -> seq + parse %.1f ns/msg\n", "full", b.median, b.min,
                    b.max, b.median - a.median);
    }
    return 0;
}
