// v3 = v2 + 주문 저장소를 배열로.
//   바뀐 것: unordered_map<long long, Order> 대신 vector<Order>(MAX_ORDER_ID + 1). 주문 ID가 곧 배열 위치.
//            시작할 때 한 번에 잡으므로 처리 도중 할당도, 해시맵 재배치(rehash)도 없다.
//            Order는 24바이트 (ID는 위치가 대신하므로 저장하지 않는다).
//   그대로 : 결과는 std::string
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "parse.hpp"
#include "rules.hpp"

namespace oms {

class OmsV3 {
public:
    static constexpr const char* kName = "v3_dense_orders";

    OmsV3() : id_of_code_(1'000'000, -1), orders_(MAX_ORDER_ID + 1) {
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
        Status status = Status::None;  // None이면 그 ID의 주문이 없다
    };  // 24바이트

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

    // 그 ID의 주문이 있으면 포인터, 없으면 nullptr
    Order* find_order(long long id) {
        if (id < 1 || id > MAX_ORDER_ID) return nullptr;
        Order& o = orders_[static_cast<std::size_t>(id)];
        return o.status == Status::None ? nullptr : &o;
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
        long long id = 0, price = 0, qty = 0;
        int code = 0;
        if (n != 6 || !parse_int(tok[1], id) || tok[3].size() != 1 || !parse_int(tok[4], price) ||
            !parse_int(tok[5], qty))
            return "BAD";
        if (!parse_symbol_code(tok[2], code)) return "BAD";
        int symbol_id = id_of_code_[code];
        char side = tok[3][0];

        if (id < 1 || id > MAX_ORDER_ID) return "BAD_ID";
        Order& slot = orders_[static_cast<std::size_t>(id)];
        if (slot.status != Status::None) return "DUP_ID";
        if (side != 'B' && side != 'S') return "BAD_SIDE";
        if (qty <= 0) return "BAD_QTY";
        if (qty > MAX_QTY) return "QTY_LIMIT";
        if (price <= 0) return "BAD_PRICE";
        if (price > MAX_PRICE) return "BAD_PRICE";
        if (qty * price > MAX_NOTIONAL) return "NOTIONAL_LIMIT";
        if (symbol_id < 0) return "NO_MARKET_DATA";
        if (is_far(price, states_[symbol_id].last)) return "PRICE_BAND";

        slot = Order{price, static_cast<int>(qty), symbol_id, side, Status::New};
        return "ACCEPT";
    }

    // A <주문ID>
    std::string on_ack(const std::string_view* tok, int n) {
        long long id = 0;
        if (n != 2 || !parse_int(tok[1], id)) return "BAD";
        Order* o = find_order(id);
        if (o == nullptr) return "ACK_UNKNOWN_ID";
        if (o->status != Status::New) return "ACK_BAD_STATE";
        o->status = Status::Live;
        return "ACKED";
    }

    // C <주문ID>
    std::string on_cancel(const std::string_view* tok, int n) {
        long long id = 0;
        if (n != 2 || !parse_int(tok[1], id)) return "BAD";
        Order* o = find_order(id);
        if (o == nullptr) return "CANCEL_UNKNOWN_ID";
        if (o->status == Status::Canceled) return "CANCEL_ALREADY_CANCELED";
        o->status = Status::Canceled;
        return "CANCELED";
    }

    std::vector<std::int32_t> id_of_code_;  // 종목코드 -> 번호
    std::vector<int> code_of_id_;           // 번호 -> 종목코드 (검증용)
    std::vector<SymbolState> states_;       // 번호 -> 상태
    std::vector<Order> orders_;             // 주문 ID -> 주문
    std::unordered_map<std::string, long long> counts_;
};

}  // namespace oms
