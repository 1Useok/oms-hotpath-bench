// v2 = v1 + 종목을 정수 번호로.
//   바뀐 것: 종목코드 6자리를 정수로 읽어 표(id_of_code_)에서 번호를 얻고, 상태는 vector<SymbolState>[번호].
//            Order도 std::string 종목 대신 정수 번호를 든다 (주문 하나가 32바이트 가벼워진다).
//   그대로 : 주문은 unordered_map, 결과는 std::string
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "parse.hpp"
#include "rules.hpp"

namespace oms {

class OmsV2 {
public:
    static constexpr const char* kName = "v2_symbol_id";

    OmsV2() : id_of_code_(1'000'000, -1) {
        states_.reserve(4096);
        code_of_id_.reserve(4096);
    }

    void on_line(const std::string& line) {
        std::string result = handle(line);
        counts_[result]++;
    }

    Summary summary() const {
        Summary s;
        for (const auto& [name, count] : counts_) s.counts[name] = count;
        for (std::size_t i = 0; i < states_.size(); ++i) s.state_hash += hash_symbol(code_of_id_[i], states_[i]);
        for (const auto& [id, o] : orders_)
            s.state_hash += hash_order(id, code_of_id_[o.symbol_id], o.side, o.price, o.qty, o.status);
        s.symbols = states_.size();
        s.orders = orders_.size();
        return s;
    }

private:
    struct Order {
        long long id = 0;
        int symbol_id = -1;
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

    // 처음 보는 종목이면 새 번호를 준다. 번호는 0, 1, 2, ... 로 빈틈없이 매겨져서 상태 배열이 촘촘하다.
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

    // T <종목> <가격>
    std::string on_tick(const std::string_view* tok, int n) {
        long long price = 0;
        int code = 0;
        if (n != 3 || !parse_int(tok[2], price)) return "BAD";
        if (!parse_symbol_code(tok[1], code)) return "BAD";
        if (price <= 0) return "BAD";
        if (price > MAX_PRICE) return "BAD";
        SymbolState& s = states_[intern(code)];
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
        int code = 0;
        if (n != 6 || !parse_int(tok[1], o.id) || tok[3].size() != 1 || !parse_int(tok[4], o.price) ||
            !parse_int(tok[5], o.qty))
            return "BAD";
        if (!parse_symbol_code(tok[2], code)) return "BAD";
        o.symbol_id = id_of_code_[code];  // 시세를 받은 적 없는 종목이면 -1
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
        if (o.symbol_id < 0) return "NO_MARKET_DATA";
        if (is_far(o.price, states_[o.symbol_id].last)) return "PRICE_BAND";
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

    std::vector<std::int32_t> id_of_code_;  // 종목코드(0..999999) -> 번호, 없으면 -1
    std::vector<int> code_of_id_;           // 번호 -> 종목코드 (검증용)
    std::vector<SymbolState> states_;       // 번호 -> 상태
    std::unordered_map<long long, Order> orders_;
    std::unordered_map<std::string, long long> counts_;
};

}  // namespace oms
