// v1 = v0 + 파싱만 교체.
//   바뀐 것: istringstream 대신 split() + from_chars (parse.hpp)
//   그대로 : 종목은 여전히 std::string 키, 주문은 unordered_map, 결과는 std::string
#pragma once

#include <string>
#include <unordered_map>

#include "parse.hpp"
#include "rules.hpp"

namespace oms {

class OmsV1 {
public:
    static constexpr const char* kName = "v1_from_chars";

    void on_line(const std::string& line) {
        std::string result = handle(line);
        counts_[result]++;
    }

    Summary summary() const {
        Summary s;
        for (const auto& [name, count] : counts_) s.counts[name] = count;
        for (const auto& [symbol, state] : states_) s.state_hash += hash_symbol(std::stoll(symbol), state);
        for (const auto& [id, o] : orders_)
            s.state_hash += hash_order(id, std::stoll(o.symbol), o.side, o.price, o.qty, o.status);
        s.symbols = states_.size();
        s.orders = orders_.size();
        return s;
    }

private:
    struct Order {
        long long id = 0;
        std::string symbol;
        char side = ' ';
        long long price = 0;
        long long qty = 0;
        Status status = Status::None;
    };

    std::string handle(const std::string& line) {
        std::string_view tok[kMaxTokens];
        int n = split(line, tok);
        if (n == 0) return "BAD";
        if (tok[0] == "T") return on_tick(tok, n);
        if (tok[0] == "N") return on_new(tok, n);
        if (tok[0] == "A") return on_ack(tok, n);
        if (tok[0] == "C") return on_cancel(tok, n);
        return "BAD";
    }

    // T <종목> <가격>
    std::string on_tick(const std::string_view* tok, int n) {
        long long price = 0;
        if (n != 3 || !parse_int(tok[2], price)) return "BAD";
        if (!is_symbol(tok[1])) return "BAD";
        if (price <= 0) return "BAD";
        if (price > MAX_PRICE) return "BAD";
        SymbolState& s = states_[std::string(tok[1])];  // 키가 std::string이라 문자열을 하나 만든다
        return check_price(s, price);
    }

    std::string check_price(SymbolState& s, long long price) {
        s.ticks++;
        if (s.last == 0 || !is_far(price, s.last)) {
            s.last = price;
            s.candidate = 0;
            s.spike_count = 0;
            return "OK";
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
            return "SHIFT";
        }
        return "SPIKE";
    }

    // N <주문ID> <종목> <B|S> <가격> <수량>
    std::string on_new(const std::string_view* tok, int n) {
        Order o;
        if (n != 6 || !parse_int(tok[1], o.id) || tok[3].size() != 1 || !parse_int(tok[4], o.price) ||
            !parse_int(tok[5], o.qty))
            return "BAD";
        if (!is_symbol(tok[2])) return "BAD";
        o.symbol = std::string(tok[2]);
        o.side = tok[3][0];
        std::string reason = check_order(o);
        if (!reason.empty()) return reason;
        o.status = Status::New;
        orders_[o.id] = o;
        return "ACCEPT";
    }

    std::string check_order(const Order& o) const {
        if (o.id < 1 || o.id > MAX_ORDER_ID) return "BAD_ID";
        if (orders_.contains(o.id)) return "DUP_ID";
        if (o.side != 'B' && o.side != 'S') return "BAD_SIDE";
        if (o.qty <= 0) return "BAD_QTY";
        if (o.qty > MAX_QTY) return "QTY_LIMIT";
        if (o.price <= 0) return "BAD_PRICE";
        if (o.price > MAX_PRICE) return "BAD_PRICE";
        if (o.qty * o.price > MAX_NOTIONAL) return "NOTIONAL_LIMIT";
        if (!states_.contains(o.symbol)) return "NO_MARKET_DATA";
        if (is_far(o.price, states_.at(o.symbol).last)) return "PRICE_BAND";
        return "";
    }

    // A <주문ID>
    std::string on_ack(const std::string_view* tok, int n) {
        long long id = 0;
        if (n != 2 || !parse_int(tok[1], id)) return "BAD";
        if (!orders_.contains(id)) return "ACK_UNKNOWN_ID";
        Order& o = orders_[id];
        if (o.status != Status::New) return "ACK_BAD_STATE";
        o.status = Status::Live;
        return "ACKED";
    }

    // C <주문ID>
    std::string on_cancel(const std::string_view* tok, int n) {
        long long id = 0;
        if (n != 2 || !parse_int(tok[1], id)) return "BAD";
        if (!orders_.contains(id)) return "CANCEL_UNKNOWN_ID";
        Order& o = orders_[id];
        if (o.status == Status::Canceled) return "CANCEL_ALREADY_CANCELED";
        o.status = Status::Canceled;
        return "CANCELED";
    }

    std::unordered_map<std::string, SymbolState> states_;
    std::unordered_map<long long, Order> orders_;
    std::unordered_map<std::string, long long> counts_;
};

}  // namespace oms
