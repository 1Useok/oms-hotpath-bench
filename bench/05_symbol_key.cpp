// 실험 5. 종목 키: 문자열로 찾기 대 정수 번호로 찾기
//
// 시세 한 건이 올 때마다 "그 종목의 상태"를 찾아 갱신한다(급등락 필터).
// 상태를 찾는 방법만 바꿔 가며 시세 1건의 처리 시간을 잰다. 갱신 로직은 다섯 구현이 똑같다.
//
//   std_map_string       : std::map<std::string, State>. 문자열 비교를 하며 트리를 내려간다.
//   unordered_map_string : std::unordered_map<std::string, State>. 문자열 해시 -> 버킷 -> 노드 -> 문자열 비교.
//   unordered_map_char12 : 키를 고정 길이 std::array<char, 12>로. 길이가 정해져 있어 해시와 비교가
//                          정수 연산 몇 번으로 끝난다. 해시맵 구조(버킷 -> 노드)는 그대로다.
//   code_table           : 종목코드 6자리를 정수로 바꿔 표(배열)에서 번호를 얻고, vector<State>[번호]로 간다.
//                          입력은 여전히 문자열이다. "문자열을 받는 자리에서 한 번만 정수로 바꾼다"에 해당.
//   interned_id          : 시세가 처음부터 정수 번호를 들고 온다. vector<State>[번호] 한 번.
//                          앞단에서 이미 번호로 바꿔 둔 뒤의 모듈(리스크, 포지션 등)이 치르는 비용.
//
// 빌드: g++ -std=c++20 -O2 bench/05_symbol_key.cpp -o 05_symbol_key
#include <array>
#include <charconv>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>

#include "common.hpp"

struct State {
    long long last = 0;       // 마지막으로 인정한 가격
    long long candidate = 0;  // 튄 가격 후보
    int spike_count = 0;
    int ticks = 0;
};

inline bool is_far(long long price, long long base) {
    long long diff = price - base;
    if (diff < 0) diff = -diff;
    return diff * 10 > base;  // 10% 넘게 벗어났는가
}

// 급등락 필터. 0 = 정상, 1 = 튐(무시), 2 = 세 번 연속 비슷하게 튀어서 새 가격대로 인정
inline int update(State& s, long long price) {
    ++s.ticks;
    if (s.last == 0 || !is_far(price, s.last)) {
        s.last = price;
        s.candidate = 0;
        s.spike_count = 0;
        return 0;
    }
    if (s.candidate != 0 && !is_far(price, s.candidate))
        ++s.spike_count;
    else
        s.spike_count = 1;
    s.candidate = price;
    if (s.spike_count >= 3) {
        s.last = price;
        s.candidate = 0;
        s.spike_count = 0;
        return 2;
    }
    return 1;
}

// 같은 시세를 세 가지 모양으로 들고 있는다.
struct TickText {
    std::string symbol;  // "005930"
    long long price;
};  // 40바이트

using Char12 = std::array<char, 12>;  // 종목코드를 앞에서부터 채우고 남는 칸은 0
struct TickChar12 {
    Char12 symbol;
    long long price;
};  // 24바이트

struct TickId {
    std::int32_t symbol_id;
    long long price;
};  // 16바이트

