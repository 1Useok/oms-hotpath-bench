// 실험 1. 주문 ID로 주문 찾기
//
// 취소·체결·정정 메시지는 모두 "주문 ID로 주문을 찾는 일"에서 시작한다.
// 같은 조회를 세 가지 저장 방식으로 구현하고, 살아 있는 주문 수(N)를 늘려 가며 조회 1건의 시간을 잰다.
//
//   unordered_map : 버킷 배열 -> 노드(따로 할당된 메모리) 순서로 포인터를 따라간다.
//   dense_vector  : 주문 ID가 0..N-1 순번일 때 쓸 수 있다. ID가 곧 배열 위치라서 계산 없이 한 번에 간다.
//   flat_table    : ID가 순번이 아니어도 되는 해시 테이블. 주문을 배열 칸에 직접 넣는다(오픈 어드레싱).
//
// 그리고 장중에 주문이 계속 들어오는 상황(insert)을 따로 잰다. 삽입 하나하나의 시간 분포를 보면
// 노드 할당과 재해싱(rehash)이 "가끔 아주 느린 한 번"으로 나타난다.
//
// 빌드: g++ -std=c++20 -O2 bench/01_order_lookup.cpp -o 01_order_lookup
#include <list>
#include <unordered_map>

#include "common.hpp"

struct Order {
    std::uint64_t id;
    std::int64_t price;
    std::int32_t qty;
    std::int32_t symbol;
    char side;
    std::uint8_t status;
};  // 32바이트: 캐시 라인(64바이트) 하나에 주문 2개

// 오픈 어드레싱 해시 테이블 (선형 탐사).
// 노드를 따로 할당하지 않고 배열 칸에 주문을 직접 넣는다. 칸이 차 있으면 바로 옆 칸을 본다.
// 옆 칸은 같은 캐시 라인이거나 바로 다음 라인이라서, 충돌이 나도 메모리를 멀리 건너뛰지 않는다.
class FlatTable {
public:
    explicit FlatTable(std::size_t expected) {
        std::size_t capacity = 16;
        shift_ = 60;  // 64 - log2(16)
        while (capacity < expected * 2) {  // 절반 이상 차지 않게 잡는다
            capacity *= 2;
            --shift_;
        }
        slots_.assign(capacity, Order{kEmpty, 0, 0, 0, ' ', 0});
        mask_ = capacity - 1;
    }

    void insert(const Order& o) {
        std::size_t i = slot_of(o.id);
        while (slots_[i].id != kEmpty) i = (i + 1) & mask_;
        slots_[i] = o;
    }

    const Order* find(std::uint64_t id) const {
        std::size_t i = slot_of(id);
        while (true) {
            if (slots_[i].id == id) return &slots_[i];
            if (slots_[i].id == kEmpty) return nullptr;
            i = (i + 1) & mask_;
        }
    }

    std::size_t bytes() const { return slots_.size() * sizeof(Order); }

private:
    static constexpr std::uint64_t kEmpty = ~0ull;

    // ID에 큰 홀수를 곱해 윗비트를 쓴다. 순번 ID가 테이블 전체에 고르게 퍼진다.
    // (순번 ID를 그대로 칸 번호로 쓰면 dense_vector와 같아져서 "ID가 순번이 아닌 경우"를 대표하지 못한다)
    std::size_t slot_of(std::uint64_t id) const { return (id * 0x9E3779B97F4A7C15ull) >> shift_; }

    std::vector<Order> slots_;
    std::size_t mask_ = 0;
    int shift_ = 0;
};

// 조회 열을 처리하는 두 가지 방식. find(id)는 주문의 참조를 돌려준다.
// 두 방식 모두 "주문을 찾아 가격*수량을 더한다". 찾은 주문을 실제로 읽어야 캐시 미스가 드러난다.
//
// independent: 조회끼리 서로 무관하다. CPU는 앞 조회의 메모리 응답을 기다리는 동안 뒤 조회를 미리 시작하므로
//              (비순차 실행) 캐시 미스 여러 개가 겹쳐서 처리된다. "초당 몇 건"에 해당하는 값이 나온다.
template <class Find>
std::uint64_t sum_independent(const std::vector<std::uint32_t>& keys, Find find) {
    std::uint64_t sum = 0;
    for (std::uint32_t k : keys) {
        const Order& o = find(k);
        sum += static_cast<std::uint64_t>(o.price * o.qty);
    }
    return sum;
}

