// g0x: 사다리 밖의 비교 대상. g0과 같고, 앞부분을 지우는 시점만 다르다.
//   g0 : 조각 하나에서 메시지를 모두 꺼낸 뒤 buffer.erase(0, pos) 한 번
//   g0x: 메시지를 하나 꺼낼 때마다 buffer.erase(0, 4 + len)
// erase(0, k)는 뒤에 남은 바이트를 모두 앞으로 당긴다. 조각이 클수록 남은 바이트가 많고
// 조각 하나에 메시지도 많으므로, 조각 크기에 따라 비용이 어떻게 변하는지를 본다.
#pragma once

#include <charconv>
#include <string>
#include <vector>

#include "g0_naive.hpp"

namespace gw {

class G0xEraseEach {
public:
    void on_chunk(const char* data, std::size_t n) {
        if (fatal_) return;
        buffer_.append(data, n);
        out_.clear();
        while (buffer_.size() >= kHeader) {
            unsigned len = 0;
            auto [ptr, ec] = std::from_chars(buffer_.data(), buffer_.data() + kHeader, len);
            if (ec != std::errc{} || ptr != buffer_.data() + kHeader || !header_ok(len)) {
                fatal_ = true;
                break;
            }
            if (buffer_.size() < kHeader + len) break;
            out_.push_back(buffer_.substr(kHeader, len));
            buffer_.erase(0, kHeader + len);
        }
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
