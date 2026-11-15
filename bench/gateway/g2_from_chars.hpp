// g2 = g1 + 필드 숫자 변환만 교체.
//   바뀐 것: 필드마다 std::string을 만들고 stoll하던 것을, view 위에서 바로 std::from_chars로 읽는다
//            부호 없는 정수로 읽으므로 '-', '+', 공백은 실패하고, 끝까지 읽혔는지(ptr == 끝)를 확인하면
//            "모두 숫자" 검사와 같은 조건이 된다 (필드 폭이 10 이하라 넘침도 없다)
//   그대로 : g1의 버퍼와 잘라내기
#pragma once

#include <charconv>

#include "g1_view.hpp"

namespace gw {

struct FromCharsReader {
    template <std::size_t W>
    static bool read(const char* p, std::uint64_t& out) {
        auto [ptr, ec] = std::from_chars(p, p + W, out);
        return ec == std::errc{} && ptr == p + W;
    }
};

using G2FromChars = ViewFraming<FromCharsReader>;

}  // namespace gw
