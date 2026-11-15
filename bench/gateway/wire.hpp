// 게이트웨이 수신 경로가 다루는 전문 형식과, 모든 버전이 똑같이 따르는 규칙.
//
// ---------------------------------------------------------------- 전문 형식 (이 벤치에서 정한 것)
// 메시지 하나 = 머리 4바이트 + 몸통.
//   머리: ASCII 숫자 4자리 = 몸통 길이 (예: "0043"). 1 ~ 1000만 허용한다.
//         숫자가 아니거나 0이거나 1000을 넘으면 그 뒤로는 경계를 알 수 없으므로 치명적 오류로 보고
//         스트림 처리를 멈춘다 (그 뒤에 오는 바이트는 모두 버린다).
//   몸통: 고정 폭 ASCII 필드. 숫자 필드는 앞을 0으로 채운다.
//     공통   seq(8) poss_dup(1, 'Y'/'N') type(1)
//     'N' 신규 주문: + 주문ID(10) 종목(6, 숫자) 매매(1, 'B'/'S') 가격(9) 수량(7)   몸통 43바이트
//     'C' 취소     : + 주문ID(10)                                                   몸통 20바이트
//     'F' 체결     : + 주문ID(10) 가격(9) 수량(7)                                   몸통 36바이트
//   예: "0020" "00000017" "N" "C" "0000123456"  ->  "002000000017NC0000123456"
//
// ---------------------------------------------------------------- 규칙 (모든 버전이 같다)
// 1) 잘라내기: 받은 조각을 이어 붙이고, 완성된 메시지를 모두 꺼낸 뒤, 덜 온 꼬리는 다음 조각을 기다린다.
// 2) 몸통 검사: 숫자 필드는 모두 숫자여야 하고, poss_dup은 Y/N, 매매는 B/S, 종류는 N/C/F,
//    몸통 길이는 종류에 맞아야 한다. 하나라도 어기면 bad로 세고 버린다 (순번도 건드리지 않는다).
// 3) 순번 검사 (몸통이 정상일 때만): 기대 순번은 1부터 시작한다.
//    got == expected -> ok, expected + 1
//    got >  expected -> gap으로 세고 메시지는 받아들인다. expected = got + 1
//                       (재전송 요청은 다른 곳에서 처리한다고 가정한다)
//    got <  expected -> poss_dup == 'Y'이면 duplicate, 아니면 too_low. 둘 다 버린다.
// 4) 받아들인 메시지(ok, gap)의 필드를 해시에 더한다. 모든 버전이 같은 건수와 해시를 내야 한다.
#pragma once

#include <cstdint>
#include <string_view>

#include "../common.hpp"

namespace gw {

constexpr std::size_t kHeader = 4;
constexpr std::size_t kMaxBody = 1000;
constexpr std::size_t kBodyNew = 43;
constexpr std::size_t kBodyCancel = 20;
constexpr std::size_t kBodyFill = 36;

// 몸통에서 읽은 값
struct Fields {
    std::uint64_t seq = 0;
    char type = ' ';
    std::uint64_t id = 0;
    std::uint64_t symbol = 0;
    char side = ' ';
    std::uint64_t price = 0;
    std::uint64_t qty = 0;
};

// 받아들인 메시지 하나를 해시에 넣을 수로 접는다
inline std::uint64_t fold(const Fields& f) {
    std::uint64_t x = f.seq;
    x = x * 1000003u + static_cast<unsigned char>(f.type);
    x = x * 1000003u + f.id;
    x = x * 1000003u + f.symbol;
    x = x * 1000003u + static_cast<unsigned char>(f.side);
    x = x * 1000003u + f.price;
    x = x * 1000003u + f.qty;
    return bench::mix64(x);
}

// 한 번 처리한 결과. 모든 버전이 이 값 전체가 같아야 한다.
struct Result {
    long long messages = 0;  // 잘라낸 메시지 수 (bad, duplicate 포함)
    long long ok = 0;
    long long gap = 0;
    long long duplicate = 0;
    long long too_low = 0;
    long long bad = 0;
    std::uint64_t hash = 0;
    std::uint64_t next_expected = 1;
    bool fatal = false;
    std::size_t tail = 0;  // 끝에 남은 덜 온 바이트 수 (치명적 오류면 0으로 둔다)
    bool operator==(const Result&) const = default;
};

// 순번 검사와 집계. 모든 버전이 이것을 그대로 쓴다.
struct SeqTracker {
    Result r;

    void bad() { ++r.bad; }

    void accept(const Fields& f, char poss_dup) {
        if (f.seq == r.next_expected) {
            ++r.ok;
            ++r.next_expected;
        } else if (f.seq > r.next_expected) {
            ++r.gap;
            r.next_expected = f.seq + 1;
        } else {
            if (poss_dup == 'Y')
                ++r.duplicate;
            else
                ++r.too_low;
            return;
        }
        r.hash += fold(f);
    }
};

// 머리 4바이트의 값이 허용 범위인지
inline bool header_ok(std::uint64_t len) { return len >= 1 && len <= kMaxBody; }

// 몸통 해석 (g1 ~ g4가 함께 쓴다). 숫자를 읽는 방법만 Reader로 바꿔 끼운다.
//   Reader::read<W>(p, out): p부터 W글자가 모두 숫자이면 값을 out에 넣고 true, 아니면 false.
// 성공하면 f와 poss_dup을 채우고 true를 돌려준다.
template <class Reader>
inline bool parse_body(std::string_view b, Fields& f, char& poss_dup) {
    if (b.size() < 10) return false;
    const char* p = b.data();
    if (!Reader::template read<8>(p, f.seq)) return false;
    poss_dup = p[8];
    if (poss_dup != 'Y' && poss_dup != 'N') return false;
    f.type = p[9];
    switch (f.type) {
        case 'N':
            if (b.size() != kBodyNew) return false;
            f.side = p[26];
            if (f.side != 'B' && f.side != 'S') return false;
            return Reader::template read<10>(p + 10, f.id) && Reader::template read<6>(p + 20, f.symbol) &&
                   Reader::template read<9>(p + 27, f.price) && Reader::template read<7>(p + 36, f.qty);
        case 'C':
            if (b.size() != kBodyCancel) return false;
            return Reader::template read<10>(p + 10, f.id);
        case 'F':
            if (b.size() != kBodyFill) return false;
            return Reader::template read<10>(p + 10, f.id) && Reader::template read<9>(p + 20, f.price) &&
                   Reader::template read<7>(p + 29, f.qty);
        default:
            return false;
    }
}

}  // namespace gw
