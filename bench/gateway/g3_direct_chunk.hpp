// g3 = g2 + 받은 조각에서 바로 읽기.
//   바뀐 것: 모든 바이트를 버퍼에 복사하지 않는다.
//     1) 버퍼에 덜 온 메시지가 있으면, 그 메시지를 채울 만큼만 조각에서 떼어 붙이고 처리한다
//        (머리 4바이트가 다 오지 않았으면 먼저 머리만큼)
//     2) 그러면 조각의 나머지는 메시지 경계에서 시작하고 버퍼는 비어 있다. 여기서부터는
//        조각 안의 완성된 메시지를 그 자리에서 바로 처리한다
//     3) 끝에 남은 덜 온 꼬리만 버퍼에 복사한다
//   그대로 : from_chars 숫자 읽기, 몸통 해석, 순번 검사
//
// kParse = false이면 잘라내기만 하고 몸통은 보지 않는다 (비용 나누기 측정용, 결과는 다른 버전과 다르다).
#pragma once

#include <string>
#include <string_view>

#include "g2_from_chars.hpp"

namespace gw {

template <class Reader, bool kParse = true>
class DirectChunk {
public:
    void on_chunk(const char* p, std::size_t n) {
        if (fatal_) return;
        if (!buffer_.empty()) {
            // 1) 덜 온 메시지 채우기
            if (buffer_.size() < kHeader) {
                std::size_t take = std::min(kHeader - buffer_.size(), n);
                buffer_.append(p, take);
                p += take;
                n -= take;
                if (buffer_.size() < kHeader) return;
            }
            std::uint64_t len = 0;
            if (!Reader::template read<4>(buffer_.data(), len) || !header_ok(len)) {
                fatal_ = true;
                return;
            }
            std::size_t take = std::min(kHeader + len - buffer_.size(), n);
            buffer_.append(p, take);
            p += take;
            n -= take;
            if (buffer_.size() < kHeader + len) return;
            handle(std::string_view(buffer_.data() + kHeader, len));
            buffer_.clear();
        }
        // 2) 조각 안에서 바로 처리
        std::size_t pos = 0;
        while (n - pos >= kHeader) {
            std::uint64_t len = 0;
            if (!Reader::template read<4>(p + pos, len) || !header_ok(len)) {
                fatal_ = true;
                return;
            }
            if (n - pos < kHeader + len) break;
            handle(std::string_view(p + pos + kHeader, len));
            pos += kHeader + len;
        }
        // 3) 꼬리만 복사
        buffer_.assign(p + pos, n - pos);
    }

    long long messages() const { return seq_.r.messages; }

    Result result() const {
        Result r = seq_.r;
        r.fatal = fatal_;
        r.tail = fatal_ ? 0 : buffer_.size();
        return r;
    }

private:
    void handle(std::string_view body) {
        ++seq_.r.messages;
        if constexpr (!kParse) {
            seq_.r.hash += body.size() + static_cast<unsigned char>(body[body.size() - 1]);
            return;
        }
        Fields f;
        char poss_dup = ' ';
        if (!parse_body<Reader>(body, f, poss_dup)) {
            seq_.bad();
            return;
        }
        seq_.accept(f, poss_dup);
    }

    std::string buffer_;
    SeqTracker seq_;
    bool fatal_ = false;
};

using G3DirectChunk = DirectChunk<FromCharsReader>;

}  // namespace gw
