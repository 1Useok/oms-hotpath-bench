// g1 = g0 + 잘라내기만 교체.
//   바뀐 것: 메시지를 std::string으로 복사해 벡터에 담지 않고, 버퍼 안을 가리키는 std::string_view로
//            넘겨 바로 처리한다 (메시지마다 하던 힙 할당이 없어진다)
//   그대로 : std::string 버퍼 + append, 루프 뒤 erase 한 번, 머리는 from_chars,
//            필드마다 std::string을 만들어 숫자 확인 후 std::stoll
#pragma once

#include <charconv>
#include <string>
#include <string_view>

#include "g0_naive.hpp"
#include "wire.hpp"

namespace gw {

// 필드마다 std::string을 만들어 숫자인지 확인하고 stoll (g0과 같은 방식, 입력만 view)
struct StollReader {
    template <std::size_t W>
    static bool read(const char* p, std::uint64_t& out) {
        std::string text(p, W);
        if (!all_digits(text)) return false;
        out = static_cast<std::uint64_t>(std::stoll(text));
        return true;
    }
};

// 버퍼 + view 잘라내기. 필드를 읽는 방법은 Reader로 받는다 (g1, g2가 같이 쓴다).
template <class Reader>
class ViewFraming {
public:
    void on_chunk(const char* data, std::size_t n) {
        if (fatal_) return;
        buffer_.append(data, n);
        std::size_t pos = 0;
        while (buffer_.size() - pos >= kHeader) {
            unsigned len = 0;
            auto [ptr, ec] = std::from_chars(buffer_.data() + pos, buffer_.data() + pos + kHeader, len);
            if (ec != std::errc{} || ptr != buffer_.data() + pos + kHeader || !header_ok(len)) {
                fatal_ = true;
                break;
            }
            if (buffer_.size() - pos < kHeader + len) break;
            handle(std::string_view(buffer_.data() + pos + kHeader, len));
            pos += kHeader + len;
        }
        buffer_.erase(0, pos);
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

using G1View = ViewFraming<StollReader>;

}  // namespace gw
