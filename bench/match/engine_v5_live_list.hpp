// v5 = v4 + 살아 있는 주문만 따로 엮은 리스트.
//   바뀐 것: 호가창에 있는 주문을 모두 intrusive 이중 연결 리스트 하나(live_prev/live_next)로 엮는다.
//            호가창에 올릴 때 붙이고, 전량 체결이나 취소로 내려올 때 뗀다.
//            킬 스위치는 이 리스트만 따라가 ID를 모으고, 정렬한 뒤 차례로 취소한다 (끝난 주문은 보지 않는다).
//   그대로 : 틱 배열 가격 레벨, intrusive 대기열
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "rules.hpp"

namespace match {

class EngineV5 {
public:
    static constexpr const char* kName = "v5_live_list";

    explicit EngineV5(const Setup& setup)
        : n_symbols_(static_cast<int>(setup.symbols.size())),
          orders_(static_cast<std::size_t>(setup.max_id) + 1),
          positions_(setup.symbols.size() * setup.accounts.size()) {
        for (const SymbolInfo& s : setup.symbols) {
            refs_.push_back(s.ref);
            symbol_keys_.push_back(code_key(s.code));
            Book b;
            b.floor = s.floor;
            b.tick = s.tick;
            b.bids.levels.resize(static_cast<std::size_t>(s.n_levels));
            b.asks.levels.resize(static_cast<std::size_t>(s.n_levels));
            books_.push_back(std::move(b));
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
            const Book& b = books_[sym];
            for (std::size_t k = 0; k < b.bids.levels.size(); ++k) {
                long long price = b.floor + static_cast<long long>(k) * b.tick;
                if (b.bids.levels[k].head != 0)
                    s.state_hash += hash_queue(symbol_keys_[sym], Side::Buy, price, b.bids.levels[k]);
                if (b.asks.levels[k].head != 0)
                    s.state_hash += hash_queue(symbol_keys_[sym], Side::Sell, price, b.asks.levels[k]);
            }
        }
        return s;
    }

private:
    struct Order {
        int account = 0;
        int symbol = 0;
        Side side = Side::Buy;
        Status status = Status::None;
        std::int32_t prev = 0;
        std::int32_t next = 0;
        std::int32_t live_prev = 0;  // 살아 있는 주문 리스트에서 앞/뒤 주문 ID (0 = 없음)
        std::int32_t live_next = 0;
        long long price = 0;
        long long qty = 0;
        long long filled = 0;
    };
    struct Level {
        std::int32_t head = 0;
        std::int32_t tail = 0;
    };
    struct SideLevels {
        std::vector<Level> levels;
        int best = -1;  // 최우선 호가 위치 (매수는 차 있는 칸 중 가장 큰 위치, 매도는 가장 작은 위치). 없으면 -1
    };
    struct Book {
        long long floor = 0;
        long long tick = 1;
        SideLevels bids;
        SideLevels asks;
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

    static int index_of(const Book& b, long long price) { return static_cast<int>((price - b.floor) / b.tick); }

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

    void live_add(std::int32_t id) {
        Order& o = order_at(id);
        o.live_prev = 0;
        o.live_next = live_head_;
        if (live_head_ != 0) order_at(live_head_).live_prev = id;
        live_head_ = id;
    }

    void live_remove(std::int32_t id) {
        Order& o = order_at(id);
        if (o.live_prev != 0)
            order_at(o.live_prev).live_next = o.live_next;
        else
            live_head_ = o.live_next;
        if (o.live_next != 0) order_at(o.live_next).live_prev = o.live_prev;
        o.live_prev = o.live_next = 0;
    }

    // 최우선 칸이 비었으면 다음으로 차 있는 칸까지 옮긴다. 매수는 아래로, 매도는 위로 훑는다.
    static void fix_best(SideLevels& s, bool is_bid) {
        if (s.best < 0 || s.levels[static_cast<std::size_t>(s.best)].head != 0) return;
        const int n = static_cast<int>(s.levels.size());
        int k = s.best;
        if (is_bid) {
            while (k >= 0 && s.levels[static_cast<std::size_t>(k)].head == 0) --k;
        } else {
            while (k < n && s.levels[static_cast<std::size_t>(k)].head == 0) ++k;
            if (k == n) k = -1;
        }
        s.best = k;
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
        const int idx = index_of(book, m.price);
        bool traded = m.side == Side::Buy ? match(m.id, o, pos, idx, book.asks, false)
                                          : match(m.id, o, pos, idx, book.bids, true);
        if (traded) tally_.msgs_with_trade++;
        if (o.filled == o.qty) {
            tally_.counts[NEW_FILLED]++;
            return;
        }
        tally_.counts[traded ? NEW_PARTIAL : NEW_RESTED]++;
        SideLevels& own = m.side == Side::Buy ? book.bids : book.asks;
        push_back(own.levels[static_cast<std::size_t>(idx)], static_cast<std::int32_t>(m.id));
        if (own.best < 0 || (m.side == Side::Buy ? idx > own.best : idx < own.best)) own.best = idx;
        live_add(static_cast<std::int32_t>(m.id));
        tally_.live++;
    }

    // opp: 반대편 호가. opp_is_bid: 반대편이 매수 쪽인가 (들어온 주문이 매도)
    bool match(long long in_id, Order& in, Position& in_pos, int limit, SideLevels& opp, bool opp_is_bid) {
        bool traded = false;
        while (in.filled < in.qty && opp.best >= 0) {
            if (opp_is_bid ? opp.best < limit : opp.best > limit) break;
            Level& lv = opp.levels[static_cast<std::size_t>(opp.best)];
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
                    live_remove(rid);
                    tally_.live--;
                }
            }
            fix_best(opp, opp_is_bid);
        }
        return traded;
    }

    static void fill(Order& o, Position& pos, long long price, long long q) {
        o.filled += q;
        o.status = status_after_fill(o.filled, o.qty);
        apply_fill(pos, o.side, price, q);
    }

    void cancel_order(long long id, Order& o) {
        long long leaves = o.qty - o.filled;
        Book& book = books_[static_cast<std::size_t>(o.symbol)];
        bool is_bid = o.side == Side::Buy;
        SideLevels& own = is_bid ? book.bids : book.asks;
        remove(own.levels[static_cast<std::size_t>(index_of(book, o.price))], static_cast<std::int32_t>(id));
        fix_best(own, is_bid);
        live_remove(static_cast<std::int32_t>(id));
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
        kill_ids_.clear();  // 지난번에 잡은 용량을 다시 쓴다
        for (std::int32_t id = live_head_; id != 0; id = order_at(id).live_next) kill_ids_.push_back(id);
        std::sort(kill_ids_.begin(), kill_ids_.end());
        for (std::int32_t id : kill_ids_) cancel_order(id, order_at(id));
        tally_.kill_canceled += static_cast<long long>(kill_ids_.size());
    }

    int n_symbols_;
    std::vector<long long> refs_;
    std::vector<std::uint64_t> symbol_keys_;
    std::vector<std::uint64_t> account_keys_;
    std::vector<Order> orders_;
    std::vector<Book> books_;
    std::vector<Position> positions_;
    std::int32_t live_head_ = 0;          // 살아 있는 주문 리스트의 첫 주문 ID
    std::vector<std::int32_t> kill_ids_;  // 킬 스위치가 모은 ID
    bool kill_on_ = false;
    Tally tally_;
};

}  // namespace match
