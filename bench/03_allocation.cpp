// 실험 3. 주문 객체 할당: new/delete 대 미리 잡아 둔 풀(pool)
//
// 주문은 계속 생기고 사라진다. 그때마다 new/delete를 부르는 방식과,
// 시작할 때 주문 N개 자리를 한꺼번에 잡아 두고 빈 자리 목록(free list)에서 꺼내 쓰는 방식을 비교한다.
// 평균이 아니라 분포(p50, p99, p99.9, max)를 본다. 할당은 "가끔 아주 느린 한 번"이 문제이기 때문이다.
//
//   fill       : 처음 N개를 연달아 할당 (힙이 커지는 구간. 운영체제에서 새 페이지를 받아 와야 한다)
//   churn      : 할당과 해제가 무작위로 섞인 정상 상태 (연산마다 시계를 찍어 분포를 본다)
//   churn_bulk : 같은 일을 시계 없이 통째로 재서 평균 ns/op를 본다 (시계 비용이 빠진 값)
//   traverse   : 그 뒤 살아 있는 주문을 모두 훑는다 (힙에 흩어진 주문 대 풀에 모여 있는 주문)
//
// 빌드: g++ -std=c++20 -O2 bench/03_allocation.cpp -o 03_allocation
#include <list>

#include "common.hpp"

struct Order {
    std::uint64_t id;
    std::int64_t price;
    std::int64_t qty;
    std::int64_t filled;
    std::int64_t created_ns;
    std::int64_t updated_ns;
    std::uint64_t client_ref;
    std::int32_t symbol;
    char side;
    std::uint8_t status;  // 0 = 빈 자리, 1 = 살아 있음
};  // 64바이트 = 캐시 라인 하나

// ---------------------------------------------------------------- 두 가지 할당기
struct HeapAllocator {
    Order* alloc() { return new Order; }
    void release(Order* o) { delete o; }
};

// 풀: 주문 capacity개를 연속된 배열 하나로 미리 잡는다. vector 생성자가 모든 칸을 0으로 채우면서
// 메모리를 한 번씩 건드리므로, 운영체제에서 페이지를 받아 오는 비용은 시작할 때 다 치른다.
// 빈 자리는 번호를 쌓아 둔 스택으로 관리한다. 할당 = 번호 하나 꺼내기, 해제 = 번호 하나 넣기.
class OrderPool {
public:
    explicit OrderPool(std::size_t capacity) : storage_(capacity) {
        free_.reserve(capacity);
        for (std::size_t i = capacity; i > 0; --i) free_.push_back(static_cast<std::uint32_t>(i - 1));
    }
    Order* alloc() {
        std::uint32_t index = free_.back();
        free_.pop_back();
        return &storage_[index];
    }
    void release(Order* o) {
        o->status = 0;
        free_.push_back(static_cast<std::uint32_t>(o - storage_.data()));
    }
    const std::vector<Order>& storage() const { return storage_; }

private:
    std::vector<Order> storage_;
    std::vector<std::uint32_t> free_;  // 빈 자리 번호 (맨 뒤가 다음에 줄 자리)
};

inline void init_order(Order* o, std::uint64_t id) {
    o->id = id;
    o->price = static_cast<std::int64_t>(1000 + id % 5000);
    o->qty = static_cast<std::int64_t>(1 + id % 100);
    o->filled = 0;
    o->created_ns = static_cast<std::int64_t>(id);
    o->updated_ns = static_cast<std::int64_t>(id);
    o->client_ref = id * 3;
    o->symbol = static_cast<std::int32_t>(id % 500);
    o->side = 'B';
    o->status = 1;
}

// ---------------------------------------------------------------- 작업 부하 (칸 번호 열)
struct Workload {
    std::size_t n = 0;                    // 주문 포인터 칸 수
    std::vector<std::uint32_t> warm_ops;  // 정상 상태로 만드는 구간 (시간 재지 않음)
    std::vector<std::uint32_t> timed_ops; // 연산마다 시계를 찍는 구간
    std::vector<std::uint32_t> bulk_ops;  // 통째로 재는 구간
};

