// 실험 7. 스레드 두 개: false sharing과 큐
//
// (a) false sharing
//   스레드 A는 카운터 a만, 스레드 B는 카운터 b만 올린다. 논리적으로는 서로 상관이 없다.
//   그런데 a와 b가 같은 캐시 라인(64바이트)에 있으면, 한쪽이 쓸 때마다 다른 코어의 캐시에 있던
//   그 라인이 무효가 되어 다시 가져와야 한다. alignas(64)로 둘을 다른 라인에 놓고 비교한다.
//
// (b) 스레드 사이 큐 (생산자 1, 소비자 1)
//   mutex_queue            : std::mutex + std::queue. 넣을 때와 뺄 때 모두 잠근다.
//   spsc_ring_same_line    : 잠금 없는 원형 버퍼. head와 tail이 같은 캐시 라인에 있다.
//   spsc_ring_alignas64    : 같은 버퍼인데 head와 tail을 alignas(64)로 다른 캐시 라인에 뗐다.
//   spsc_ring_cached_index : 뗀 것에 더해, 상대 쪽 위치를 매번 읽지 않고 필요할 때만 다시 읽는다.
//
// 스레드는 서로 다른 물리 코어에 고정한다(pthread_setaffinity_np). 이 파일만 POSIX 스레드 기능을 쓴다.
// WSL2에서는 가상 CPU가 실제 코어에 고정된다는 보장이 없어 결과가 흔들린다. 경향만 본다.
//
// 빌드: g++ -std=c++20 -O2 -pthread bench/07_threads.cpp -o 07_threads
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <mutex>
#include <queue>
#include <thread>

#include "common.hpp"

static void pin_to_cpu(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

// ---------------------------------------------------------------- (a) false sharing
// 구조체를 64바이트 경계에서 시작시켜, a와 b가 확실히 같은 캐시 라인에 놓이게 한다.
struct alignas(64) AdjacentCounters {
    std::atomic<std::uint64_t> a{0};
    std::atomic<std::uint64_t> b{0};  // a 바로 뒤 8바이트: 같은 캐시 라인
};

struct SeparatedCounters {
    alignas(64) std::atomic<std::uint64_t> a{0};
    alignas(64) std::atomic<std::uint64_t> b{0};  // 64바이트 뒤: 다른 캐시 라인
};

// 두 스레드가 각자 자기 카운터를 count번 올린다. 걸린 시간(ns)을 돌려준다.
template <class Counters>
double run_counters(Counters& c, std::uint64_t count, int cpu_a, int cpu_b, bool two_threads) {
    c.a = 0;
    c.b = 0;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    auto work = [&](std::atomic<std::uint64_t>& counter, int cpu) {
        pin_to_cpu(cpu);
        ready.fetch_add(1);
        while (!go.load()) {
        }
        for (std::uint64_t i = 0; i < count; ++i) counter.fetch_add(1, std::memory_order_relaxed);
    };
    std::thread ta(work, std::ref(c.a), cpu_a);
    std::thread tb;
    if (two_threads) tb = std::thread(work, std::ref(c.b), cpu_b);
    while (ready.load() < (two_threads ? 2 : 1)) {
    }
    std::uint64_t t0 = bench::now_ns();
    go.store(true);
    ta.join();
    if (two_threads) tb.join();
    std::uint64_t t1 = bench::now_ns();
    std::uint64_t expected = two_threads ? 2 * count : count;
    if (c.a.load() + c.b.load() != expected) {
        std::fprintf(stderr, "COUNTER MISMATCH\n");
        std::exit(1);
    }
    return static_cast<double>(t1 - t0);
}

// ---------------------------------------------------------------- (b) 큐
const std::size_t kQueueCapacity = 1 << 16;

class MutexQueue {
public:
    bool try_push(std::uint64_t v) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= kQueueCapacity) return false;
        queue_.push(v);
        return true;
    }
    bool try_pop(std::uint64_t& v) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        v = queue_.front();
        queue_.pop();
        return true;
    }

private:
    std::mutex mutex_;
    std::queue<std::uint64_t> queue_;
};

// 원형 버퍼의 두 위치 변수를 놓는 방법 두 가지.
// head(소비자가 쓴다)와 tail(생산자가 쓴다)이 같은 캐시 라인에 있으면 (a)의 false sharing이 큐 안에서 생긴다.
struct alignas(64) IndicesSameLine {
    std::atomic<std::size_t> head{0};
    std::atomic<std::size_t> tail{0};
};
struct IndicesSeparated {
    alignas(64) std::atomic<std::size_t> head{0};
    alignas(64) std::atomic<std::size_t> tail{0};
};

