// v2 = v1 + 주문 저장소를 배열로.
//   바뀐 것: unordered_map<long long, Order> 대신 vector<Order>(max_id + 1). 주문 ID가 곧 배열 위치
//            (작업 부하의 ID는 1..max_id로 촘촘하다). 시작할 때 한 번에 잡는다 (시간에 넣지 않는다).
//            킬 스위치는 배열을 ID 순서로 훑으며 바로 취소한다 (이미 ID 순서이므로 정렬이 필요 없다).
//   그대로 : 대기열은 std::list<주문ID>, 가격 레벨은 std::map
#pragma once

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <vector>

#include "rules.hpp"

namespace match {

class EngineV2 {
public:
    static constexpr const char* kName = "v2_dense_orders";

    explicit EngineV2(const Setup& setup)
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
            for (const auto& [price, queue] : books_[sym].bids)
                s.state_hash += hash_queue(symbol_keys_[sym], Side::Buy, price, queue);
            for (const auto& [price, queue] : books_[sym].asks)
                s.state_hash += hash_queue(symbol_keys_[sym], Side::Sell, price, queue);
        }
        return s;
    }

private:
    struct Order {
        int account = 0;
        int symbol = 0;
        Side side = Side::Buy;
        Status status = Status::None;  // None이면 그 ID의 주문이 없다
        long long price = 0;
        long long qty = 0;
        long long filled = 0;
        std::list<long long>::iterator book_pos;
    };
    struct Book {
        std::map<long long, std::list<long long>, std::greater<long long>> bids;
        std::map<long long, std::list<long long>> asks;
    };

    static std::uint64_t hash_queue(std::uint64_t sk, Side side, long long price, const std::list<long long>& q) {
        std::uint64_t h = level_seed(sk, side, price);
        for (long long id : q) h = level_step(h, id);
        return h;
    }

    Position& position_of(int account, int symbol) {
        return positions_[static_cast<std::size_t>(account) * static_cast<std::size_t>(n_symbols_) +
                          static_cast<std::size_t>(symbol)];
    }

    Order& order_at(long long id) { return orders_[static_cast<std::size_t>(id)]; }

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
            rest(m.id, o, book.bids);
        else
            rest(m.id, o, book.asks);
    }

    template <class Levels>
    bool match(long long in_id, Order& in, Position& in_pos, Levels& levels) {
        bool traded = false;
        while (in.filled < in.qty && !levels.empty()) {
            auto level = levels.begin();
            if (in.side == Side::Buy ? level->first > in.price : level->first < in.price) break;
            std::list<long long>& queue = level->second;
            while (in.filled < in.qty && !queue.empty()) {
                long long rid = queue.front();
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
                    queue.pop_front();
                    tally_.live--;
                }
            }
            if (queue.empty()) levels.erase(level);
        }
        return traded;
    }

    static void fill(Order& o, Position& pos, long long price, long long q) {
        o.filled += q;
        o.status = status_after_fill(o.filled, o.qty);
        apply_fill(pos, o.side, price, q);
    }

    template <class Levels>
    void rest(long long id, Order& o, Levels& levels) {
        std::list<long long>& queue = levels[o.price];
        queue.push_back(id);
        o.book_pos = std::prev(queue.end());
        tally_.live++;
    }

    template <class Levels>
    static void unlink(Order& o, Levels& levels) {
        auto level = levels.find(o.price);
        level->second.erase(o.book_pos);
        if (level->second.empty()) levels.erase(level);
    }

    void cancel_order(long long id, Order& o) {
        long long leaves = o.qty - o.filled;
        Book& book = books_[static_cast<std::size_t>(o.symbol)];
        if (o.side == Side::Buy)
            unlink(o, book.bids);
        else
            unlink(o, book.asks);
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