// ---------------------------------------------------------------- 한 rep의 원본 측정값
struct RepResult {
    std::vector<std::uint32_t> fill_ns;         // 연산별 표본
    std::vector<std::uint32_t> churn_alloc_ns;  // 연산별 표본
    std::vector<std::uint32_t> churn_free_ns;   // 연산별 표본
    double churn_bulk_ns_per_op = 0;
    double traverse_ptr_ns = 0;   // 살아 있는 주문 1개당 (포인터 목록 순서로 방문)
    double traverse_scan_ns = 0;  // 풀 전용: 저장 배열을 처음부터 끝까지 훑기
    double build_ns_per_slot = 0; // 풀 전용: 풀을 만드는 데 든 시간
    std::uint64_t checksum = 0;
    std::size_t live = 0;
    std::vector<Order*> slots;
    std::vector<Order*> live_orders;  // 살아 있는 주문만 모은 목록 (칸 순서. 메모리 주소 순서와는 무관하다)
};

// slots: 주문 포인터 n칸. 연산 하나 = 칸 하나를 골라, 비어 있으면 주문을 만들어 넣고 차 있으면 지운다.
// 어느 칸이 언제 비워질지 무작위라서 주문 수명이 제각각이 된다.
template <class Allocator>
void run_rep(Allocator& a, const Workload& w, RepResult& r) {
    r.slots.assign(w.n, nullptr);
    std::vector<Order*>& slots = r.slots;
    std::uint64_t next_id = 1;
    std::uint64_t checksum = 0;

    // (1) fill: 처음 n개 할당. 연산마다 시계를 찍는다.
    r.fill_ns.resize(w.n);
    for (std::size_t i = 0; i < w.n; ++i) {
        std::uint64_t t0 = bench::now_ns();
        Order* o = a.alloc();
        init_order(o, next_id++);
        slots[i] = o;
        std::uint64_t t1 = bench::now_ns();
        r.fill_ns[i] = static_cast<std::uint32_t>(t1 - t0);
    }

    auto toggle = [&](std::uint32_t i) {
        if (slots[i] == nullptr) {
            Order* o = a.alloc();
            init_order(o, next_id++);
            slots[i] = o;
            return true;
        }
        checksum += slots[i]->id;
        a.release(slots[i]);
        slots[i] = nullptr;
        return false;
    };

    // (2) 정상 상태에 이를 때까지 섞는다 (시간 재지 않음). 끝나면 칸의 절반쯤이 살아 있다.
    for (std::uint32_t i : w.warm_ops) toggle(i);

    // (3) churn: 연산마다 시계를 찍는다.
    r.churn_alloc_ns.reserve(w.timed_ops.size());
    r.churn_free_ns.reserve(w.timed_ops.size());
    for (std::uint32_t i : w.timed_ops) {
        std::uint64_t t0 = bench::now_ns();
        bool was_alloc = toggle(i);
        std::uint64_t t1 = bench::now_ns();
        if (was_alloc)
            r.churn_alloc_ns.push_back(static_cast<std::uint32_t>(t1 - t0));
        else
            r.churn_free_ns.push_back(static_cast<std::uint32_t>(t1 - t0));
    }

    // (4) churn_bulk: 같은 종류의 연산을 시계 없이 통째로 잰다.
    std::uint64_t b0 = bench::now_ns();
    for (std::uint32_t i : w.bulk_ops) toggle(i);
    std::uint64_t b1 = bench::now_ns();
    r.churn_bulk_ns_per_op = static_cast<double>(b1 - b0) / static_cast<double>(w.bulk_ops.size());

    // (5) traverse: 살아 있는 주문의 포인터 목록을 따라가며 가격*수량을 더한다.
    //     목록은 미리 만들어 두어(시간 재지 않음) 측정 구간에는 "포인터를 따라가 읽기"만 남긴다.
    const int passes = 5;
    for (Order* o : slots) r.live += (o != nullptr);
    r.live_orders.reserve(r.live);
    for (Order* o : slots)
        if (o != nullptr) r.live_orders.push_back(o);
    std::uint64_t exposure = 0;
    std::uint64_t t0 = bench::now_ns();
    for (int p = 0; p < passes; ++p) {
        std::uint64_t sum = 0;
        for (const Order* o : r.live_orders) sum += static_cast<std::uint64_t>(o->price * o->qty);
        bench::do_not_optimize(sum);
        exposure = sum;
    }
    std::uint64_t t1 = bench::now_ns();
    r.traverse_ptr_ns = static_cast<double>(t1 - t0) / static_cast<double>(passes * r.live);
    r.checksum = checksum + exposure + r.live;
}