// 생산자 1명, 소비자 1명 전용 원형 버퍼. 생산자는 tail만, 소비자는 head만 고치므로 잠금이 필요 없다.
template <class Indices>
class SpscRing {
public:
    SpscRing() : buffer_(kQueueCapacity) {}
    bool try_push(std::uint64_t v) {
        std::size_t tail = idx_.tail.load(std::memory_order_relaxed);
        if (tail - idx_.head.load(std::memory_order_acquire) == kQueueCapacity) return false;  // 가득 참
        buffer_[tail & (kQueueCapacity - 1)] = v;
        idx_.tail.store(tail + 1, std::memory_order_release);  // 값을 쓴 뒤에 공개한다
        return true;
    }
    bool try_pop(std::uint64_t& v) {
        std::size_t head = idx_.head.load(std::memory_order_relaxed);
        if (head == idx_.tail.load(std::memory_order_acquire)) return false;  // 비어 있음
        v = buffer_[head & (kQueueCapacity - 1)];
        idx_.head.store(head + 1, std::memory_order_release);
        return true;
    }

private:
    std::vector<std::uint64_t> buffer_;
    Indices idx_;
};

// 위 버퍼는 넣을 때마다 상대의 위치(head)를, 뺄 때마다 상대의 위치(tail)를 읽는다. 그 읽기가 매번
// 다른 코어가 방금 쓴 캐시 라인을 가져오게 만든다. 이 버전은 상대 위치를 자기 쪽에 복사해 두고,
// 그 복사본으로 "가득 참/비어 있음"으로 보일 때만 진짜 값을 다시 읽는다.
class SpscRingCached {
public:
    SpscRingCached() : buffer_(kQueueCapacity) {}
    bool try_push(std::uint64_t v) {
        std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - cached_head_ == kQueueCapacity) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail - cached_head_ == kQueueCapacity) return false;
        }
        buffer_[tail & (kQueueCapacity - 1)] = v;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }
    bool try_pop(std::uint64_t& v) {
        std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head == cached_tail_) return false;
        }
        v = buffer_[head & (kQueueCapacity - 1)];
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

private:
    std::vector<std::uint64_t> buffer_;
    // 소비자가 쓰는 라인: head와, 소비자가 기억해 둔 tail
    alignas(64) std::atomic<std::size_t> head_{0};
    std::size_t cached_tail_ = 0;
    // 생산자가 쓰는 라인: tail과, 생산자가 기억해 둔 head
    alignas(64) std::atomic<std::size_t> tail_{0};
    std::size_t cached_head_ = 0;
};

