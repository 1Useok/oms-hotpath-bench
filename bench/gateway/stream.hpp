// 수신 스트림 만들기 (고정 시드). 바이트 열과 함께 "정답 결과"를 계산해 둔다.
// 정답은 수신 코드와 따로, 만드는 쪽이 알고 있는 사실(넣은 메시지와 넣은 오류)만으로 센다.
//
// 섞는 것 (메시지 하나를 보낼 때마다 확률로 고른다)
//   종류: 신규 45% / 취소 25% / 체결 30%
//   bad       약 0.5%  : 정상 메시지를 하나 망가뜨려 먼저 보내고, 같은 순번의 정상 메시지를 바로 뒤에 보낸다
//                       (망가진 메시지는 순번을 소비하지 않으므로 gap이 생기지 않는다)
//   gap       약 0.02% : 순번을 1~3개 건너뛴다
//   duplicate 약 0.05% : 최근에 보낸 메시지를 poss_dup='Y'로 다시 보낸다
//   too_low   약 0.005%: 최근에 보낸 메시지를 poss_dup='N'으로 다시 보낸다 (규칙 확인용으로 아주 조금)
#pragma once

#include <cstdio>
#include <string>
#include <vector>

#include "wire.hpp"

namespace gw {

struct Stream {
    std::string bytes;
    Result expected;
    long long count_new = 0, count_cancel = 0, count_fill = 0;  // 정상으로 보낸 종류별 수 (재전송 포함)
};

// 필드를 전문으로 쓴다
inline void encode(std::string& out, const Fields& f, char poss_dup) {
    char buf[64];
    int n = 0;
    if (f.type == 'N')
        n = std::snprintf(buf, sizeof(buf), "%04zu%08llu%cN%010llu%06llu%c%09llu%07llu", kBodyNew,
                          static_cast<unsigned long long>(f.seq), poss_dup, static_cast<unsigned long long>(f.id),
                          static_cast<unsigned long long>(f.symbol), f.side, static_cast<unsigned long long>(f.price),
                          static_cast<unsigned long long>(f.qty));
    else if (f.type == 'C')
        n = std::snprintf(buf, sizeof(buf), "%04zu%08llu%cC%010llu", kBodyCancel,
                          static_cast<unsigned long long>(f.seq), poss_dup, static_cast<unsigned long long>(f.id));
    else
        n = std::snprintf(buf, sizeof(buf), "%04zu%08llu%cF%010llu%09llu%07llu", kBodyFill,
                          static_cast<unsigned long long>(f.seq), poss_dup, static_cast<unsigned long long>(f.id),
                          static_cast<unsigned long long>(f.price), static_cast<unsigned long long>(f.qty));
    out.append(buf, static_cast<std::size_t>(n));
}

inline Fields random_fields(bench::Rng& rng, std::uint64_t seq) {
    Fields f;
    f.seq = seq;
    double r = rng.uniform();
    f.type = r < 0.45 ? 'N' : (r < 0.70 ? 'C' : 'F');
    f.id = 1 + rng.below(9'999'999'999ull);
    if (f.type == 'N') {
        f.symbol = rng.below(1'000'000);
        f.side = rng.chance(0.5) ? 'B' : 'S';
    }
    if (f.type != 'C') {
        f.price = 1000 + rng.below(500'000);
        f.qty = 1 + rng.below(1000);
    }
    return f;
}

// 정상 메시지 하나(머리 포함)를 망가뜨린다. 머리는 그대로 두므로 경계는 유지된다.
inline void corrupt(std::string& m, bench::Rng& rng) {
    static const char kNonDigit[] = " +-.:/A";
    char type = m[kHeader + 9];
    std::size_t body = m.size() - kHeader;
    auto set_length = [&](std::size_t len) {
        char head[8];
        std::snprintf(head, sizeof(head), "%04zu", len);
        m.replace(0, kHeader, head, kHeader);
    };
    switch (rng.below(6)) {
        case 0: {  // 숫자 필드의 한 글자를 숫자가 아닌 글자로 (seq 포함)
            std::vector<std::size_t> digits;
            for (std::size_t i = 0; i < 8; ++i) digits.push_back(i);
            for (std::size_t i = 10; i < body; ++i)
                if (!(type == 'N' && i == 26)) digits.push_back(i);
            m[kHeader + digits[rng.below(digits.size())]] = kNonDigit[rng.below(sizeof(kNonDigit) - 1)];
            break;
        }
        case 1:  // 매매 구분 (신규가 아니면 종류를 모르는 글자로)
            if (type == 'N')
                m[kHeader + 26] = 'X';
            else
                m[kHeader + 9] = 'Q';
            break;
        case 2:  // 모르는 종류
            m[kHeader + 9] = 'Z';
            break;
        case 3:  // 다른 종류로 바꿔서 길이가 맞지 않게
            m[kHeader + 9] = type == 'N' ? 'F' : 'N';
            break;
        case 4:  // poss_dup이 Y/N이 아님
            m[kHeader + 8] = 'Q';
            break;
        default:  // 몸통을 줄인다: 한 바이트 모자라게, 또는 공통 필드(10바이트)보다 짧게
            if (rng.chance(0.5)) {
                m.pop_back();
                set_length(body - 1);
            } else {
                m.resize(kHeader + 5);
                set_length(5);
            }
            break;
    }
}

inline Stream make_stream(long long target_messages, std::uint64_t seed) {
    const double kBad = 0.005, kGap = 0.0002, kDup = 0.0005, kTooLow = 0.00005;
    bench::Rng rng(seed);
    Stream s;
    s.bytes.reserve(static_cast<std::size_t>(target_messages) * 40);
    Result& e = s.expected;
    std::vector<Fields> recent;  // 최근에 보낸 정상 메시지 (재전송용)
    std::size_t recent_pos = 0;
    std::uint64_t next_seq = 1;
    std::string one;
    auto count_type = [&](char t) {
        if (t == 'N') ++s.count_new;
        if (t == 'C') ++s.count_cancel;
        if (t == 'F') ++s.count_fill;
    };

    while (e.messages < target_messages) {
        if (!recent.empty() && rng.chance(kDup + kTooLow)) {
            bool dup = rng.uniform() < kDup / (kDup + kTooLow);
            const Fields& old = recent[rng.below(recent.size())];
            encode(s.bytes, old, dup ? 'Y' : 'N');
            count_type(old.type);
            ++e.messages;
            if (dup)
                ++e.duplicate;
            else
                ++e.too_low;
            continue;
        }
        bool gap = rng.chance(kGap);
        if (gap) next_seq += 1 + rng.below(3);
        Fields f = random_fields(rng, next_seq);
        if (rng.chance(kBad)) {
            one.clear();
            encode(one, f, 'N');
            corrupt(one, rng);
            s.bytes += one;
            ++e.messages;
            ++e.bad;
        }
        encode(s.bytes, f, 'N');
        count_type(f.type);
        ++e.messages;
        if (gap)
            ++e.gap;
        else
            ++e.ok;
        e.hash += fold(f);
        ++next_seq;
        if (recent.size() < 64)
            recent.push_back(f);
        else
            recent[recent_pos++ % 64] = f;
    }
    e.next_expected = next_seq;
    return s;
}

// 조각 크기 목록. size > 0이면 고정 크기, 0이면 1 ~ max_random 사이 무작위 (고정 시드).
inline std::vector<std::uint32_t> make_chunks(std::size_t total, std::size_t size, std::size_t max_random = 0,
                                              std::uint64_t seed = 0) {
    std::vector<std::uint32_t> chunks;
    bench::Rng rng(seed);
    std::size_t done = 0;
    while (done < total) {
        std::size_t len = size > 0 ? size : 1 + rng.below(max_random);
        if (len > total - done) len = total - done;
        chunks.push_back(static_cast<std::uint32_t>(len));
        done += len;
    }
    return chunks;
}

}  // namespace gw
