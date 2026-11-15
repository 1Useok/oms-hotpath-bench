// 실험 9의 입력: 이미 파싱된 메시지 열을 고정 시드로 만든다.
//
//   신규 주문  약 65%   수동 주문(중심가 뒤쪽에 쌓임)과 공격 주문(중심가를 건너가 체결됨)이 반씩
//   취소       약 34%   예전에 낸 수동 주문 중 하나 (그 사이 체결됐으면 CANCEL_FINISHED가 된다)
//   킬 스위치  몇 쌍     켜고, 2,000 메시지 뒤에 끈다
//
// 신규 주문 안에 거부될 주문(중복 ID, 수량, 가격, 금액, 밴드, 큰 수량)을 일정 비율로 섞는다.
// 생성기는 엔진의 판정을 흉내 내지 않는다. 그럴듯한 메시지를 만들 뿐이고, 판정은 각 엔진 버전이 한다.
#pragma once

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../common.hpp"
#include "rules.hpp"

namespace match {

// 호가창 모양을 정하는 값들
struct Shape {
    const char* name;
    std::size_t messages;
    int symbols;
    int accounts;
    int live_target;  // 취소 대기열을 이 길이 이상으로 유지한다 (= 살아 있는 수동 주문 수의 대략적인 크기)
    int passive_max;  // 수동 주문: 중심가에서 1..passive_max 틱 뒤
    int cross_max;    // 공격 주문: 중심가에서 0..cross_max 틱 건너편
    int mid_range;    // 종목별 중심가가 기준가에서 움직일 수 있는 범위 (틱)
    int kill_pairs;   // 킬 스위치 켜기/끄기 쌍의 수
    std::uint64_t seed;
};

struct Workload {
    Setup setup;
    std::vector<Msg> msgs;
};

// 종목 n개(서로 다른 6자리 코드, 틱 크기, 기준가)와 계좌 m개를 만든다.
// 기준가 = 틱 x K (K = 4000..7999) 이므로 밴드(±10%)는 기준가 양쪽으로 K/10 틱, 호가 칸은 2*(K/10)+1개.
inline Setup make_setup(int n_symbols, int n_accounts, bench::Rng& rng) {
    Setup setup;
    const long long ticks[] = {1, 5, 10, 50, 100};
    std::vector<char> used(1'000'000, 0);
    while (static_cast<int>(setup.symbols.size()) < n_symbols) {
        int code = static_cast<int>(rng.below(1'000'000));
        if (used[code]) continue;
        used[code] = 1;
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%06d", code);
        SymbolInfo s;
        s.code = buf;
        s.tick = ticks[rng.below(5)];
        long long k = 4000 + static_cast<long long>(rng.below(4000));
        long long band = k / 10;
        s.ref = s.tick * k;
        s.floor = s.ref - band * s.tick;
        s.n_levels = static_cast<int>(2 * band + 1);
        setup.symbols.push_back(s);
    }
    for (int a = 0; a < n_accounts; ++a) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "ACC%04d", a);
        setup.accounts.push_back(buf);
    }
    return setup;
}

inline Msg make_new(const Setup& setup, long long id, int account, int symbol, Side side, long long price,
                    long long qty) {
    Msg m;
    m.type = MsgType::New;
    m.id = id;
    m.account = account;
    m.symbol = symbol;
    m.side = side;
    m.price = price;
    m.qty = qty;
    m.account_code = setup.accounts[account];
    m.symbol_code = setup.symbols[symbol].code;
    return m;
}

inline Msg make_cancel(long long id) {
    Msg m;
    m.type = MsgType::Cancel;
    m.id = id;
    return m;
}

inline Msg make_kill(bool on) {
    Msg m;
    m.type = MsgType::Kill;
    m.kill_on = on;
    return m;
}

