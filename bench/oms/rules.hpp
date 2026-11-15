// 실험 8의 모든 OMS 버전(v0~v4)이 함께 쓰는 업무 규칙과 검증 도구.
// 규칙은 손으로 짠 OMS와 같고, 두 가지만 더했다:
//   - 종목코드는 숫자 6자리여야 한다 (아니면 형식 오류)
//   - 주문 ID는 1..MAX_ORDER_ID 범위여야 한다 (세션 안에서 순번으로 매기는 ID를 가정)
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace oms {

const long long MAX_PRICE = 1'000'000'000;
const long long MAX_QTY = 1'000;
const long long MAX_NOTIONAL = 100'000'000;
const long long MAX_ORDER_ID = 2'000'000;

// 종목별 시세 상태 (급등락 필터용)
struct SymbolState {
    long long last = 0;       // 마지막으로 인정한 가격
    long long candidate = 0;  // 튄 가격 후보
    int spike_count = 0;
    int ticks = 0;            // 받은 정상 형식 시세 수
};

// 주문 상태: New(접수) -> Live(거래소 확인) -> Canceled. 거부된 주문은 저장하지 않는다.
enum class Status : std::uint8_t { None = 0, New = 1, Live = 2, Canceled = 3 };

// price가 base에서 10% 넘게 벗어났는가
inline bool is_far(long long price, long long base) {
    long long diff = price - base;
    if (diff < 0) diff = -diff;
    return diff * 10 > base;
}

// ---------------------------------------------------------------- 버전 간 결과 비교
// 처리 결과별 건수와 최종 상태(종목 상태 전체 + 주문 전체)의 해시. 두 버전의 Summary가 같으면
// 모든 메시지에 같은 판정을 내렸고 같은 상태로 끝났다고 본다.
struct Summary {
    std::map<std::string, long long> counts;
    std::uint64_t state_hash = 0;
    std::size_t symbols = 0;
    std::size_t orders = 0;

    bool operator==(const Summary& other) const {
        return counts == other.counts && state_hash == other.state_hash && symbols == other.symbols &&
               orders == other.orders;
    }
};

inline std::uint64_t mix(std::uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// 저장 순서가 버전마다 달라도(해시맵 대 배열) 같은 값이 나오도록, 항목별 해시를 더하기로 합친다.
inline std::uint64_t hash_symbol(long long code, const SymbolState& s) {
    std::uint64_t h = mix(static_cast<std::uint64_t>(code) + 1);
    h = mix(h ^ static_cast<std::uint64_t>(s.last));
    h = mix(h ^ static_cast<std::uint64_t>(s.candidate));
    h = mix(h ^ (static_cast<std::uint64_t>(s.spike_count) << 32 | static_cast<std::uint64_t>(s.ticks)));
    return h;
}

inline std::uint64_t hash_order(long long id, long long code, char side, long long price, long long qty,
                                Status status) {
    std::uint64_t h = mix(static_cast<std::uint64_t>(id) * 7 + 3);
    h = mix(h ^ static_cast<std::uint64_t>(code));
    h = mix(h ^ static_cast<std::uint64_t>(price));
    h = mix(h ^ (static_cast<std::uint64_t>(qty) << 16 | static_cast<std::uint64_t>(side) << 8 |
                 static_cast<std::uint64_t>(status)));
    return h;
}

}  // namespace oms
