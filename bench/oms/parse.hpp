// v1 이후 버전이 쓰는 파싱 도구. istringstream 대신 줄을 직접 훑고 std::from_chars로 숫자를 읽는다.
//   - 메모리를 할당하지 않는다 (토큰은 원래 줄을 가리키는 string_view)
//   - 로케일, 서식 상태, 가상 함수 호출 같은 스트림의 일반 기능을 거치지 않는다
#pragma once

#include <charconv>
#include <string_view>

namespace oms {

const int kMaxTokens = 8;

// 줄을 공백으로 나눠 tokens에 담고 토큰 수를 돌려준다. kMaxTokens보다 많으면 kMaxTokens + 1.
inline int split(std::string_view line, std::string_view tokens[kMaxTokens]) {
    int count = 0;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && line[i] == ' ') ++i;
        if (i == line.size()) break;
        std::size_t start = i;
        while (i < line.size() && line[i] != ' ') ++i;
        if (count == kMaxTokens) return kMaxTokens + 1;
        tokens[count++] = line.substr(start, i - start);
    }
    return count;
}

// 토큰 전체가 정수일 때만 true ("12abc", "", "1.5"는 false)
inline bool parse_int(std::string_view text, long long& out) {
    const char* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(text.data(), end, out);
    return ec == std::errc() && ptr == end;
}

// 종목코드: 숫자 6자리
inline bool is_symbol(std::string_view text) {
    if (text.size() != 6) return false;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    return true;
}

// 숫자 6자리 종목코드를 정수(0..999999)로 바꾼다. 형식이 틀리면 false.
inline bool parse_symbol_code(std::string_view text, int& code) {
    if (text.size() != 6) return false;
    int value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    code = value;
    return true;
}

}  // namespace oms