// 풀 전용: 포인터 목록을 거치지 않고 저장 배열을 처음부터 끝까지 주소 순서대로 훑는다.
// 빈 자리는 status(0 또는 1)를 곱해서 0으로 만든다. if로 건너뛰면 "살아 있나?"를 CPU가 예측하지 못해
// (절반이 빈 자리) 분기 예측 실패 비용이 메모리 비용을 가려 버린다.
double pool_linear_scan(const OrderPool& pool, std::size_t live, std::uint64_t* exposure_out) {
    const int passes = 5;
    std::uint64_t t0 = bench::now_ns();
    for (int p = 0; p < passes; ++p) {
        std::uint64_t sum = 0;
        for (const Order& o : pool.storage()) sum += static_cast<std::uint64_t>(o.price * o.qty * o.status);
        bench::do_not_optimize(sum);
        *exposure_out = sum;
    }
    std::uint64_t t1 = bench::now_ns();
    return static_cast<double>(t1 - t0) / static_cast<double>(passes * live);
}

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "03_allocation");
    const int reps = bench::default_reps();
    const std::size_t kTimedOps = 1 << 20;
    const std::vector<std::size_t> sizes = {10'000, 100'000, 1'000'000};

    bench::Stats timer = bench::measure_timer_overhead();
    std::printf("[03] allocation   sizeof(Order)=%zu   timer overhead: median %.0f ns, min %.0f ns per sample\n",
                sizeof(Order), timer.median, timer.min);
    csv.row("timer", "steady_clock", 0, "overhead_ns", {timer.median});
    csv.row("timer", "steady_clock", 0, "overhead_min_ns", {timer.min});

    // ---- 1단계: 측정. 이 단계에서는 큰 메모리를 하나도 해제하지 않는다.
    // glibc malloc은 해제된 메모리를 다음 new에 재사용한다. 측정 도중 큰 버퍼나 지난 rep의 주문을 해제하면
    // 다음 rep의 new가 "이미 받아 둔 메모리"를 쓰게 되어, 힙이 처음 커질 때의 비용(fill)이 사라져 보인다.
    // 그래서 작업 부하, 표본, 풀, 주문을 모두 끝까지 들고 있다가 2단계가 끝난 뒤에 정리한다.
    std::list<Workload> workloads;
    std::list<OrderPool> pools;
    std::list<RepResult> heap_results, pool_results;

    for (std::size_t n : sizes) {
        bench::Rng rng(2026);
        Workload& w = workloads.emplace_back();
        w.n = n;
        auto fill_random = [&](std::vector<std::uint32_t>& ops, std::size_t count) {
            ops.resize(count);
            for (std::uint32_t& i : ops) i = static_cast<std::uint32_t>(rng.below(n));
        };
        fill_random(w.warm_ops, n * 4);
        fill_random(w.timed_ops, kTimedOps);
        fill_random(w.bulk_ops, kTimedOps);

        for (int rep = 0; rep < reps; ++rep) {
            HeapAllocator heap;
            RepResult& h = heap_results.emplace_back();
            run_rep(heap, w, h);
            // 빈 칸을 모두 다시 채워 둔다 (시간 재지 않음). 해제된 주문 자리가 남아 있으면 다음 rep의 new가
            // 그 자리부터 재사용하기 때문이다. 이렇게 해 두면 다음 rep의 fill은 다시 새 메모리에서 시작한다.
            for (Order*& o : h.slots)
                if (o == nullptr) o = new Order;

            std::uint64_t c0 = bench::now_ns();
            OrderPool& pool = pools.emplace_back(n);
            std::uint64_t c1 = bench::now_ns();
            RepResult& p = pool_results.emplace_back();
            run_rep(pool, w, p);
            p.build_ns_per_slot = static_cast<double>(c1 - c0) / static_cast<double>(n);

            std::uint64_t scan_exposure = 0, ptr_exposure = 0;
            p.traverse_scan_ns = pool_linear_scan(pool, p.live, &scan_exposure);
            for (const Order* o : p.live_orders) ptr_exposure += static_cast<std::uint64_t>(o->price * o->qty);

            if (h.checksum != p.checksum || scan_exposure != ptr_exposure) {
                std::fprintf(stderr, "CHECKSUM MISMATCH n=%zu heap=%llu pool=%llu\n", n,
                             static_cast<unsigned long long>(h.checksum),
                             static_cast<unsigned long long>(p.checksum));
                return 1;
            }
        }
    }

    // ---- 2단계: 통계 계산과 기록
    auto heap_it = heap_results.begin();
    auto pool_it = pool_results.begin();
    for (std::size_t n : sizes) {
        std::vector<const std::vector<std::uint32_t>*> h_fill, h_alloc, h_free, p_fill, p_alloc, p_free;
        std::vector<double> h_bulk, p_bulk, h_trav, p_trav, p_scan, p_build;
        for (int rep = 0; rep < reps; ++rep, ++heap_it, ++pool_it) {
            h_fill.push_back(&heap_it->fill_ns);
            h_alloc.push_back(&heap_it->churn_alloc_ns);
            h_free.push_back(&heap_it->churn_free_ns);
            p_fill.push_back(&pool_it->fill_ns);
            p_alloc.push_back(&pool_it->churn_alloc_ns);
            p_free.push_back(&pool_it->churn_free_ns);
            h_bulk.push_back(heap_it->churn_bulk_ns_per_op);
            p_bulk.push_back(pool_it->churn_bulk_ns_per_op);
            h_trav.push_back(heap_it->traverse_ptr_ns);
            p_trav.push_back(pool_it->traverse_ptr_ns);
            p_scan.push_back(pool_it->traverse_scan_ns);
            p_build.push_back(pool_it->build_ns_per_slot);
        }
        long long nn = static_cast<long long>(n);
        bench::write_distribution(csv, "fill", "new_delete", nn, h_fill);
        bench::write_distribution(csv, "fill", "pool", nn, p_fill);
        bench::write_distribution(csv, "churn_alloc", "new_delete", nn, h_alloc);
        bench::write_distribution(csv, "churn_alloc", "pool", nn, p_alloc);
        bench::write_distribution(csv, "churn_free", "new_delete", nn, h_free);
        bench::write_distribution(csv, "churn_free", "pool", nn, p_free);

        bench::Stats hb = csv.row("churn_bulk", "new_delete", nn, "ns_per_op", h_bulk);
        bench::Stats pb = csv.row("churn_bulk", "pool", nn, "ns_per_op", p_bulk);
        bench::Stats ht = csv.row("traverse", "new_delete_ptr", nn, "ns_per_op", h_trav);
        bench::Stats pt = csv.row("traverse", "pool_ptr", nn, "ns_per_op", p_trav);
        bench::Stats ps = csv.row("traverse", "pool_linear_scan", nn, "ns_per_op", p_scan);
        bench::Stats pc = csv.row("pool_build", "pool", nn, "ns_per_slot", p_build);
        std::printf("  churn_bulk   n=%-8lld new_delete %.2f ns/op   pool %.2f ns/op   (no per-op timer)\n", nn,
                    hb.median, pb.median);
        std::printf("  traverse     n=%-8lld new_delete_ptr %.2f   pool_ptr %.2f   pool_linear_scan %.2f ns/live order\n",
                    nn, ht.median, pt.median, ps.median);
        std::printf("  pool_build   n=%-8lld %.2f ns/slot (paid once at startup)\n", nn, pc.median);
        std::fflush(stdout);
    }

    for (RepResult& h : heap_results)
        for (Order* o : h.slots) delete o;
    return 0;
}
