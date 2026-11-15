// g0: 기준선. 표준 라이브러리로 가장 흔히 쓰는 형태.
//   - 수신 버퍼는 std::string, 받은 조각을 append
//   - 머리는 from_chars로 읽고, 완성된 메시지를 substr로 잘라 std::vector<std::string>에 담는다
//   - 꺼낸 만큼 루프가 끝난 뒤 한 번에 buffer.erase(0, pos)
//   - 메시지마다 필드를 substr로 잘라 숫자인지 확인한 뒤 std::stoll, 그다음 순번 검사
//
// 기준선에 유리한 조건 (일부러 나쁘게 만들지 않았다)
//   - erase는 용량을 줄이지 않으므로, 처음 몇 조각 뒤에는 버퍼가 다시 커지지 않는다
//   - out 벡터는 멤버로 두고 조각마다 clear만 한다 (벡터 자체의 용량은 재사용된다)
//   - libstdc++의 std::string은 32바이트이고 15글자까지는 힙을 쓰지 않는다 (SSO).
//     필드는 가장 긴 것이 10글자이므로 필드마다 만드는 문자열은 힙 할당이 없다.
//     반대로 메시지 몸통은 20 ~ 43바이트라 15를 넘으므로, 메시지마다 substr 한 번은 힙 할당이 된다.
#pragma once

#include <charconv>
#include <string>
#include <vector>

#include "wire.hpp"

namespace gw {

inline bool all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// substr로 필드를 잘라 숫자인지 확인하고 stoll. (숫자 확인을 먼저 하므로 stoll은 예외를 던지지 않는다)
inline bool g0_number(const std::string& msg, std::size_t pos, std::size_t width, std::uint64_t& out) {
    std::string text = msg.substr(pos, width);
    if (!all_digits(text)) return false;
    out = static_cast<std::uint64_t>(std::stoll(text));
    return true;
}

inline bool g0_parse(const std::string& msg, Fields& f, char& poss_dup) {
    if (msg.size() < 10) return false;
    if (!g0_number(msg, 0, 8, f.seq)) return false;
    poss_dup = msg[8];
    if (poss_dup != 'Y' && poss_dup != 'N') return false;
    f.type = msg[9];
    if (f.type == 'N') {
        if (msg.size() != kBodyNew) return false;
        f.side = msg[26];
        if (f.side != 'B' && f.side != 'S') return false;
        return g0_number(msg, 10, 10, f.id) && g0_number(msg, 20, 6, f.symbol) && g0_number(msg, 27, 9, f.price) &&
               g0_number(msg, 36, 7, f.qty);
    }
    if (f.type == 'C') {
        if (msg.size() != kBodyCancel) return false;
        return g0_number(msg, 10, 10, f.id);
    }
    if (f.type == 'F') {
        if (msg.size() != kBodyFill) return false;
        return g0_number(msg, 10, 10, f.id) && g0_number(msg, 20, 9, f.price) && g0_number(msg, 29, 7, f.qty);
    }
    return false;
}

class G0Naive {
public:
    void on_chunk(const char* data, std::size_t n) {
        if (fatal_) return;
        buffer_.append(data, n);
        out_.clear();
        std::size_t pos = 0;
        while (buffer_.size() - pos >= kHeader) {
            unsigned len = 0;
            auto [ptr, ec] = std::from_chars(buffer_.data() + pos, buffer_.data() + pos + kHeader, len);
            if (ec != std::errc{} || ptr != buffer_.data() + pos + kHeader || !header_ok(len)) {
                fatal_ = true;
                break;
            }
            if (buffer_.size() - pos < kHeader + len) break;
            out_.push_back(buffer_.substr(pos + kHeader, len));
            pos += kHeader + len;
        }
        buffer_.erase(0, pos);
        for (const std::string& msg : out_) handle(msg);
    }

    long long messages() const { return seq_.r.messages; }

    Result result() const {
        Result r = seq_.r;
        r.fatal = fatal_;
        r.tail = fatal_ ? 0 : buffer_.size();
        return r;
    }

private:
    void handle(const std::string& msg) {
        ++seq_.r.messages;
        Fields f;
        char poss_dup = ' ';
        if (!g0_parse(msg, f, poss_dup)) {
            seq_.bad();
            return;
        }
        seq_.accept(f, poss_dup);
    }

    std::string buffer_;
    std::vector<std::string> out_;
    SeqTracker seq_;
    bool fatal_ = false;
};

}  // namespace gw
