// 실험 6. 텍스트 파싱과 숫자 출력
//
// (a) 주문 한 줄 "N 123 005930 B 70500 10"을 읽는 네 가지 방법
//   istringstream_new   : 줄마다 std::istringstream을 새로 만든다 (표준 라이브러리로 가장 흔히 쓰는 방식)
//   istringstream_reuse : 스트림 하나를 계속 재사용한다 (clear + str)
//   sscanf              : C 방식. 서식 문자열을 실행 중에 해석한다
//   from_chars          : 줄을 직접 훑으며 std::from_chars로 숫자만 읽는다. 할당도 로케일도 없다
//
// (b) 정수를 글자로 쓰는 다섯 가지 방법, 자릿수별
//   snprintf / std::format / std::format_to / std::to_string / std::to_chars
//   이 비교는 Yong-kyu H.의 글(downstack.github.io, Apple M4 + clang/libc++)에서 아이디어를 얻었고,
//   여기서는 x86-64 + gcc/libstdc++에서 직접 쟀다.
//
// (c) 고정 폭 숫자 필드를 정수로 바꾸는 네 가지 방법 (복사 후 변환 대 제자리 변환)
// (d) 주문 메시지를 매번 통째로 만들기 대 미리 만들어 둔 틀에서 바뀌는 자리만 덮어쓰기
//
// 빌드: g++ -std=c++20 -O2 bench/06_parse_format.cpp -o 06_parse_format
#include <charconv>
#include <cstring>
#include <format>
#include <sstream>
#include <string>
#include <string_view>

#include "common.hpp"

// ---------------------------------------------------------------- (a) 파싱
// 읽은 필드를 하나의 수로 접는다. 네 방법이 같은 값을 내면 같은 필드를 읽은 것이다.
inline std::uint64_t fold(long long id, std::string_view symbol, char side, long long price, long long qty) {
    return static_cast<std::uint64_t>(id + price * 3 + qty * 7 + side + symbol[0] + symbol[5] +
                                      static_cast<long long>(symbol.size()));
}

std::uint64_t parse_istringstream_new(const std::vector<std::string>& lines) {
    std::uint64_t sum = 0;
    for (const std::string& line : lines) {
        std::istringstream ss(line);
        std::string type, symbol;
        long long id = 0, price = 0, qty = 0;
        char side = ' ';
        ss >> type >> id >> symbol >> side >> price >> qty;
        sum += fold(id, symbol, side, price, qty);
    }
    return sum;
}

std::uint64_t parse_istringstream_reuse(const std::vector<std::string>& lines) {
    std::uint64_t sum = 0;
    std::istringstream ss;
    std::string type, symbol;
    for (const std::string& line : lines) {
        ss.clear();
        ss.str(line);
        long long id = 0, price = 0, qty = 0;
        char side = ' ';
        ss >> type >> id >> symbol >> side >> price >> qty;
        sum += fold(id, symbol, side, price, qty);
    }
    return sum;
}

std::uint64_t parse_sscanf(const std::vector<std::string>& lines) {
    std::uint64_t sum = 0;
    for (const std::string& line : lines) {
        char type = ' ', side = ' ';
        char symbol[16];
        long long id = 0, price = 0, qty = 0;
        std::sscanf(line.c_str(), "%c %lld %15s %c %lld %lld", &type, &id, symbol, &side, &price, &qty);
        sum += fold(id, std::string_view(symbol, std::strlen(symbol)), side, price, qty);
    }
    return sum;
}

// 공백을 건너뛰고 다음 토큰을 돌려준다. pos는 토큰 뒤로 옮겨진다.
inline std::string_view next_token(std::string_view line, std::size_t& pos) {
    while (pos < line.size() && line[pos] == ' ') ++pos;
    std::size_t start = pos;
    while (pos < line.size() && line[pos] != ' ') ++pos;
    return line.substr(start, pos - start);
}

inline long long to_int(std::string_view token) {
    long long value = 0;
    std::from_chars(token.data(), token.data() + token.size(), value);
    return value;
}

