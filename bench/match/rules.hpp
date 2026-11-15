// 실험 9의 모든 매칭 엔진 버전(v0~v5)이 함께 쓰는 입력 형식, 업무 규칙, 검증 도구.
// 버전 사이에 다른 것은 자료구조뿐이도록, 판정 순서와 체결 후 포지션 계산은 모두 여기 둔다.
//
// 처리하는 메시지 (파싱은 실험 6, 8의 몫이므로 이미 구조체로 풀려 있다):
//   New{id, 계좌, 종목, 방향, 가격, 수량}, Cancel{id}, Kill{켜기/끄기}
// 계좌와 종목은 문자열 코드("ACC0012", "005930")와 정수 번호를 둘 다 들고 온다.
// v0은 문자열만, v1부터는 정수만 쓴다.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace match {

const long long MAX_PRICE = 1'000'000'000;
const long long MAX_QTY = 1'000;
const long long MAX_NOTIONAL = 100'000'000;
const long long MAX_POSITION = 5'000;  // 계좌 x 종목별 보유 수량 한도 (매수, 매도 각각)

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };
enum class MsgType : std::uint8_t { New = 0, Cancel = 1, Kill = 2 };

struct Msg {
    MsgType type = MsgType::New;
    Side side = Side::Buy;
    bool kill_on = false;  // Kill 메시지: true면 켜기, false면 끄기
    int account = 0;       // 정수 번호 (v1+)
    int symbol = 0;
    long long id = 0;
    long long price = 0;
    long long qty = 0;
    std::string account_code;  // 문자열 코드 (v0)
    std::string symbol_code;
};

// 종목 정보. 시작할 때 정해지고 바뀌지 않는다.
//   가격 밴드: 기준가 ±10%. 밴드 안의 가격은 floor + k * tick (k = 0 .. n_levels-1) 로 나타낼 수 있다.
//   작업 부하는 밴드 안에서는 틱 단위 가격만 만든다 (v4의 배열 위치 계산이 이 가정에 기댄다).
struct SymbolInfo {
    std::string code;
    long long ref = 0;
    long long tick = 0;
    long long floor = 0;
    int n_levels = 0;
};

struct Setup {
    std::vector<SymbolInfo> symbols;
    std::vector<std::string> accounts;
    long long max_id = 0;  // 작업 부하에 나오는 주문 ID는 모두 1..max_id 안이다 (v2+가 배열 크기로 쓴다)
};

// ---------------------------------------------------------------- 주문 상태
// None(저장 안 됨) -> Live -> PartiallyFilled -> Filled
//                     Live / PartiallyFilled -> Canceled
// 거부된 주문은 저장하지 않는다.
enum class Status : std::uint8_t { None = 0, Live = 1, PartiallyFilled = 2, Filled = 3, Canceled = 4 };

// 아직 호가창에 남아 있을 수 있는 상태인가 (취소할 수 있는가)
inline bool is_open(Status s) { return s == Status::Live || s == Status::PartiallyFilled; }

// 체결 뒤의 상태
inline Status status_after_fill(long long filled, long long qty) {
    return filled == qty ? Status::Filled : Status::PartiallyFilled;
}

// ---------------------------------------------------------------- 처리 결과
enum Outcome : int {
    NEW_FILLED,       // 들어오자마자 전량 체결
    NEW_PARTIAL,      // 일부 체결 후 나머지는 호가창에 남음
    NEW_RESTED,       // 체결 없이 호가창에 남음
    REJ_KILL,         // 킬 스위치가 켜져 있음
    REJ_DUP_ID,       // 이미 있는 주문 ID
    REJ_QTY,          // 수량이 1..MAX_QTY 밖
    REJ_PRICE,        // 가격이 1..MAX_PRICE 밖
    REJ_NOTIONAL,     // 주문 금액 한도 초과
    REJ_BAND,         // 기준가 ±10% 밖
    REJ_POSITION,     // 전량 체결을 가정하면 보유 한도 초과
    CANCEL_OK,
    CANCEL_UNKNOWN,   // 없는 주문 ID
    CANCEL_FINISHED,  // 이미 끝난 주문 (전량 체결 또는 취소)
    KILL_ON,
    KILL_OFF,
    kOutcomeCount,
};