inline Workload make_workload(const Shape& sh) {
    bench::Rng rng(sh.seed);
    Workload w;
    w.setup = make_setup(sh.symbols, sh.accounts, rng);
    const Setup& setup = w.setup;
    std::vector<int> mid(setup.symbols.size(), 0);  // 기준가 대비 중심가 (틱)

    // 킬 스위치 위치: 메시지 열을 kill_pairs+1 등분한 지점에서 켜고 2,000 메시지 뒤에 끈다
    std::vector<std::pair<std::size_t, bool>> kills;
    for (int k = 0; k < sh.kill_pairs; ++k) {
        std::size_t at = (static_cast<std::size_t>(k) + 1) * sh.messages / (static_cast<std::size_t>(sh.kill_pairs) + 1);
        kills.push_back({at, true});
        kills.push_back({at + 2000, false});
    }
    std::size_t next_kill = 0;

    w.msgs.reserve(sh.messages);
    long long next_id = 1;
    std::vector<long long> pending;  // 나중에 취소할 수동 주문 (낸 순서)
    std::size_t head = 0;
    long long last_canceled = 0;

    while (w.msgs.size() < sh.messages) {
        if (next_kill < kills.size() && w.msgs.size() == kills[next_kill].first) {
            bool on = kills[next_kill].second;
            w.msgs.push_back(make_kill(on));
            if (on) {  // 모두 취소됐으니 취소 대기열을 비운다
                pending.clear();
                head = 0;
            }
            ++next_kill;
            continue;
        }

        double r = rng.uniform();
        std::size_t waiting = pending.size() - head;
        if (r >= 0.65 && waiting >= static_cast<std::size_t>(sh.live_target)) {
            // 취소: 대부분 가장 오래된 16건 중 하나. 일부는 없는 ID, 일부는 방금 취소한 ID를 다시.
            double t = rng.uniform();
            if (t < 0.01) {
                w.msgs.push_back(make_cancel(next_id + 1 + static_cast<long long>(rng.below(1000))));
            } else if (t < 0.02 && last_canceled != 0) {
                w.msgs.push_back(make_cancel(last_canceled));
            } else {
                std::size_t span = waiting < 16 ? waiting : 16;
                std::size_t j = head + rng.below(span);
                std::swap(pending[head], pending[j]);
                last_canceled = pending[head++];
                w.msgs.push_back(make_cancel(last_canceled));
            }
            if (head > 1'000'000) {  // 앞쪽에 쓴 칸을 정리한다
                pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(head));
                head = 0;
            }
            continue;
        }

        // 신규 주문
        double u = rng.uniform();
        int sym = static_cast<int>(u * u * static_cast<double>(setup.symbols.size()));  // 앞 번호 종목에 몰린다
        const SymbolInfo& info = setup.symbols[sym];
        int band = (info.n_levels - 1) / 2;
        if (rng.chance(0.05)) {
            int step = rng.chance(0.5) ? 1 : -1;
            if (mid[sym] + step <= sh.mid_range && mid[sym] + step >= -sh.mid_range) mid[sym] += step;
        }
        int account = static_cast<int>(rng.below(static_cast<std::uint64_t>(sh.accounts)));
        Side side = rng.chance(0.5) ? Side::Buy : Side::Sell;
        bool aggressive = rng.chance(0.48);
        int offset;
        if (aggressive) {
            int c = static_cast<int>(rng.below(static_cast<std::uint64_t>(sh.cross_max) + 1));
            offset = side == Side::Buy ? mid[sym] + c : mid[sym] - c;
        } else {
            int d = 1 + static_cast<int>(rng.below(static_cast<std::uint64_t>(sh.passive_max)));
            offset = side == Side::Buy ? mid[sym] - d : mid[sym] + d;
        }
        long long price = info.ref + offset * info.tick;
        long long qty = 1 + static_cast<long long>(rng.below(100));
        long long id = next_id;
        bool fresh = true;
        bool injected = true;
        double t = rng.uniform();
        if (t < 0.010 && next_id > 1) {
            long long back = std::min<long long>(next_id - 1, 1000);
            id = next_id - 1 - static_cast<long long>(rng.below(static_cast<std::uint64_t>(back)));
            fresh = false;  // 최근에 쓴 ID를 다시 쓴다
        } else if (t < 0.015) {
            qty = 0;
        } else if (t < 0.020) {
            qty = MAX_QTY + 1 + static_cast<long long>(rng.below(4000));
        } else if (t < 0.023) {
            price = -price;
        } else if (t < 0.024) {
            price = MAX_PRICE + info.tick;
        } else if (t < 0.034) {
            qty = 500 + static_cast<long long>(rng.below(501));  // 비싼 종목은 금액 한도, 싼 종목은 보유 한도에 걸리기 쉽다
        } else if (t < 0.044) {
            long long out = band + 1 + static_cast<long long>(rng.below(50));
            price = info.ref + (rng.chance(0.5) ? out : -out) * info.tick;
        } else {
            injected = false;
        }
        w.msgs.push_back(make_new(setup, id, account, sym, side, price, qty));
        if (fresh) {
            ++next_id;
            if (!injected && !aggressive) pending.push_back(id);
        }
    }
    w.setup.max_id = next_id - 1 + 2000;  // 없는 ID 취소(next_id + 1..1000)도 범위 안에 들도록 여유를 둔다
    return w;
}