// chained: 앞 조회에서 읽은 값이 있어야 다음 키가 정해지게 만든다. status는 항상 1이라 dep은 항상 0이고
//          키는 바뀌지 않지만, CPU는 그 사실을 모르므로 앞 조회가 끝나야 다음 조회를 시작할 수 있다.
//          겹쳐 처리할 수 없으니 "조회 1건이 혼자 걸리는 시간"에 가까운 값이 나온다.
template <class Find>
std::uint64_t sum_chained(const std::vector<std::uint32_t>& keys, Find find) {
    std::uint64_t sum = 0;
    std::uint32_t dep = 0;
    for (std::uint32_t k : keys) {
        const Order& o = find(k + dep);
        sum += static_cast<std::uint64_t>(o.price * o.qty);
        dep = o.status - 1u;
    }
    return sum;
}

// 조회할 ID 목록을 미리 만든다 (시간 측정 구간 밖).
//   uniform: 모든 주문을 같은 확률로 조회
//   recent : 조회의 90%가 가장 최근 1%의 주문에 몰린다 (방금 낸 주문이 곧 체결·취소되는 상황)
std::vector<std::uint32_t> make_keys(std::size_t n, std::size_t count, bool recent, std::uint64_t seed) {
    bench::Rng rng(seed);
    std::size_t window = std::max<std::size_t>(16, n / 100);
    std::vector<std::uint32_t> keys(count);
    for (std::uint32_t& k : keys) {
        if (recent && rng.chance(0.9))
            k = static_cast<std::uint32_t>(n - 1 - rng.below(window));
        else
            k = static_cast<std::uint32_t>(rng.below(n));
    }
    return keys;
}

// ---------------------------------------------------------------- 장중 삽입 지연
// 주문 count건이 ID 순서대로 들어온다. 삽입 호출 하나를 시계 두 번으로 감싸 표본 하나를 얻는다.
// (표본마다 시계 비용이 더해져 있다. 실행 로그 첫 줄에 그 크기를 찍는다)
template <class Insert>
void time_inserts(std::size_t count, std::vector<std::uint32_t>& samples, Insert insert) {
    bench::Rng rng(42);
    samples.resize(count);
    for (std::size_t id = 0; id < count; ++id) {
        Order o{id, static_cast<std::int64_t>(1000 + rng.below(100000)), static_cast<std::int32_t>(1 + rng.below(100)),
                static_cast<std::int32_t>(rng.below(500)), 'B', 1};
        std::uint64_t t0 = bench::now_ns();
        insert(o);
        std::uint64_t t1 = bench::now_ns();
        samples[id] = static_cast<std::uint32_t>(t1 - t0);
    }
}