inline const char* outcome_name(int o) {
    static const char* const names[kOutcomeCount] = {
        "NEW_FILLED",   "NEW_PARTIAL",  "NEW_RESTED", "REJ_KILL",  "REJ_DUP_ID",
        "REJ_QTY",      "REJ_PRICE",    "REJ_NOTIONAL", "REJ_BAND", "REJ_POSITION",
        "CANCEL_OK",    "CANCEL_UNKNOWN", "CANCEL_FINISHED", "KILL_ON", "KILL_OFF",
    };
    return names[o];
}

// ---------------------------------------------------------------- 신규 주문 검사 (이 순서, 먼저 걸린 것이 이유)
// 1단계: 저장소와 종목 정보 없이 할 수 있는 검사. 통과면 kOutcomeCount를 돌려준다.
inline Outcome check_static(bool kill_on, bool duplicate, long long price, long long qty) {
    if (kill_on) return REJ_KILL;
    if (duplicate) return REJ_DUP_ID;
    if (qty < 1 || qty > MAX_QTY) return REJ_QTY;
    if (price < 1 || price > MAX_PRICE) return REJ_PRICE;
    if (qty * price > MAX_NOTIONAL) return REJ_NOTIONAL;
    return kOutcomeCount;
}

// 2단계: 기준가 ±10% 안인가
inline bool within_band(long long price, long long ref) {
    long long diff = price - ref;
    if (diff < 0) diff = -diff;
    return diff * 10 <= ref;
}

// ---------------------------------------------------------------- 포지션
// qty: 보유 수량 (매도 초과면 음수), cost: 보유분의 원가 합계 (항상 0 이상, 평균가 = cost / |qty|)
// realized: 실현 손익, open_buy/open_sell: 아직 체결되지 않은 같은 방향 주문 수량
struct Position {
    long long qty = 0;
    long long cost = 0;
    long long realized = 0;
    long long open_buy = 0;
    long long open_sell = 0;
};

inline bool is_empty(const Position& p) {
    return p.qty == 0 && p.cost == 0 && p.realized == 0 && p.open_buy == 0 && p.open_sell == 0;
}

// 3단계: 이 주문이 전량 체결되고, 같은 방향 미체결 주문도 모두 체결된다고 가정해도 한도 안인가
inline bool position_ok(const Position& p, Side side, long long qty) {
    if (side == Side::Buy) return p.qty + p.open_buy + qty <= MAX_POSITION;
    return p.open_sell + qty - p.qty <= MAX_POSITION;
}

inline void add_open(Position& p, Side side, long long qty) {
    if (side == Side::Buy)
        p.open_buy += qty;
    else
        p.open_sell += qty;
}

inline void remove_open(Position& p, Side side, long long qty) { add_open(p, side, -qty); }

// 체결 q주를 price에 반영한다: 미체결 수량 차감, 이동평균 원가, 실현 손익, 0을 지나 반대로 넘어가는 경우.
// 정수로만 계산한다 (버전마다 같은 순서로 부르면 결과가 비트 단위로 같다).
inline void apply_fill(Position& p, Side side, long long price, long long q) {
    remove_open(p, side, q);
    long long signed_q = side == Side::Buy ? q : -q;
    if (p.qty == 0 || (p.qty > 0) == (signed_q > 0)) {  // 같은 방향으로 늘어난다: 원가에 더한다
        p.cost += price * q;
        p.qty += signed_q;
        return;
    }
    long long held = p.qty > 0 ? p.qty : -p.qty;
    long long closed = q < held ? q : held;
    long long basis = p.cost * closed / held;  // 줄어드는 몫의 원가 (정수 나눗셈, 버림)
    p.realized += p.qty > 0 ? price * closed - basis : basis - price * closed;
    p.cost -= basis;
    p.qty += p.qty > 0 ? -closed : closed;
    long long rest = q - closed;
    if (rest > 0) {  // 0을 지나 반대 방향 포지션이 된다
        p.cost = price * rest;
        p.qty = signed_q > 0 ? rest : -rest;
    }
}

