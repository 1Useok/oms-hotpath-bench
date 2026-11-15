// v4 = v3 + 결과를 enum으로.
//   바뀐 것: 처리 결과를 std::string 대신 enum(1바이트)으로 돌려주고, 건수는 배열 칸에서 센다.
//            메시지 하나를 처리하는 동안 std::string을 하나도 만들지 않는다.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "parse.hpp"
#include "rules.hpp"

namespace oms {

enum class Result : std::uint8_t {
    Bad, Ok, Spike, Shift,
    Accept, BadId, DupId, BadSide, BadQty, QtyLimit, BadPrice, NotionalLimit, NoMarketData, PriceBand,
    Acked, AckUnknownId, AckBadState,
    Canceled, CancelUnknownId, CancelAlreadyCanceled,
    Count  // 결과 종류의 수 (배열 크기로 쓴다)
};

// 사람이 읽을 이름. 처리 도중에는 쓰지 않고, 끝난 뒤 다른 버전과 건수를 비교할 때만 쓴다.
inline const char* const kResultNames[] = {
    "BAD", "OK", "SPIKE", "SHIFT",
    "ACCEPT", "BAD_ID", "DUP_ID", "BAD_SIDE", "BAD_QTY", "QTY_LIMIT", "BAD_PRICE", "NOTIONAL_LIMIT",
    "NO_MARKET_DATA", "PRICE_BAND",
    "ACKED", "ACK_UNKNOWN_ID", "ACK_BAD_STATE",
    "CANCELED", "CANCEL_UNKNOWN_ID", "CANCEL_ALREADY_CANCELED",
};

class OmsV4 {
public:
    static constexpr const char* kName = "v4_enum_results";

    OmsV4() : id_of_code_(1'000'000, -1), orders_(MAX_ORDER_ID + 1) {
        states_.reserve(4096);
        code_of_id_.reserve(4096);
    }

    void on_line(const std::string& line) {
        Result result = handle(line);
        counts_[static_cast<std::size_t>(result)]++;
    }

    Summary summary() const {
        Summary s;
        for (std::size_t i = 0; i < counts_.size(); ++i)
            if (counts_[i] > 0) s.counts[kResultNames[i]] = counts_[i];
        for (std::size_t i = 0; i < states_.size(); ++i) s.state_hash += hash_symbol(code_of_id_[i], states_[i]);
        for (std::size_t id = 0; id < orders_.size(); ++id) {
            const Order& o = orders_[id];
            if (o.status == Status::None) continue;
            s.state_hash += hash_order(static_cast<long long>(id), code_of_id_[o.symbol_id], o.side, o.price, o.qty,
                                       o.status);
            ++s.orders;
        }
        s.symbols = states_.size();
        return s;
    }

private:
    struct Order {
        long long price = 0;
        int qty = 0;
        int symbol_id = -1;
        char side = ' ';
        Status status = Status::None;
    };  // 24바이트

    Result handle(std::string_view line) {
        std::string_view tok[kMaxTokens];
        int n = split(line, tok);
        if (n == 0 || tok[0].size() != 1) return Result::Bad;
        switch (tok[0][0]) {
            case 'T': return on_tick(tok, n);
            case 'N': return on_new(tok, n);
            case 'A': return on_ack(tok, n);
            case 'C': return on_cancel(tok, n);
            default:  return Result::Bad;
        }
    }

    int intern(int code) {
        int id = id_of_code_[code];
        if (id < 0) {
            id = static_cast<int>(states_.size());
            id_of_code_[code] = id;
            states_.emplace_back();
            code_of_id_.push_back(code);
        }
        return id;
    }

    Order* find_order(long long id) {
        if (id < 1 || id > MAX_ORDER_ID) return nullptr;
        Order& o = orders_[static_cast<std::size_t>(id)];
        return o.status == Status::None ? nullptr : &o;
    }

    // T <종목> <가격>
    Result on_tick(const std::string_view* tok, int n) {
        long long price = 0;
        int code = 0;
        if (n != 3 || !parse_int(tok[2], price)) return Result::Bad;
        if (!parse_symbol_code(tok[1], code)) return Result::Bad;
        if (price <= 0) return Result::Bad;
        if (price > MAX_PRICE) return Result::Bad;
        SymbolState& s = states_[intern(code)];
        return check_price(s, price);
    }

    Result check_price(SymbolState& s, long long price) {
        s.ticks++;
        if (s.last == 0 || !is_far(price, s.last)) {
            s.last = price;
            s.candidate = 0;
            s.spike_count = 0;
            return Result::Ok;
        }
        if (s.candidate != 0 && !is_far(price, s.candidate))
            s.spike_count++;
        else
            s.spike_count = 1;
        s.candidate = price;
        if (s.spike_count >= 3) {
            s.last = price;
            s.candidate = 0;
            s.spike_count = 0;
            return Result::Shift;
        }
        return Result::Spike;
    }

    // N <주문ID> <종목> <B|S> <가격> <수량>
    Result on_new(const std::string_view* tok, int n) {
        long long id = 0, price = 0, qty = 0;
        int code = 0;
        if (n != 6 || !parse_int(tok[1], id) || tok[3].size() != 1 || !parse_int(tok[4], price) ||
            !parse_int(tok[5], qty))
            return Result::Bad;
        if (!parse_symbol_code(tok[2], code)) return Result::Bad;
        int symbol_id = id_of_code_[code];
        char side = tok[3][0];

        if (id < 1 || id > MAX_ORDER_ID) return Result::BadId;
        Order& slot = orders_[static_cast<std::size_t>(id)];
        if (slot.status != Status::None) return Result::DupId;
        if (side != 'B' && side != 'S') return Result::BadSide;
        if (qty <= 0) return Result::BadQty;
        if (qty > MAX_QTY) return Result::QtyLimit;
        if (price <= 0) return Result::BadPrice;
        if (price > MAX_PRICE) return Result::BadPrice;
        if (qty * price > MAX_NOTIONAL) return Result::NotionalLimit;
        if (symbol_id < 0) return Result::NoMarketData;
        if (is_far(price, states_[symbol_id].last)) return Result::PriceBand;

        slot = Order{price, static_cast<int>(qty), symbol_id, side, Status::New};
        return Result::Accept;
    }

    // A <주문ID>
    Result on_ack(const std::string_view* tok, int n) {
        long long id = 0;
        if (n != 2 || !parse_int(tok[1], id)) return Result::Bad;
        Order* o = find_order(id);
        if (o == nullptr) return Result::AckUnknownId;
        if (o->status != Status::New) return Result::AckBadState;
        o->status = Status::Live;
        return Result::Acked;
    }

    // C <주문ID>
    Result on_cancel(const std::string_view* tok, int n) {
        long long id = 0;
        if (n != 2 || !parse_int(tok[1], id)) return Result::Bad;
        Order* o = find_order(id);
        if (o == nullptr) return Result::CancelUnknownId;
        if (o->status == Status::Canceled) return Result::CancelAlreadyCanceled;
        o->status = Status::Canceled;
        return Result::Canceled;
    }

    std::vector<std::int32_t> id_of_code_;  // 종목코드 -> 번호
    std::vector<int> code_of_id_;           // 번호 -> 종목코드 (검증용)
    std::vector<SymbolState> states_;       // 번호 -> 상태
    std::vector<Order> orders_;             // 주문 ID -> 주문
    std::array<long long, static_cast<std::size_t>(Result::Count)> counts_{};
};

}  // namespace oms
