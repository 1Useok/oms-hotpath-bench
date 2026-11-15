// 실험 8의 입력: 한 줄에 메시지 하나인 텍스트 열을 고정 시드로 만든다.
//
//   T <종목> <가격>                      시세            약 69%
//   N <주문ID> <종목> <B|S> <가격> <수량>  신규 주문        약 14%
//   A <주문ID>                           거래소 접수 확인  약 10%
//   C <주문ID>                           취소            약 5%
//   형식이 깨진 줄                                         약 1%
//
// 정상 메시지 안에도 거부될 주문(중복 ID, 수량 한도, 가격 밴드 등)과 튀는 시세를 일정 비율로 섞는다.
// 생성기는 OMS의 판정을 흉내 내지 않는다. 그럴듯한 줄을 만들 뿐이고, 판정은 각 OMS 버전이 한다.
#pragma once

#include <string>
#include <vector>

#include "../common.hpp"
#include "rules.hpp"

namespace oms {

inline std::vector<std::string> make_messages(std::size_t count, std::uint64_t seed) {
    bench::Rng rng(seed);

    // 종목 500개: 서로 다른 6자리 코드와 시작 가격
    struct Symbol {
        std::string code;
        long long price;
    };
    const int kSymbols = 500;
    const int kUnknownSymbols = 20;  // 시세가 한 번도 오지 않는 종목 (NO_MARKET_DATA용)
    std::vector<Symbol> symbols;
    std::vector<std::string> unknown_codes;
    std::vector<char> used(1'000'000, 0);
    while (static_cast<int>(symbols.size() + unknown_codes.size()) < kSymbols + kUnknownSymbols) {
        int code = static_cast<int>(rng.below(1'000'000));
        if (used[code]) continue;
        used[code] = 1;
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%06d", code);
        if (static_cast<int>(symbols.size()) < kSymbols)
            symbols.push_back({buf, static_cast<long long>(1000 + rng.below(300000))});
        else
            unknown_codes.push_back(buf);
    }
    // 일부 종목에 메시지가 몰리게 한다 (u^3: 앞 번호 종목일수록 자주 나온다)
    auto pick_symbol = [&]() -> Symbol& {
        double u = rng.uniform();
        return symbols[static_cast<std::size_t>(u * u * u * kSymbols)];
    };

    const std::vector<std::string> malformed = {
        "X 1 2 3", "", "C", "A", "N 5 005930 B", "T 005930 abc", "N abc 005930 B 100 1", "T 005930 70000 1",
        "T 59A30 100", "T 5930 70000", "C 12 34", "A x1", "T 005930", "N 7 005930 B 70500 10 extra",
        "T 005930 12.5", "N 8 005930 BS 100 1", "TT 005930 100",
    };

    std::vector<std::string> lines;
    lines.reserve(count);
    long long next_id = 1;
    std::vector<long long> ack_queue;  // 접수 확인을 기다리는 주문 ID (먼저 낸 것부터)
    std::size_t ack_head = 0;

    auto push_tick = [&] {
        Symbol& s = pick_symbol();
        // 평소에는 직전 가격에서 ±0.3% 이내로 움직인다
        s.price += s.price * (static_cast<long long>(rng.below(601)) - 300) / 100000;
        if (s.price < 1000) s.price = 1000;
        long long shown = s.price;
        double t = rng.uniform();
        if (t < 0.0030) {
            shown = s.price * 13 / 10;  // 한 번만 튄 값: SPIKE로 걸러져야 한다
        } else if (t < 0.0035) {
            // 가격대 자체가 20% 이동: 이후 시세가 계속 새 가격대라 SPIKE, SPIKE, SHIFT 순으로 인정된다
            bool up = s.price < 2000 || (s.price < 400000 && rng.chance(0.5));
            s.price = up ? s.price * 12 / 10 : s.price * 8 / 10;
            shown = s.price;
        } else if (t < 0.0045) {
            shown = rng.chance(0.5) ? 0 : -s.price;  // 잘못된 가격
        }
        lines.push_back("T " + s.code + " " + std::to_string(shown));
    };

    while (lines.size() < count) {
        double r = rng.uniform();
        if (r < 0.01) {
            lines.push_back(malformed[rng.below(malformed.size())]);
        } else if (r < 0.70) {
            push_tick();
        } else if (r < 0.84) {
            // 신규 주문: 기본은 통과할 주문이고, 일부만 한 군데씩 고장 낸다
            const Symbol& s = pick_symbol();
            long long id = next_id;
            bool fresh_id = true;
            std::string code = s.code;
            char side = rng.chance(0.5) ? 'B' : 'S';
            long long price = s.price * (1000 + static_cast<long long>(rng.below(61)) - 30) / 1000;  // ±3%
            long long qty = static_cast<long long>(1 + rng.below(100));
            double t = rng.uniform();
            if (t < 0.010 && next_id > 1) {
                id = next_id - 1 - static_cast<long long>(rng.below(static_cast<std::uint64_t>(std::min<long long>(next_id - 1, 100))));
                fresh_id = false;  // 최근에 쓴 ID를 다시 쓴다
            } else if (t < 0.012) {
                id = MAX_ORDER_ID + 1 + static_cast<long long>(rng.below(1000));
                fresh_id = false;
            } else if (t < 0.014) {
                id = 0;
                fresh_id = false;
            } else if (t < 0.019) {
                side = 'X';
            } else if (t < 0.024) {
                qty = 0;
            } else if (t < 0.029) {
                qty = 5000;
            } else if (t < 0.034) {
                price = -price;
            } else if (t < 0.044) {
                price = price * 12 / 10;  // 현재가에서 20% 벗어난 가격
            } else if (t < 0.049) {
                qty = 1000;  // 가격이 10만 원을 넘으면 주문 금액 한도 초과
            } else if (t < 0.054) {
                code = unknown_codes[rng.below(unknown_codes.size())];
            }
            lines.push_back("N " + std::to_string(id) + " " + code + " " + side + " " + std::to_string(price) + " " +
                            std::to_string(qty));
            if (fresh_id) {
                ack_queue.push_back(id);
                ++next_id;
            }
        } else if (r < 0.94) {
            // 접수 확인: 대부분 먼저 낸 주문부터 차례로 온다
            if (rng.chance(0.01)) {
                lines.push_back("A " + std::to_string(next_id + 1000 + static_cast<long long>(rng.below(1000))));
            } else if (ack_head < ack_queue.size()) {
                lines.push_back("A " + std::to_string(ack_queue[ack_head++]));
            } else {
                push_tick();
            }
        } else {
            // 취소: 최근 2만 건 안의 주문 중 하나
            if (next_id == 1) {
                push_tick();
            } else if (rng.chance(0.02)) {
                lines.push_back("C " + std::to_string(next_id + 5000));
            } else {
                long long window = std::min<long long>(next_id - 1, 20000);
                long long id = next_id - 1 - static_cast<long long>(rng.below(static_cast<std::uint64_t>(window)));
                lines.push_back("C " + std::to_string(id));
            }
        }
    }
    return lines;
}

}  // namespace oms