// ---------------------------------------------------------------- 검증용 해시
inline std::uint64_t mix(std::uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

inline std::uint64_t u64(long long x) { return static_cast<std::uint64_t>(x); }

// 코드 문자열 -> 64비트 키 (FNV-1a). 버전마다 같은 값이 나와야 하므로 std::hash를 쓰지 않는다.
inline std::uint64_t code_key(const std::string& s) {
    std::uint64_t h = 1469598103934665603ull;
    for (char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

// 실행 중에 쌓는 결과: 결과별 건수, 체결 통계, 사건 순서 해시
struct Tally {
    std::array<long long, kOutcomeCount> counts{};
    long long trades = 0;
    long long traded_qty = 0;
    long long msgs_with_trade = 0;  // 체결이 한 건 이상 난 신규 주문 메시지 수
    long long kill_canceled = 0;    // 킬 스위치가 취소한 주문 수
    long long live = 0;             // 지금 호가창에 있는 주문 수
    std::uint64_t event_hash = 0;   // 체결과 취소를 일어난 순서대로 섞은 값

    void trade(long long price, long long qty, long long buy_id, long long sell_id) {
        ++trades;
        traded_qty += qty;
        std::uint64_t h = mix(event_hash ^ (u64(price) * 0x9E3779B97F4A7C15ull));
        h = mix(h ^ u64(qty));
        h = mix(h ^ u64(buy_id));
        event_hash = mix(h ^ (u64(sell_id) << 1));
    }
    void cancel(long long id, long long leaves) {
        std::uint64_t h = mix(event_hash ^ (u64(id) * 0xD6E8FEB86659FD93ull + 1));
        event_hash = mix(h ^ u64(leaves));
    }

    bool operator==(const Tally&) const = default;
};

// 최종 상태 해시: 저장 순서가 버전마다 달라도(해시맵 대 배열) 같도록 항목별 해시를 더하기로 합친다.
inline std::uint64_t hash_order(long long id, Status status, long long filled) {
    std::uint64_t h = mix(u64(id) * 7 + 3);
    return mix(h ^ (u64(filled) << 8 | static_cast<std::uint64_t>(status)));
}

inline std::uint64_t hash_position(std::uint64_t account_key, std::uint64_t symbol_key, const Position& p) {
    std::uint64_t h = mix(account_key ^ mix(symbol_key + 11));
    h = mix(h ^ u64(p.qty));
    h = mix(h ^ u64(p.cost));
    h = mix(h ^ u64(p.realized));
    h = mix(h ^ u64(p.open_buy));
    return mix(h ^ (u64(p.open_sell) << 1));
}

// 호가 한 칸: (종목, 방향, 가격)으로 시작해서 대기열의 주문 ID를 앞에서부터 차례로 섞는다.
inline std::uint64_t level_seed(std::uint64_t symbol_key, Side side, long long price) {
    return mix(symbol_key ^ mix(u64(price) * 2 + static_cast<std::uint64_t>(side)));
}
inline std::uint64_t level_step(std::uint64_t h, long long id) { return mix(h ^ (u64(id) * 0x9E3779B97F4A7C15ull)); }

// 두 버전의 Summary가 같으면 모든 메시지에 같은 판정을 내렸고, 같은 순서로 체결/취소했고, 같은 상태로 끝났다고 본다.
struct Summary {
    Tally tally;
    std::uint64_t state_hash = 0;
    long long stored_orders = 0;

    bool operator==(const Summary&) const = default;
};

}  // namespace match