std::uint64_t parse_from_chars(const std::vector<std::string>& lines) {
    std::uint64_t sum = 0;
    for (const std::string& line : lines) {
        std::size_t pos = 0;
        next_token(line, pos);  // 종류 "N"
        long long id = to_int(next_token(line, pos));
        std::string_view symbol = next_token(line, pos);  // 복사하지 않고 원래 줄을 가리킨다
        char side = next_token(line, pos)[0];
        long long price = to_int(next_token(line, pos));
        long long qty = to_int(next_token(line, pos));
        sum += fold(id, symbol, side, price, qty);
    }
    return sum;
}

// ---------------------------------------------------------------- (b) 정수 -> 글자
// 다섯 방법 모두 글자 수와 마지막 글자를 더해 돌려준다.
std::uint64_t format_snprintf(const std::vector<long long>& values) {
    std::uint64_t sum = 0;
    char buf[32];
    for (long long v : values) {
        int len = std::snprintf(buf, sizeof(buf), "%lld", v);
        sum += static_cast<std::uint64_t>(len + buf[len - 1]);
    }
    return sum;
}

std::uint64_t format_std_format(const std::vector<long long>& values) {
    std::uint64_t sum = 0;
    for (long long v : values) {
        std::string s = std::format("{}", v);
        sum += static_cast<std::uint64_t>(s.size() + static_cast<std::size_t>(s.back()));
    }
    return sum;
}

std::uint64_t format_std_format_to(const std::vector<long long>& values) {
    std::uint64_t sum = 0;
    char buf[32];
    for (long long v : values) {
        char* end = std::format_to(buf, "{}", v);
        sum += static_cast<std::uint64_t>((end - buf) + end[-1]);
    }
    return sum;
}

std::uint64_t format_to_string(const std::vector<long long>& values) {
    std::uint64_t sum = 0;
    for (long long v : values) {
        std::string s = std::to_string(v);
        sum += static_cast<std::uint64_t>(s.size() + static_cast<std::size_t>(s.back()));
    }
    return sum;
}

std::uint64_t format_to_chars(const std::vector<long long>& values) {
    std::uint64_t sum = 0;
    char buf[32];
    for (long long v : values) {
        char* end = std::to_chars(buf, buf + sizeof(buf), v).ptr;
        sum += static_cast<std::uint64_t>((end - buf) + end[-1]);
    }
    return sum;
}

// ---------------------------------------------------------------- (c) 고정 폭 숫자 필드 -> 정수
// 거래소 전문처럼 "정해진 자리에 정해진 폭"으로 숫자가 들어 있는 경우. 레코드 하나 = 32바이트,
// 가격은 8번째 바이트부터 9자리(앞을 0으로 채움). 네 방법 모두 그 9자리를 정수로 바꿔 더한다.
const std::size_t kRecordSize = 32;
const std::size_t kFieldOffset = 8;
const std::size_t kFieldWidth = 9;

// 잘라서 복사하고 끝에 '\0'을 붙인 뒤 atoi (C에서 흔히 쓰는 방식)
std::uint64_t field_memcpy_atoi(const std::vector<char>& records) {
    std::uint64_t sum = 0;
    char buf[kFieldWidth + 1];
    for (std::size_t pos = 0; pos < records.size(); pos += kRecordSize) {
        std::memcpy(buf, records.data() + pos + kFieldOffset, kFieldWidth);
        buf[kFieldWidth] = '\0';
        sum += static_cast<std::uint64_t>(std::atoi(buf));
    }
    return sum;
}

// 필드를 std::string으로 복사한 뒤 std::stol
std::uint64_t field_string_stol(const std::vector<char>& records) {
    std::uint64_t sum = 0;
    for (std::size_t pos = 0; pos < records.size(); pos += kRecordSize) {
        std::string text(records.data() + pos + kFieldOffset, kFieldWidth);
        sum += static_cast<std::uint64_t>(std::stol(text));
    }
    return sum;
}

// 복사하지 않고 원래 버퍼의 그 자리를 가리킨 채(string_view) from_chars
std::uint64_t field_from_chars(const std::vector<char>& records) {
    std::uint64_t sum = 0;
    for (std::size_t pos = 0; pos < records.size(); pos += kRecordSize) {
        std::string_view text(records.data() + pos + kFieldOffset, kFieldWidth);
        long value = 0;
        std::from_chars(text.data(), text.data() + text.size(), value);
        sum += static_cast<std::uint64_t>(value);
    }
    return sum;
}

