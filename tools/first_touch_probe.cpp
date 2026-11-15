// 보조 도구: "새 메모리를 처음 건드리는 비용"이 이 환경에서 얼마나, 얼마나 자주 나오는지 센다.
//
// 64바이트 malloc을 100만 번 하면서(전부 들고 있는다) 한 번 한 번의 시간을 재고, 구간별 횟수를 찍는다.
// 인자로 MiB 수를 주면, 재기 전에 그만큼의 다른 메모리를 먼저 잡아 건드린다.
//
// 실험 1(insert)과 실험 3(fill)의 p99, p99.9가 무엇에서 나오는지 확인하려고 만들었다.
//   - 0.5~5 us 구간 횟수 ≒ 새로 받은 4 KiB 페이지 수 (페이지 폴트)
//   - 10 us 이상 구간 횟수가 같은 프로그램인데도 실행할 때마다 크게 달라지면,
//     그 비용은 할당기 설계가 아니라 가상머신(WSL2)이 메모리를 붙여 주는 방식에서 온다는 뜻이다.
//     (이 PC에서는 연달아 세 번 돌렸을 때 1,187회 / 1,317회 / 40회였다. results/first_touch_probe.txt)
//
// 빌드: g++ -std=c++20 -O2 tools/first_touch_probe.cpp -o first_touch_probe
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

static std::uint64_t now_ns() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

int main(int argc, char** argv) {
    const long pre_mib = argc > 1 ? std::atol(argv[1]) : 0;
    std::vector<char> pre(static_cast<std::size_t>(pre_mib) << 20, 1);  // 먼저 건드려 둘 메모리

    const int n = 1'000'000;
    std::vector<std::uint32_t> samples(n, 0);  // 미리 0으로 채워 둔다 (측정 중 페이지 폴트가 나지 않게)
    std::vector<char*> keep(n, nullptr);

    for (int i = 0; i < n; ++i) {
        std::uint64_t t0 = now_ns();
        char* p = static_cast<char*>(std::malloc(64));
        p[0] = 1;
        p[63] = 1;
        std::uint64_t t1 = now_ns();
        keep[i] = p;
        samples[i] = static_cast<std::uint32_t>(t1 - t0);
    }

    long under = 0, fault = 0, mid = 0, slow = 0;
    for (std::uint32_t s : samples) {
        if (s < 500) ++under;
        else if (s < 5'000) ++fault;
        else if (s < 10'000) ++mid;
        else ++slow;
    }
    std::printf("pre-touched %5ld MiB | <0.5us: %7ld | 0.5-5us: %6ld | 5-10us: %5ld | >=10us: %5ld\n", pre_mib, under,
                fault, mid, slow);
    for (char* p : keep) std::free(p);
    return 0;
}
