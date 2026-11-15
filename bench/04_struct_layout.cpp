// 실험 4. 구조체 배치: 같은 계산인데 주문 하나가 메모리를 얼마나 차지하느냐
//
// (a) risk_scan: "살아 있는 주문 전체의 가격*수량 합"을 여섯 가지 배치로 잰다.
//     계산은 모두 같다. 다른 것은 주문 하나를 읽을 때 캐시로 딸려 들어오는 바이트 수뿐이다.
//
//   fat_aos    152 B : 모든 필드를 한 구조체에. 문자 필드는 std::string (긴 문자열은 힙에 따로 있다)
//   fixed_aos   96 B : 같은 필드. 문자 필드를 고정 길이 char 배열로 (구조체 안에 다 들어 있다)
//   padded_aos  40 B : 숫자 필드만. 단, 필드 순서 때문에 빈칸(padding)이 16 B 들어간다
//   packed_aos  24 B : 같은 필드를 큰 것부터 다시 늘어놓아 빈칸을 줄였다
//   hot_only    16 B : 훑기에 필요한 필드(가격, 수량)만 떼어 낸 구조체 (hot/cold 분리)
//   soa         12 B : 가격 배열과 수량 배열을 따로 둔다 (Structure of Arrays)
//
// (b) tag_scan: 주문마다 문자 필드(client_tag)의 글자 하나를 읽는다.
//     std::string은 구조체 -> 힙의 글자들로 한 번 더 건너가야 하고, char 배열은 구조체 안에서 끝난다.
//
// N을 키우면 작업 데이터가 L1(32 KiB) -> L2(1 MiB) -> L3(32 MiB) -> 메모리로 넘어간다.
// 하드웨어 카운터를 쓸 수 없는 환경이라, 캐시 미스는 이 크기 변화에 따른 시간 변화로 추정한다.
//
// 빌드: g++ -std=c++20 -O2 bench/04_struct_layout.cpp -o 04_struct_layout
#include <cstring>
#include <string>

#include "common.hpp"

struct OrderFat {
    std::int64_t id;
    std::string symbol;      // std::string 하나가 32 B. 15자 이하는 그 안에 직접 들어간다 (SSO)
    char side;
    std::int64_t price;
    std::int64_t qty;
    bool canceled;
    std::string account;     // "ACC-0001" (8자, SSO)
    std::string client_tag;  // 20자: 15자를 넘어서 글자들은 힙에 따로 할당된다
    std::int64_t created_ns;
    std::int64_t updated_ns;
};

struct OrderFixed {
    std::int64_t id;
    char symbol[12];
    char side;
    bool canceled;
    std::int64_t price;
    std::int64_t qty;
    char account[16];
    char client_tag[24];
    std::int64_t created_ns;
    std::int64_t updated_ns;
};

// 필드를 "생각나는 순서"로 적은 경우. int64는 8의 배수 주소에 놓여야 해서 char/bool 뒤에 7 B씩 빈칸이 생긴다.
struct OrderPadded {
    char side;           // 1 B + 빈칸 7 B
    std::int64_t price;  // 8 B
    bool canceled;       // 1 B + 빈칸 7 B
    std::int64_t id;     // 8 B
    std::int32_t qty;    // 4 B + 빈칸 4 B
};

// 같은 필드를 큰 것부터 적은 경우.
struct OrderPacked {
    std::int64_t id;     // 8 B
    std::int64_t price;  // 8 B
    std::int32_t qty;    // 4 B
    char side;           // 1 B
    bool canceled;       // 1 B + 빈칸 2 B
};

// 훑기에 필요한 필드만. 나머지(cold)는 다른 배열에 두고 필요할 때 번호로 찾아간다.
struct OrderHot {
    std::int64_t price;
    std::int32_t qty;
    std::int32_t cold_index;
};