// 폭이 고정이므로 9번 도는 루프를 직접 쓴다 (부호·공백·오류 검사 없음: 형식이 보장될 때만 쓸 수 있다)
std::uint64_t field_fixed_loop(const std::vector<char>& records) {
    std::uint64_t sum = 0;
    for (std::size_t pos = 0; pos < records.size(); pos += kRecordSize) {
        const char* p = records.data() + pos + kFieldOffset;
        long value = 0;
        for (std::size_t i = 0; i < kFieldWidth; ++i) value = value * 10 + (p[i] - '0');
        sum += static_cast<std::uint64_t>(value);
    }
    return sum;
}

// ---------------------------------------------------------------- (d) 주문 메시지 만들기
// 보낼 메시지: "N 0000123456 005930 B 000070500 000010\n" (39바이트, 숫자는 고정 폭).
// 주문마다 바뀌는 것은 주문 ID, 가격, 수량 세 필드뿐이다.
struct OrderFields {
    long long id;
    long long price;
    long long qty;
};
const std::size_t kMessageSize = 39;

// 메시지 끝 몇 글자를 접어 돌려준다 (세 방법이 같은 메시지를 만들었는지 확인용)
inline std::uint64_t fold_message(const char* m) {
    return static_cast<std::uint64_t>(m[11] + m[10] * 3 + m[29] * 5 + m[28] * 7 + m[36] * 11 + m[37]);
}

// 매번 std::string에 이어 붙여 전체를 만든다
std::uint64_t message_string_append(const std::vector<OrderFields>& orders) {
    std::uint64_t sum = 0;
    auto padded = [](long long v, std::size_t width) {
        std::string digits = std::to_string(v);
        return std::string(width - digits.size(), '0') + digits;
    };
    for (const OrderFields& o : orders) {
        std::string m = "N ";
        m += padded(o.id, 10);
        m += " 005930 B ";
        m += padded(o.price, 9);
        m += " ";
        m += padded(o.qty, 6);
        m += "\n";
        sum += fold_message(m.data());
    }
    return sum;
}

// 매번 snprintf로 전체를 만든다
std::uint64_t message_snprintf(const std::vector<OrderFields>& orders) {
    std::uint64_t sum = 0;
    char m[64];
    for (const OrderFields& o : orders) {
        std::snprintf(m, sizeof(m), "N %010lld 005930 B %09lld %06lld\n", o.id, o.price, o.qty);
        sum += fold_message(m);
    }
    return sum;
}

// 숫자를 정해진 폭의 자리에 뒤에서부터 써 넣는다 (앞자리는 0으로 채워진다)
inline void write_digits(char* field, std::size_t width, long long v) {
    for (std::size_t i = width; i > 0; --i) {
        field[i - 1] = static_cast<char>('0' + v % 10);
        v /= 10;
    }
}

