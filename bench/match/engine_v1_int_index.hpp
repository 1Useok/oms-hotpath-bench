// v1 = v0 + 계좌/종목을 정수 번호로.
//   바뀐 것: 메시지의 정수 번호만 쓴다. 호가창은 vector<Book>(종목 번호), 포지션은 평평한
//            vector<Position>[계좌 * 종목 수 + 종목], 기준가는 vector. Order 안에도 정수만 둔다.
//   그대로 : 주문은 unordered_map, 대기열은 std::list<주문ID>, 가격 레벨은 std::map, 킬은 전체 훑기 + 정렬
#pragma once

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>

#include "rules.hpp"

namespace match {

class EngineV1 {
public:
    static constexpr const char* kName = "v1_int_index";

    explicit EngineV1(const Setup& setup)
        : n_symbols_(static_cast<int>(setup.symbols.size())),
          books_(setup.symbols.size()),
          positions_(setup.symbols.size() * setup.accounts.size()) {
        for (const SymbolInfo& s : setup.symbols) {
            refs_.push_back(s.ref);
            symbol_keys_.push_back(code_key(s.code));
        }
        for (const std::string& a : setup.accounts) account_keys_.push_back(code_key(a));
        orders_.reserve(static_cast<std::size_t>(setup.max_id));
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

    // 지금 호가창에 있는 가격 레벨 수 (작업 부하 모양을 보여 주는 용도, 시간을 재는 구간 밖에서만 부른다)
    long long level_count() const {
        long long n = 0;
        for (const Book& b : books_) n += static_cast<long long>(b.bids.size() + b.asks.size());
        return n;
    }

    Summary summary() const {
        Summary s;
        s.tally = tally_;
        for (const auto& [id, o] : orders_) s.state_hash += hash_order(id, o.status, o.filled);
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
        s.stored_orders = static_cast<long long>(orders_.size());
        return s;
    }

private:
    struct Order {
        long long id = 0;
        int account = 0;
        int symbol = 0;
        Side side = Side::Buy;
        Status status = Status::None;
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

    void on_new(const Msg& m) {
        Outcome r = check_static(kill_on_, orders_.contains(m.id), m.price, m.qty);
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
        Order& o = orders_[m.id];
        o.id = m.id;
        o.account = m.account;
        o.symbol = m.symbol;
        o.side = m.side;
        o.price = m.price;
        o.qty = m.qty;
        o.status = Status::Live;
        add_open(pos, m.side, m.qty);

        Book& book = books_[static_cast<std::size_t>(m.symbol)];
        bool traded = m.side == Side::Buy ? match(o, pos, book.asks) : match(o, pos, book.bids);
        if (traded) tally_.msgs_with_trade++;
        if (o.filled == o.qty) {
            tally_.counts[NEW_FILLED]++;
            return;
        }
        tally_.counts[traded ? NEW_PARTIAL : NEW_RESTED]++;
        if (m.side == Side::Buy)
            rest(o, book.bids);
        else
            rest(o, book.asks);
    }

    template <class Levels>
    bool match(Order& in, Position& in_pos, Levels& levels) {
        bool traded = false;
        while (in.filled < in.qty && !levels.empty()) {
            auto level = levels.begin();
            if (in.side == Side::Buy ? level->first > in.price : level->first < in.price) break;
            std::list<long long>& queue = level->second;
            while (in.filled < in.qty && !queue.empty()) {
                Order& resting = orders_.at(queue.front());
                long long q = std::min(in.qty - in.filled, resting.qty - resting.filled);
                long long price = resting.price;
                fill(in, in_pos, price, q);
                fill(resting, position_of(resting.account, resting.symbol), price, q);
                if (in.side == Side::Buy)
                    tally_.trade(price, q, in.id, resting.id);
                else
                    tally_.trade(price, q, resting.id, in.id);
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
    void rest(Order& o, Levels& levels) {
        std::list<long long>& queue = levels[o.price];
        queue.push_back(o.id);
        o.book_pos = std::prev(queue.end());
        tally_.live++;
    }

    template <class Levels>
    static void unlink(Order& o, Levels& levels) {
        auto level = levels.find(o.price);
        level->second.erase(o.book_pos);
        if (level->second.empty()) levels.erase(level);
    }

    void cancel_order(Order& o) {
        long long leaves = o.qty - o.filled;
        Book& book = books_[static_cast<std::size_t>(o.symbol)];
        if (o.side == Side::Buy)
            unlink(o, book.bids);
        else
            unlink(o, book.asks);
        remove_open(position_of(o.account, o.symbol), o.side, leaves);
        o.status = Status::Canceled;
        tally_.live--;
        tally_.cancel(o.id, leaves);
    }

    void on_cancel(long long id) {
        auto it = orders_.find(id);
        if (it == orders_.end()) {
            tally_.counts[CANCEL_UNKNOWN]++;
            return;
        }
        if (!is_open(it->second.status)) {
            tally_.counts[CANCEL_FINISHED]++;
            return;
        }
        cancel_order(it->second);
        tally_.counts[CANCEL_OK]++;
    }

    void on_kill(bool on) {
        kill_on_ = on;
        if (!on) {
            tally_.counts[KILL_OFF]++;
            return;
        }
        tally_.counts[KILL_ON]++;
        std::vector<long long> ids;
        for (const auto& [id, o] : orders_)
            if (is_open(o.status)) ids.push_back(id);
        std::sort(ids.begin(), ids.end());
        for (long long id : ids) cancel_order(orders_.at(id));
        tally_.kill_canceled += static_cast<long long>(ids.size());
    }

    int n_symbols_;
    std::vector<long long> refs_;
    std::vector<std::uint64_t> symbol_keys_;   // 검증용
    std::vector<std::uint64_t> account_keys_;  // 검증용
    std::unordered_map<long long, Order> orders_;
    std::vector<Book> books_;
    std::vector<Position> positions_;
    bool kill_on_ = false;
    Tally tally_;
};

}  // namespace match