// 원소 n개에 대해 value(i)를 passes번 더한다.
// 모든 배치가 이 함수 하나를 같이 쓰므로, 차이는 value(i)가 읽는 메모리의 모양에서만 나온다.
template <class Value>
std::uint64_t scan(std::size_t passes, std::size_t n, Value value) {
    std::uint64_t total = 0;
    for (std::size_t p = 0; p < passes; ++p) {
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < n; ++i) sum += static_cast<std::uint64_t>(value(i));
        bench::do_not_optimize(sum);  // 매번 합을 "쓴 것"으로 만들어 훑기가 지워지지 않게 한다
        total += sum;
    }
    return total;
}

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "04_struct_layout");

    std::printf("[04] struct layout\n");
    std::printf("  sizeof: OrderFat %zu  OrderFixed %zu  OrderPadded %zu  OrderPacked %zu  OrderHot %zu  SoA %zu"
                "   (alignof all = %zu)\n",
                sizeof(OrderFat), sizeof(OrderFixed), sizeof(OrderPadded), sizeof(OrderPacked), sizeof(OrderHot),
                sizeof(std::int64_t) + sizeof(std::int32_t), alignof(OrderPadded));
    csv.row("sizeof", "fat_aos", 0, "bytes", {static_cast<double>(sizeof(OrderFat))});
    csv.row("sizeof", "fixed_aos", 0, "bytes", {static_cast<double>(sizeof(OrderFixed))});
    csv.row("sizeof", "padded_aos", 0, "bytes", {static_cast<double>(sizeof(OrderPadded))});
    csv.row("sizeof", "packed_aos", 0, "bytes", {static_cast<double>(sizeof(OrderPacked))});
    csv.row("sizeof", "hot_only", 0, "bytes", {static_cast<double>(sizeof(OrderHot))});
    csv.row("sizeof", "soa", 0, "bytes", {static_cast<double>(sizeof(std::int64_t) + sizeof(std::int32_t))});

    // 가장 큰 N만큼 배열을 한 번 만들고, 실험마다 앞에서 N개만 훑는다.
    // N = 2^23(약 839만)이면 가장 작은 soa도 96 MB라서 L3(32 MiB)를 확실히 넘는다.
    const std::size_t kMaxN = std::size_t{1} << 23;
    bench::Rng rng(4);
    std::vector<OrderFat> fat(kMaxN);
    std::vector<OrderFixed> fixed(kMaxN);
    std::vector<OrderPadded> padded(kMaxN);
    std::vector<OrderPacked> packed(kMaxN);
    std::vector<OrderHot> hot(kMaxN);
    std::vector<std::int64_t> soa_price(kMaxN);
    std::vector<std::int32_t> soa_qty(kMaxN);
    for (std::size_t i = 0; i < kMaxN; ++i) {
        std::int64_t price = static_cast<std::int64_t>(1000 + rng.below(500000));
        std::int32_t qty = static_cast<std::int32_t>(1 + rng.below(1000));
        std::int64_t id = static_cast<std::int64_t>(i);
        char tag[24];
        std::snprintf(tag, sizeof(tag), "STRAT-MOM-%010llu", static_cast<unsigned long long>(rng.below(10'000'000'000ull)));

        fat[i] = OrderFat{id, "005930", 'B', price, qty, false, "ACC-0001", tag, id, id};
        OrderFixed& f = fixed[i];
        f = OrderFixed{};
        f.id = id;
        std::strcpy(f.symbol, "005930");
        f.side = 'B';
        f.price = price;
        f.qty = qty;
        std::strcpy(f.account, "ACC-0001");
        std::strcpy(f.client_tag, tag);
        f.created_ns = f.updated_ns = id;
        padded[i] = OrderPadded{'B', price, false, id, qty};
        packed[i] = OrderPacked{id, price, qty, 'B', false};
        hot[i] = OrderHot{price, qty, static_cast<std::int32_t>(i)};
        soa_price[i] = price;
        soa_qty[i] = qty;
    }

    for (std::size_t n = 1 << 8; n <= kMaxN; n *= 2) {
        // 한 번 실행에 훑는 원소 수를 약 1,600만 개로 맞춘다 (N이 작으면 여러 번 훑는다).
        const std::size_t passes = std::max<std::size_t>(1, (std::size_t{1} << 24) / n);
        const double ops = static_cast<double>(passes * n);

        // (a) 가격*수량 합
        std::vector<bench::Variant> risk;
        risk.push_back({"fat_aos", [&] {
                            return scan(passes, n, [&](std::size_t i) { return fat[i].price * fat[i].qty; });
                        }, {}});
        risk.push_back({"fixed_aos", [&] {
                            return scan(passes, n, [&](std::size_t i) { return fixed[i].price * fixed[i].qty; });
                        }, {}});
        risk.push_back({"padded_aos", [&] {
                            return scan(passes, n, [&](std::size_t i) { return padded[i].price * padded[i].qty; });
                        }, {}});
        risk.push_back({"packed_aos", [&] {
                            return scan(passes, n, [&](std::size_t i) { return packed[i].price * packed[i].qty; });
                        }, {}});
        risk.push_back({"hot_only", [&] {
                            return scan(passes, n, [&](std::size_t i) { return hot[i].price * hot[i].qty; });
                        }, {}});
        risk.push_back({"soa", [&] {
                            return scan(passes, n, [&](std::size_t i) { return soa_price[i] * soa_qty[i]; });
                        }, {}});
        bench::compare(csv, "risk_scan", static_cast<long long>(n), ops, risk);

        // (b) 문자 필드의 마지막 글자(20번째)를 읽어 더한다
        std::vector<bench::Variant> tag;
        tag.push_back({"fat_aos", [&] {
                           return scan(passes, n, [&](std::size_t i) { return fat[i].client_tag[19]; });
                       }, {}});
        tag.push_back({"fixed_aos", [&] {
                           return scan(passes, n, [&](std::size_t i) { return fixed[i].client_tag[19]; });
                       }, {}});
        bench::compare(csv, "tag_scan", static_cast<long long>(n), ops, tag);
    }
    return 0;
}
