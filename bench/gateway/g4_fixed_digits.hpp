// g4 = g3 + 숫자 변환만 교체.
//   바뀐 것: from_chars 대신, 폭 W를 컴파일 시점에 아는 자릿수 루프로 읽는다 (머리 4자리 포함).
//            글자마다 (c - '0')을 부호 없는 수로 보고 9보다 크면 숫자가 아니다. 이 판정을 루프 안에서
//            OR로 모아 두었다가 끝에서 한 번만 분기한다. 판정 조건은 "W글자 모두 '0'~'9'"로 g0과 같다.
//   그대로 : g3의 잘라내기, 몸통 해석, 순번 검사
#pragma once

#include "g3_direct_chunk.hpp"

namespace gw {

struct FixedDigitsReader {
    template <std::size_t W>
    static bool read(const char* p, std::uint64_t& out) {
        std::uint64_t value = 0;
        unsigned not_digit = 0;
        for (std::size_t i = 0; i < W; ++i) {
            unsigned d = static_cast<unsigned>(static_cast<unsigned char>(p[i])) - '0';
            not_digit |= d > 9 ? 1u : 0u;
            value = value * 10 + d;
        }
        out = value;
        return not_digit == 0;
    }
};

using G4FixedDigits = DirectChunk<FixedDigitsReader>;
using G4FramingOnly = DirectChunk<FixedDigitsReader, false>;  // 비용 나누기 측정용

}  // namespace gw