void run_insert_latency(bench::Csv& csv) {
    const std::size_t kInserts = 1'000'000;
    const int reps = bench::default_reps();
    using Map = std::unordered_map<std::uint64_t, Order>;

    // 만든 컨테이너와 표본은 이 함수가 끝날 때까지 없애지 않는다. rep 사이에 없애면 malloc이 그 메모리를
    // 다음 rep에 재사용해서, 운영체제에서 새 메모리를 받아 오는 비용이 첫 rep에만 나타난다.
    std::list<Map> maps;
    std::list<std::vector<Order>> vectors;
    std::list<std::vector<std::uint32_t>> samples;
    std::vector<const std::vector<std::uint32_t>*> reserved, unreserved, prealloc;

    for (int rep = 0; rep < reps; ++rep) {
        {  // reserve 없음: 노드 할당 + 원소 수가 버킷 수를 넘을 때마다 재해싱
            Map& m = maps.emplace_back();
            time_inserts(kInserts, samples.emplace_back(), [&](const Order& o) { m.emplace(o.id, o); });
            unreserved.push_back(&samples.back());
        }
        {  // 시작할 때 reserve(최대 건수): 버킷 배열은 미리 잡지만 노드는 삽입마다 할당한다
            Map& m = maps.emplace_back();
            m.reserve(kInserts);
            time_inserts(kInserts, samples.emplace_back(), [&](const Order& o) { m.emplace(o.id, o); });
            reserved.push_back(&samples.back());
        }
        {  // 미리 잡아 둔 배열: 삽입 = 자기 자리에 쓰기
            std::vector<Order>& v = vectors.emplace_back(kInserts);
            time_inserts(kInserts, samples.emplace_back(), [&](const Order& o) { v[o.id] = o; });
            prealloc.push_back(&samples.back());
        }
    }
    long long n = static_cast<long long>(kInserts);
    bench::write_distribution(csv, "insert", "unordered_map_no_reserve", n, unreserved);
    bench::write_distribution(csv, "insert", "unordered_map_reserved", n, reserved);
    bench::write_distribution(csv, "insert", "dense_vector_prealloc", n, prealloc);
}

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "01_order_lookup");
    const std::size_t kLookups = 1 << 20;  // 한 번 실행에 조회 약 100만 건

    bench::Stats timer = bench::measure_timer_overhead();
    std::printf("[01] order lookup by id   sizeof(Order)=%zu   timer overhead: median %.0f ns, min %.0f ns\n",
                sizeof(Order), timer.median, timer.min);
    csv.row("timer", "steady_clock", 0, "overhead_ns", {timer.median});

    // 삽입 지연을 먼저 잰다. 프로세스가 막 시작해 힙이 깨끗할 때 재야 "새 메모리를 받아 오는 비용"이 보인다.
    run_insert_latency(csv);

    // N = 400만이면 dense_vector가 128 MB로 L3(32 MiB)를 확실히 넘는다.
    for (std::size_t n : {1'000u, 10'000u, 100'000u, 1'000'000u, 4'000'000u}) {
        // 세 저장소에 같은 주문 N개를 넣는다.
        bench::Rng rng(42);
        std::unordered_map<std::uint64_t, Order> map;
        map.reserve(n);
        std::vector<Order> dense(n);
        FlatTable flat(n);
        for (std::size_t id = 0; id < n; ++id) {
            Order o{id, static_cast<std::int64_t>(1000 + rng.below(100000)),
                    static_cast<std::int32_t>(1 + rng.below(100)), static_cast<std::int32_t>(rng.below(500)), 'B', 1};
            map.emplace(id, o);
            dense[id] = o;
            flat.insert(o);
        }
        std::printf("  n=%zu  bytes: dense_vector=%zu  flat_table=%zu  unordered_map>=%zu (nodes only)\n", n,
                    n * sizeof(Order), flat.bytes(), n * (sizeof(Order) + 16));

        auto find_map = [&](std::uint32_t id) -> const Order& { return map.find(id)->second; };
        auto find_flat = [&](std::uint32_t id) -> const Order& { return *flat.find(id); };
        auto find_dense = [&](std::uint32_t id) -> const Order& { return dense[id]; };

        for (bool recent : {false, true}) {
            std::vector<std::uint32_t> keys = make_keys(n, kLookups, recent, 7);

            std::vector<bench::Variant> variants;
            variants.push_back({"unordered_map", [&] { return sum_independent(keys, find_map); }, {}});
            variants.push_back({"flat_table", [&] { return sum_independent(keys, find_flat); }, {}});
            variants.push_back({"dense_vector", [&] { return sum_independent(keys, find_dense); }, {}});
            bench::compare(csv, recent ? "recent" : "uniform", static_cast<long long>(n),
                           static_cast<double>(kLookups), variants);

            if (!recent) {
                std::vector<bench::Variant> chained;
                chained.push_back({"unordered_map", [&] { return sum_chained(keys, find_map); }, {}});
                chained.push_back({"flat_table", [&] { return sum_chained(keys, find_flat); }, {}});
                chained.push_back({"dense_vector", [&] { return sum_chained(keys, find_dense); }, {}});
                bench::compare(csv, "uniform_chained", static_cast<long long>(n), static_cast<double>(kLookups),
                               chained);
            }
        }
    }
    return 0;
}
