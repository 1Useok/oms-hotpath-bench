// v3 = v2 + 가격 레벨의 대기열을 intrusive 이중 연결 리스트로.
//   바뀐 것: std::list<주문ID> 대신 Order 안에 prev/next(주문 ID, 0 = 없음)를 두고, 가격 레벨은 head/tail만 든다.
//            호가창에 주문을 올릴 때 리스트 노드를 할당하지 않는다. 취소할 때도 이웃 두 개만 고친다.
//            주문 ID는 int32로 담는다 (작업 부하의 max_id는 int32 범위 안).
//   그대로 : 가격 레벨은 std::map, 킬은 배열을 ID 순서로 훑기
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include "rules.hpp"

namespace match {

class EngineV3 {
public:
    static constexpr const char* kName = "v3_intrusive_queue";

    explicit EngineV3(const Setup& setup)
        : n_symbols_(static_cast<int>(setup.symbols.size())),
          orders_(static_cast<std::size_t>(setup.max_id) + 1),
          books_(setup.symbols.size()),
          positions_(setup.symbols.size() * setup.accounts.size()) {
        for (const SymbolInfo& s : setup.symbols) {
            refs_.push_back(s.ref);
            symbol_keys_.push_back(code_key(s.code));
        }
        for (const std::string& a : setup.accounts) account_keys_.push_back(code_key(a));
    }

    void on_msg(const Msg& m) {
        if (m.type == MsgType::New)
            on_new(m);
        else if (m.type == MsgType::Cancel)
            on_cancel(m.id);
        else
            on_kill(m.kill_on);
    }

    const Tally& tally() const { return tally_; }

    Summary summary() const {
        Summary s;
        s.tally = tally_;
        for (std::size_t id = 0; id < orders_.size(); ++id) {
            const Order& o = orders_[id];
            if (o.status == Status::None) continue;
            s.state_hash += hash_order(static_cast<long long>(id), o.status, o.filled);
            ++s.stored_orders;
        }
        for (std::size_t i = 0; i < positions_.size(); ++i) {
            if (is_empty(positions_[i])) continue;
            std::size_t a = i / static_cast<std::size_t>(n_symbols_), sym = i % static_cast<std::size_t>(n_symbols_);
            s.state_hash += hash_position(account_keys_[a], symbol_keys_[sym], positions_[i]);
        }
        for (std::size_t sym = 0; sym < books_.size(); ++sym) {
            for (const auto& [price, level] : books_[sym].bids)
                s.state_hash += hash_queue(symbol_keys_[sym], Side::Buy, price, level);
            for (const auto& [price, level] : books_[sym].asks)
                s.state_hash += hash_queue(symbol_keys_[sym], Side::Sell, price, level);
        }
        return s;
    }

private:
    struct Order {
        int account = 0;
        int symbol = 0;
        Side side = Side::Buy;
        Status status = Status::None;
        std::int32_t prev = 0;  // 같은 가격 레벨에서 앞 주문 ID (0 = 없음)
        std::int32_t next = 0;  // 뒤 주문 ID
        long long price = 0;
        long long qty = 0;
        long long filled = 0;
    };
    struct Level {
        std::int32_t head = 0;
        std::int32_t tail = 0;
    };
    struct Book {
        std::map<long long, Level, std::greater<long long>> bids;
        std::map<long long, Level> asks;
    };

    std::uint64_t hash_queue(std::uint64_t sk, Side side, long long price, const Level& lv) const {
        std::uint64_t h = level_seed(sk, side, price);
        for (std::int32_t id = lv.head; id != 0; id = orders_[static_cast<std::size_t>(id)].next) h = level_step(h, id);
        return h;
    }

    Position& position_of(int account, int symbol) {
        return positions_[static_cast<std::size_t>(account) * static_cast<std::size_t>(n_symbols_) +
                          static_cast<std::size_t>(symbol)];
    }

    Order& order_at(long long id) { return orders_[static_cast<std::size_t>(id)]; }

    void push_back(Level& lv, std::int32_t id) {
        Order& o = order_at(id);
        o.prev = lv.tail;
        o.next = 0;
        if (lv.tail != 0)
            order_at(lv.tail).next = id;
        else
            lv.head = id;
        lv.tail = id;
    }

    void remove(Level& lv, std::int32_t id) {
        Order& o = order_at(id);
        if (o.prev != 0)
            order_at(o.prev).next = o.next;
        else
            lv.head = o.next;
        if (o.next != 0)
            order_at(o.next).prev = o.prev;
        else
            lv.tail = o.prev;
        o.prev = o.next = 0;
    }