// ---------------------------------------------------------------- 실험 9-C 킬 스위치 준비 메시지
// 이미 끝난 주문 finished건과 살아 있는 주문 live건을 만드는 메시지를 emit(msg)로 하나씩 넘긴다 (저장하지 않는다).
//   끝난 주문: 절반은 같은 계좌가 기준가에 낸 매수/매도 한 쌍(서로 전량 체결), 절반은 낸 뒤 바로 취소.
//   살아 있는 주문: 기준가에서 1..20틱 떨어진 수동 주문. 끝난 주문 사이에 고르게 섞는다 (ID가 전 범위에 퍼진다).
// 마지막에 Kill ON 한 건을 따로 보내서 그 처리 시간만 잰다.
inline long long kill_prep_max_id(long long finished, int live) { return finished + live + 10; }

template <class Emit>
void kill_prep_messages(const Setup& setup, long long finished, int live, std::uint64_t seed, Emit&& emit) {
    bench::Rng rng(seed);
    const int n_sym = static_cast<int>(setup.symbols.size());
    const int n_acc = static_cast<int>(setup.accounts.size());
    long long next_id = 1;
    long long done = 0;
    int placed = 0;
    const long long every = finished / live > 0 ? finished / live : 1;
    long long since_live = 0;
    while (done < finished || placed < live) {
        if (placed < live && (since_live >= every || done >= finished)) {
            int sym = static_cast<int>(rng.below(static_cast<std::uint64_t>(n_sym)));
            int acc = static_cast<int>(rng.below(static_cast<std::uint64_t>(n_acc)));
            const SymbolInfo& info = setup.symbols[sym];
            Side side = rng.chance(0.5) ? Side::Buy : Side::Sell;
            long long d = 1 + static_cast<long long>(rng.below(20));
            long long price = info.ref + (side == Side::Buy ? -d : d) * info.tick;
            emit(make_new(setup, next_id++, acc, sym, side, price, 1 + static_cast<long long>(rng.below(100))));
            ++placed;
            since_live = 0;
            continue;
        }
        int sym = static_cast<int>(rng.below(static_cast<std::uint64_t>(n_sym)));
        int acc = static_cast<int>(rng.below(static_cast<std::uint64_t>(n_acc)));
        const SymbolInfo& info = setup.symbols[sym];
        long long qty = 1 + static_cast<long long>(rng.below(100));
        if (rng.chance(0.5)) {
            emit(make_new(setup, next_id++, acc, sym, Side::Buy, info.ref, qty));
            emit(make_new(setup, next_id++, acc, sym, Side::Sell, info.ref, qty));
        } else {
            for (int k = 0; k < 2; ++k) {
                long long id = next_id++;
                emit(make_new(setup, id, acc, sym, Side::Buy, info.ref - 50 * info.tick, qty));
                emit(make_cancel(id));
            }
        }
        done += 2;
        since_live += 2;
    }
}

}  // namespace match