// 바뀌지 않는 부분은 한 번만 만들어 두고, 주문마다 세 필드의 자리만 덮어쓴다
std::uint64_t message_patch_template(const std::vector<OrderFields>& orders) {
    std::uint64_t sum = 0;
    char m[kMessageSize + 1] = "N 0000000000 005930 B 000000000 000000\n";
    for (const OrderFields& o : orders) {
        write_digits(m + 2, 10, o.id);
        write_digits(m + 22, 9, o.price);
        write_digits(m + 32, 6, o.qty);
        bench::do_not_optimize(m[0]);  // 버퍼가 "밖에서 읽힌다"고 알려 쓰기가 지워지지 않게 한다
        sum += fold_message(m);
    }
    return sum;
}

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "06_parse_format");
    std::printf("[06] parsing and formatting\n");

    // (c) 고정 폭 레코드 약 26만 개 (8 MB)
    {
        const std::size_t kRecords = 1 << 18;
        bench::Rng rng(66);
        std::vector<char> records(kRecords * kRecordSize, ' ');
        for (std::size_t r = 0; r < kRecords; ++r) {
            char field[kFieldWidth + 1];
            std::snprintf(field, sizeof(field), "%09d", static_cast<int>(1000 + rng.below(500000)));
            std::memcpy(records.data() + r * kRecordSize + kFieldOffset, field, kFieldWidth);
        }
        std::vector<bench::Variant> variants;
        variants.push_back({"string_stol", [&] { return field_string_stol(records); }, {}});
        variants.push_back({"memcpy_atoi", [&] { return field_memcpy_atoi(records); }, {}});
        variants.push_back({"from_chars", [&] { return field_from_chars(records); }, {}});
        variants.push_back({"fixed_loop", [&] { return field_fixed_loop(records); }, {}});
        bench::compare(csv, "fixed_field_to_int", static_cast<long long>(kRecords), static_cast<double>(kRecords),
                       variants);
    }

    // (d) 주문 메시지 약 26만 개
    {
        const std::size_t kOrders = 1 << 18;
        bench::Rng rng(67);
        std::vector<OrderFields> orders(kOrders);
        for (OrderFields& o : orders)
            o = {static_cast<long long>(1 + rng.below(2'000'000)), static_cast<long long>(1000 + rng.below(500000)),
                 static_cast<long long>(1 + rng.below(1000))};
        std::vector<bench::Variant> variants;
        variants.push_back({"string_append", [&] { return message_string_append(orders); }, {}});
        variants.push_back({"snprintf_whole", [&] { return message_snprintf(orders); }, {}});
        variants.push_back({"patch_template", [&] { return message_patch_template(orders); }, {}});
        bench::compare(csv, "build_order_message", static_cast<long long>(kOrders), static_cast<double>(kOrders),
                       variants);
    }

    // (a) 주문 줄 약 26만 개
    {
        const std::size_t kLines = 1 << 18;
        bench::Rng rng(6);
        std::vector<std::string> lines;
        lines.reserve(kLines);
        for (std::size_t i = 0; i < kLines; ++i) {
            char code[8];
            std::snprintf(code, sizeof(code), "%06d", static_cast<int>(rng.below(1'000'000)));
            lines.push_back("N " + std::to_string(1 + rng.below(2'000'000)) + " " + code + " " +
                            (rng.chance(0.5) ? "B" : "S") + " " + std::to_string(1000 + rng.below(500000)) + " " +
                            std::to_string(1 + rng.below(1000)));
        }
        std::vector<bench::Variant> variants;
        variants.push_back({"istringstream_new", [&] { return parse_istringstream_new(lines); }, {}});
        variants.push_back({"istringstream_reuse", [&] { return parse_istringstream_reuse(lines); }, {}});
        variants.push_back({"sscanf", [&] { return parse_sscanf(lines); }, {}});
        variants.push_back({"from_chars", [&] { return parse_from_chars(lines); }, {}});
        bench::compare(csv, "parse_order_line", static_cast<long long>(kLines), static_cast<double>(kLines), variants);
    }

    // (b) 자릿수별 정수 65,536개를 8번씩
    for (int digits : {1, 5, 10, 19}) {
        const std::size_t kValues = 1 << 16;
        const int kPasses = 8;
        bench::Rng rng(60 + static_cast<std::uint64_t>(digits));
        long long low = 1;
        for (int d = 1; d < digits; ++d) low *= 10;  // 그 자릿수의 가장 작은 수
        std::vector<long long> values(kValues);
        for (long long& v : values)
            v = digits == 1 ? static_cast<long long>(rng.below(10))
                            : low + static_cast<long long>(rng.below(static_cast<std::uint64_t>(low) * 8));

        auto repeat = [&](std::uint64_t (*fn)(const std::vector<long long>&)) {
            std::uint64_t sum = 0;
            for (int p = 0; p < kPasses; ++p) {
                sum += fn(values);
                bench::do_not_optimize(sum);  // 같은 입력이라고 한 번만 계산하고 8을 곱해 버리지 않게 한다
            }
            return sum;
        };
        std::vector<bench::Variant> variants;
        variants.push_back({"snprintf", [&] { return repeat(format_snprintf); }, {}});
        variants.push_back({"std_format", [&] { return repeat(format_std_format); }, {}});
        variants.push_back({"std_format_to", [&] { return repeat(format_std_format_to); }, {}});
        variants.push_back({"std_to_string", [&] { return repeat(format_to_string); }, {}});
        variants.push_back({"std_to_chars", [&] { return repeat(format_to_chars); }, {}});
        bench::compare(csv, "format_int", digits, static_cast<double>(kValues) * kPasses, variants);
    }
    return 0;
}