    void on_new(const Msg& m) {
        Order& o = order_at(m.id);
        Outcome r = check_static(kill_on_, o.status != Status::None, m.price, m.qty);
        if (r != kOutcomeCount) {
            tally_.counts[r]++;
            return;
        }
        if (!within_band(m.price, refs_[static_cast<std::size_t>(m.symbol)])) {
            tally_.counts[REJ_BAND]++;
            return;
        }
        Position& pos = position_of(m.account, m.symbol);
        if (!position_ok(pos, m.side, m.qty)) {
            tally_.counts[REJ_POSITION]++;
            return;
        }
        o.account = m.account;
        o.symbol = m.symbol;
        o.side = m.side;
        o.price = m.price;
        o.qty = m.qty;
        o.status = Status::Live;
        add_open(pos, m.side, m.qty);

        Book& book = books_[static_cast<std::size_t>(m.symbol)];
        bool traded = m.side == Side::Buy ? match(m.id, o, pos, book.asks) : match(m.id, o, pos, book.bids);
        if (traded) tally_.msgs_with_trade++;
        if (o.filled == o.qty) {
            tally_.counts[NEW_FILLED]++;
            return;
        }
        tally_.counts[traded ? NEW_PARTIAL : NEW_RESTED]++;
        if (m.side == Side::Buy)
            push_back(book.bids[o.price], static_cast<std::int32_t>(m.id));
        else
            push_back(book.asks[o.price], static_cast<std::int32_t>(m.id));
        tally_.live++;
    }

    template <class Levels>
    bool match(long long in_id, Order& in, Position& in_pos, Levels& levels) {
        bool traded = false;
        while (in.filled < in.qty && !levels.empty()) {
            auto level = levels.begin();
            if (in.side == Side::Buy ? level->first > in.price : level->first < in.price) break;
            Level& lv = level->second;
            while (in.filled < in.qty && lv.head != 0) {
                std::int32_t rid = lv.head;
                Order& resting = order_at(rid);
                long long q = std::min(in.qty - in.filled, resting.qty - resting.filled);
                long long price = resting.price;
                fill(in, in_pos, price, q);
                fill(resting, position_of(resting.account, resting.symbol), price, q);
                if (in.side == Side::Buy)
                    tally_.trade(price, q, in_id, rid);
                else
                    tally_.trade(price, q, rid, in_id);
                traded = true;
                if (resting.status == Status::Filled) {
                    remove(lv, rid);
                    tally_.live--;
                }
            }
            if (lv.head == 0) levels.erase(level);
        }
        return traded;
    }

    static void fill(Order& o, Position& pos, long long price, long long q) {
        o.filled += q;
        o.status = status_after_fill(o.filled, o.qty);
        apply_fill(pos, o.side, price, q);
    }

    template <class Levels>
    void unlink(std::int32_t id, Order& o, Levels& levels) {
        auto level = levels.find(o.price);
        remove(level->second, id);
        if (level->second.head == 0) levels.erase(level);
    }

    void cancel_order(long long id, Order& o) {
        long long leaves = o.qty - o.filled;
        Book& book = books_[static_cast<std::size_t>(o.symbol)];
        if (o.side == Side::Buy)
            unlink(static_cast<std::int32_t>(id), o, book.bids);
        else
            unlink(static_cast<std::int32_t>(id), o, book.asks);
        remove_open(position_of(o.account, o.symbol), o.side, leaves);
        o.status = Status::Canceled;
        tally_.live--;
        tally_.cancel(id, leaves);
    }

    void on_cancel(long long id) {
        if (id < 1 || id >= static_cast<long long>(orders_.size()) || order_at(id).status == Status::None) {
            tally_.counts[CANCEL_UNKNOWN]++;
            return;
        }
        Order& o = order_at(id);
        if (!is_open(o.status)) {
            tally_.counts[CANCEL_FINISHED]++;
            return;
        }
        cancel_order(id, o);
        tally_.counts[CANCEL_OK]++;
    }

    void on_kill(bool on) {
        kill_on_ = on;
        if (!on) {
            tally_.counts[KILL_OFF]++;
            return;
        }
        tally_.counts[KILL_ON]++;
        long long n = 0;
        for (std::size_t id = 1; id < orders_.size(); ++id) {
            if (!is_open(orders_[id].status)) continue;
            cancel_order(static_cast<long long>(id), orders_[id]);
            ++n;
        }
        tally_.kill_canceled += n;
    }

    int n_symbols_;
    std::vector<long long> refs_;
    std::vector<std::uint64_t> symbol_keys_;
    std::vector<std::uint64_t> account_keys_;
    std::vector<Order> orders_;
    std::vector<Book> books_;
    std::vector<Position> positions_;
    bool kill_on_ = false;
    Tally tally_;
};

}  // namespace match
