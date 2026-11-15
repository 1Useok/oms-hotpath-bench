// v0: 기준선. 표준 라이브러리의 기본 선택을 그대로 쓴 구현 (손으로 짠 OMS와 같은 구조).
//   - 한 줄마다 std::istringstream을 만들어 >> 로 읽는다
//   - 종목은 std::string, 종목 상태는 unordered_map<std::string, ...>
//   - 주문은 unordered_map<long long, Order>, Order 안에 std::string 종목
//   - 처리 결과를 std::string으로 돌려주고, 결과별 건수도 문자열 키로 센다
#pragma once

#include <sstream>
#include <string>
#include <unordered_map>

#include "rules.hpp"

namespace oms {

class OmsV0 {
public:
    static constexpr const char* kName = "v0_naive";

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
        char side = ' ';  // 'B' 매수, 'S' 매도
        long long price = 0;
        long long qty = 0;
        Status status = Status::None;
    };

    // 줄에 아직 읽지 않은 내용이 남아 있으면 true
    static bool has_extra(std::istringstream& ss) {
        std::string extra;
        if (ss >> extra) return true;
        return false;
    }

    static bool is_symbol(const std::string& s) {
        if (s.size() != 6) return false;
        for (char c : s)
            if (c < '0' || c > '9') return false;
        return true;
    }

    std::string handle(const std::string& line) {
        std::istringstream ss(line);
        std::string type;
        ss >> type;
        if (type == "T") return on_tick(ss);
        if (type == "N") return on_new(ss);
        if (type == "A") return on_ack(ss);
        if (type == "C") return on_cancel(ss);
        return "BAD";
    }

    // T <종목> <가격>
    std::string on_tick(std::istringstream& ss) {
        std::string symbol;
        long long price = 0;
        if (!(ss >> symbol >> price)) return "BAD";
        if (has_extra(ss)) return "BAD";
        if (!is_symbol(symbol)) return "BAD";
        if (price <= 0) return "BAD";
        if (price > MAX_PRICE) return "BAD";
        SymbolState& s = states_[symbol];
        return check_price(s, price);
    }

    // 종목 상태를 갱신하고 결과를 돌려준다: "OK" / "SPIKE" / "SHIFT"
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
        if (s.spike_count >= 3) {  // 비슷한 가격이 세 번 연속이면 새 가격대로 인정
            s.last = price;
            s.candidate = 0;
            s.spike_count = 0;
            return "SHIFT";
        }
        return "SPIKE";
    }

    // N <주문ID> <종목> <B|S> <가격> <수량>
    std::string on_new(std::istringstream& ss) {
        Order o;
        if (!(ss >> o.id >> o.symbol >> o.side >> o.price >> o.qty) || has_extra(ss)) return "BAD";
        if (!is_symbol(o.symbol)) return "BAD";
        std::string reason = check_order(o);
        if (!reason.empty()) return reason;
        o.status = Status::New;
        orders_[o.id] = o;
        return "ACCEPT";
    }

    // 주문 검사: 통과면 "", 거부면 거부 이유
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

    // A <주문ID> : 거래소가 주문을 확인했다 (New -> Live)
    std::string on_ack(std::istringstream& ss) {
        long long id = 0;
        if (!(ss >> id) || has_extra(ss)) return "BAD";
        if (!orders_.contains(id)) return "ACK_UNKNOWN_ID";
        Order& o = orders_[id];
        if (o.status != Status::New) return "ACK_BAD_STATE";
        o.status = Status::Live;
        return "ACKED";
    }

    // C <주문ID> : 취소 (New 또는 Live -> Canceled)
    std::string on_cancel(std::istringstream& ss) {
        long long id = 0;
        if (!(ss >> id) || has_extra(ss)) return "BAD";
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