// 생산자가 0..count-1을 넣고 소비자가 꺼내 더한다. 큐가 차거나 비면 될 때까지 다시 시도한다(busy-wait).
template <class Queue>
double run_queue(std::uint64_t count, int cpu_producer, int cpu_consumer) {
    Queue q;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::uint64_t received_sum = 0;
    std::thread producer([&] {
        pin_to_cpu(cpu_producer);
        ready.fetch_add(1);
        while (!go.load()) {
        }
        for (std::uint64_t i = 0; i < count; ++i)
            while (!q.try_push(i)) {
            }
    });
    std::thread consumer([&] {
        pin_to_cpu(cpu_consumer);
        ready.fetch_add(1);
        while (!go.load()) {
        }
        std::uint64_t sum = 0, v = 0;
        for (std::uint64_t i = 0; i < count; ++i) {
            while (!q.try_pop(v)) {
            }
            sum += v;
        }
        received_sum = sum;
    });
    while (ready.load() < 2) {
    }
    std::uint64_t t0 = bench::now_ns();
    go.store(true);
    producer.join();
    consumer.join();
    std::uint64_t t1 = bench::now_ns();
    if (received_sum != count * (count - 1) / 2) {
        std::fprintf(stderr, "QUEUE CHECKSUM MISMATCH\n");
        std::exit(1);
    }
    return static_cast<double>(t1 - t0);
}

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "07_threads");
    const int cpu_a = argc > 2 ? std::atoi(argv[2]) : 2;
    const int cpu_b = argc > 3 ? std::atoi(argv[3]) : 4;
    const int reps = bench::default_reps();
    const std::uint64_t kIncrements = 50'000'000;
    const std::uint64_t kMessages = 4'000'000;

    std::printf("[07] threads   pinned to cpu %d and cpu %d   sizeof(Adjacent)=%zu  sizeof(Separated)=%zu\n", cpu_a,
                cpu_b, sizeof(AdjacentCounters), sizeof(SeparatedCounters));
    std::printf("  setup: %llu increments per thread (atomic fetch_add, relaxed); %llu queue messages, capacity %zu\n",
                static_cast<unsigned long long>(kIncrements), static_cast<unsigned long long>(kMessages),
                kQueueCapacity);

    // (a) rep마다 세 경우를 번갈아 실행한다. 값은 "증가 1회당 ns" (각 스레드 기준).
    AdjacentCounters adjacent;
    SeparatedCounters separated;
    std::vector<double> single, adj, sep;
    for (int rep = -1; rep < reps; ++rep) {  // rep -1은 워밍업
        double s = run_counters(separated, kIncrements, cpu_a, cpu_b, false) / static_cast<double>(kIncrements);
        double a = run_counters(adjacent, kIncrements, cpu_a, cpu_b, true) / static_cast<double>(kIncrements);
        double p = run_counters(separated, kIncrements, cpu_a, cpu_b, true) / static_cast<double>(kIncrements);
        if (rep < 0) continue;
        single.push_back(s);
        adj.push_back(a);
        sep.push_back(p);
    }
    bench::Stats s1 = csv.row("false_sharing", "one_thread_alone", 1, "ns_per_op", single);
    bench::Stats s2 = csv.row("false_sharing", "two_threads_same_line", 2, "ns_per_op", adj);
    bench::Stats s3 = csv.row("false_sharing", "two_threads_alignas64", 2, "ns_per_op", sep);
    std::printf("  false_sharing  one_thread_alone       %7.2f ns/increment (min %.2f, max %.2f)\n", s1.median, s1.min, s1.max);
    std::printf("  false_sharing  two_threads_same_line  %7.2f ns/increment (min %.2f, max %.2f)\n", s2.median, s2.min, s2.max);
    std::printf("  false_sharing  two_threads_alignas64  %7.2f ns/increment (min %.2f, max %.2f)  x%.2f vs same_line\n",
                s3.median, s3.min, s3.max, s2.median / s3.median);

    // (b) 값은 "메시지 1건당 ns" (넣기부터 꺼내기까지 전체 시간 / 건수).
    std::vector<double> mutex_ns, same_ns, ring_ns, cached_ns;
    for (int rep = -1; rep < reps; ++rep) {
        double m = run_queue<MutexQueue>(kMessages, cpu_a, cpu_b) / static_cast<double>(kMessages);
        double s = run_queue<SpscRing<IndicesSameLine>>(kMessages, cpu_a, cpu_b) / static_cast<double>(kMessages);
        double r = run_queue<SpscRing<IndicesSeparated>>(kMessages, cpu_a, cpu_b) / static_cast<double>(kMessages);
        double c = run_queue<SpscRingCached>(kMessages, cpu_a, cpu_b) / static_cast<double>(kMessages);
        if (rep < 0) continue;
        mutex_ns.push_back(m);
        same_ns.push_back(s);
        ring_ns.push_back(r);
        cached_ns.push_back(c);
    }
    long long n = static_cast<long long>(kMessages);
    bench::Stats q1 = csv.row("queue", "mutex_queue", n, "ns_per_op", mutex_ns);
    bench::Stats q2 = csv.row("queue", "spsc_ring_same_line", n, "ns_per_op", same_ns);
    bench::Stats q3 = csv.row("queue", "spsc_ring_alignas64", n, "ns_per_op", ring_ns);
    bench::Stats q4 = csv.row("queue", "spsc_ring_cached_index", n, "ns_per_op", cached_ns);
    std::printf("  queue          mutex_queue          %7.2f ns/msg (min %.2f, max %.2f)  = %.1f M msg/s\n", q1.median,
                q1.min, q1.max, 1000.0 / q1.median);
    std::printf("  queue          spsc_ring_same_line  %7.2f ns/msg (min %.2f, max %.2f)  = %.1f M msg/s  x%.2f\n",
                q2.median, q2.min, q2.max, 1000.0 / q2.median, q1.median / q2.median);
    std::printf("  queue          spsc_ring_alignas64  %7.2f ns/msg (min %.2f, max %.2f)  = %.1f M msg/s  x%.2f\n",
                q3.median, q3.min, q3.max, 1000.0 / q3.median, q1.median / q3.median);
    std::printf("  queue          spsc_ring_cached_idx %7.2f ns/msg (min %.2f, max %.2f)  = %.1f M msg/s  x%.2f\n",
                q4.median, q4.min, q4.max, 1000.0 / q4.median, q1.median / q4.median);
    return 0;
}