// 고정 길이 키의 해시: 12바이트를 정수 두 개(8 + 4바이트)로 읽어 섞는다. 글자 수만큼 도는 루프가 없다.
struct Char12Hash {
    std::size_t operator()(const Char12& key) const {
        std::uint64_t a = 0;
        std::uint32_t b = 0;
        std::memcpy(&a, key.data(), 8);
        std::memcpy(&b, key.data() + 8, 4);
        return static_cast<std::size_t>(bench::mix64(a ^ (static_cast<std::uint64_t>(b) << 32)));
    }
};

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "05_symbol_key");
    const std::size_t kTicks = 1 << 18;  // 약 26만 건
    const int kPasses = 4;               // 한 번 실행에 같은 시세 열을 4번 처리

    std::printf("[05] symbol key   sizeof(State)=%zu  sizeof(TickText)=%zu  sizeof(TickChar12)=%zu  sizeof(TickId)=%zu\n",
                sizeof(State), sizeof(TickText), sizeof(TickChar12), sizeof(TickId));

    // 종목 4,000개까지가 현실적인 범위다(국내 상장 종목 수 규모). 10만, 100만은 상태 표가 L2, L3를
    // 넘을 때 어떻게 되는지 보려고 넣은 크기다 (파생상품 전 종목처럼 종목 수가 아주 많은 경우).
    for (int symbol_count : {10, 100, 1'000, 4'000, 100'000, 1'000'000}) {
        // 서로 다른 6자리 종목코드: 0..999999를 섞어 앞에서부터 쓴다.
        bench::Rng rng(5);
        std::vector<int> codes(1'000'000);
        for (int i = 0; i < 1'000'000; ++i) codes[i] = i;
        for (std::size_t i = codes.size(); i > 1; --i) std::swap(codes[i - 1], codes[rng.below(i)]);
        codes.resize(symbol_count);

        std::vector<std::string> names;
        std::vector<Char12> fixed_names;
        for (int code : codes) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%06d", code);
            names.push_back(buf);
            Char12 key{};
            std::memcpy(key.data(), buf, 6);
            fixed_names.push_back(key);
        }

        // 컨테이너는 종목 수마다 한 번 만들고, 매 실행 전에는 상태만 0으로 되돌린다.
        // 종목은 미리 등록해 두어 측정 구간에는 "찾기 + 갱신"만 남긴다.
        std::map<std::string, State> tree;
        std::unordered_map<std::string, State> hash;
        std::unordered_map<Char12, State, Char12Hash> fixed_hash;
        std::vector<std::int32_t> id_of_code(1'000'000, -1);  // 종목코드(정수) -> 번호
        std::vector<State> table_states(symbol_count);
        std::vector<State> id_states(symbol_count);
        for (int s = 0; s < symbol_count; ++s) {
            tree[names[s]] = State{};
            hash[names[s]] = State{};
            fixed_hash[fixed_names[s]] = State{};
            id_of_code[codes[s]] = s;
        }

        for (bool skewed : {false, true}) {
            // 같은 시세 열을 미리 만든다.
            //   uniform: 모든 종목이 같은 빈도.   skewed: 일부 종목에 시세가 몰린다 (u^3 분포).
            std::vector<long long> ref(symbol_count);
            for (long long& p : ref) p = static_cast<long long>(1000 + rng.below(500000));
            std::vector<TickText> text_ticks(kTicks);
            std::vector<TickChar12> fixed_ticks(kTicks);
            std::vector<TickId> id_ticks(kTicks);
            for (std::size_t i = 0; i < kTicks; ++i) {
                double u = rng.uniform();
                int s = static_cast<int>((skewed ? u * u * u : u) * symbol_count);
                ref[s] = std::max<long long>(100, ref[s] + static_cast<long long>(rng.below(21)) - 10);  // 작은 변화
                long long price = rng.chance(0.01) ? ref[s] * 13 / 10 : ref[s];  // 1%는 30% 튄 가격
                text_ticks[i] = TickText{names[s], price};
                fixed_ticks[i] = TickChar12{fixed_names[s], price};
                id_ticks[i] = TickId{s, price};
            }

            std::vector<bench::Variant> variants;
            variants.push_back({"std_map_string", [&] {
                                    std::uint64_t sum = 0;
                                    for (int p = 0; p < kPasses; ++p)
                                        for (const TickText& t : text_ticks) {
                                            State& s = tree[t.symbol];
                                            sum += static_cast<std::uint64_t>(update(s, t.price) + s.last);
                                        }
                                    return sum;
                                }, [&] { for (auto& entry : tree) entry.second = State{}; }});
            variants.push_back({"unordered_map_string", [&] {
                                    std::uint64_t sum = 0;
                                    for (int p = 0; p < kPasses; ++p)
                                        for (const TickText& t : text_ticks) {
                                            State& s = hash[t.symbol];
                                            sum += static_cast<std::uint64_t>(update(s, t.price) + s.last);
                                        }
                                    return sum;
                                }, [&] { for (auto& entry : hash) entry.second = State{}; }});
            variants.push_back({"unordered_map_char12", [&] {
                                    std::uint64_t sum = 0;
                                    for (int p = 0; p < kPasses; ++p)
                                        for (const TickChar12& t : fixed_ticks) {
                                            State& s = fixed_hash[t.symbol];
                                            sum += static_cast<std::uint64_t>(update(s, t.price) + s.last);
                                        }
                                    return sum;
                                }, [&] { for (auto& entry : fixed_hash) entry.second = State{}; }});
            variants.push_back({"code_table", [&] {
                                    std::uint64_t sum = 0;
                                    for (int p = 0; p < kPasses; ++p)
                                        for (const TickText& t : text_ticks) {
                                            int code = 0;
                                            std::from_chars(t.symbol.data(), t.symbol.data() + t.symbol.size(), code);
                                            State& s = table_states[id_of_code[code]];
                                            sum += static_cast<std::uint64_t>(update(s, t.price) + s.last);
                                        }
                                    return sum;
                                }, [&] { table_states.assign(symbol_count, State{}); }});
            variants.push_back({"interned_id", [&] {
                                    std::uint64_t sum = 0;
                                    for (int p = 0; p < kPasses; ++p)
                                        for (const TickId& t : id_ticks) {
                                            State& s = id_states[t.symbol_id];
                                            sum += static_cast<std::uint64_t>(update(s, t.price) + s.last);
                                        }
                                    return sum;
                                }, [&] { id_states.assign(symbol_count, State{}); }});

            bench::compare(csv, skewed ? "skewed" : "uniform", symbol_count,
                           static_cast<double>(kTicks) * kPasses, variants);
        }
    }
    return 0;
}
