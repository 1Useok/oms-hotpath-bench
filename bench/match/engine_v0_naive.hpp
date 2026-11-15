// v0: 기준선. 표준 라이브러리로 가장 먼저 떠올리는 형태 그대로.
//   - 주문: unordered_map<long long, Order>, Order 안에 std::string 계좌/종목과 대기열 위치(std::list 반복자)
//   - 호가창: unordered_map<std::string, Book>, Book 안에 std::map<가격, std::list<주문ID>> 매수/매도
//   - 포지션: std::map<pair<계좌, 종목>, Position>
//   - 킬 스위치: 주문 전체를 훑어 살아 있는 ID를 모은 뒤 정렬해서 차례로 취소
// 기준선을 일부러 느리게 만들지 않으려고 한 것: 주문 해시맵은 시작할 때 max_id만큼 reserve 한다
// (하루 예상 주문 수를 아는 상황을 가정. 처리 도중 rehash가 일어나지 않는다).
#pragma once

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rules.hpp"

namespace match {

class EngineV0 {
public:
    static constexpr const char* kName = "v0_naive";

    explicit EngineV0(const Setup& setup) {
        for (const SymbolInfo& s : setup.symbols) refs_[s.code] = s.ref;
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

    Summary summary() const {
        Summary s;
        s.tally = tally_;
        for (const auto& [id, o] : orders_) s.state_hash += hash_order(id, o.status, o.filled);
        for (const auto& [key, p] : positions_)
            if (!is_empty(p)) s.state_hash += hash_position(code_key(key.first), code_key(key.second), p);
        for (const auto& [symbol, book] : books_) {
            std::uint64_t sk = code_key(symbol);
            for (const auto& [price, queue] : book.bids) s.state_hash += hash_queue(sk, Side::Buy, price, queue);
            for (const auto& [price, queue] : book.asks) s.state_hash += hash_queue(sk, Side::Sell, price, queue);
        }
        s.stored_orders = static_cast<long long>(orders_.size());
        return s;
    }

private:
    struct Order {
        long long id = 0;
        std::string account;
        std::string symbol;
        Side side = Side::Buy;
        long long price = 0;
        long long qty = 0;
        long long filled = 0;
        Status status = Status::None;
        std::list<long long>::iterator book_pos;  // 호가 대기열 안의 내 위치 (취소할 때 바로 지운다)
    };
    struct Book {
        std::map<long long, std::list<long long>, std::greater<long long>> bids;  // 높은 가격부터
        std::map<long long, std::list<long long>> asks;                           // 낮은 가격부터
    };

    static std::uint64_t hash_queue(std::uint64_t sk, Side side, long long price, const std::list<long long>& q) {
        std::uint64_t h = level_seed(sk, side, price);
        for (long long id : q) h = level_step(h, id);
        return h;
    }

    void on_new(const Msg& m) {
        Outcome r = check_static(kill_on_, orders_.contains(m.id), m.price, m.qty);
        if (r != kOutcomeCount) {
            tally_.counts[r]++;
            return;
        }
        if (!within_band(m.price, refs_.at(m.symbol_code))) {
            tally_.counts[REJ_BAND]++;
            return;
        }
        Position& pos = positions_[{m.account_code, m.symbol_code}];
        if (!position_ok(pos, m.side, m.qty)) {
            tally_.counts[REJ_POSITION]++;
            return;
        }
        Order& o = orders_[m.id];
        o.id = m.id;
        o.account = m.account_code;
        o.symbol = m.symbol_code;
        o.side = m.side;
        o.price = m.price;
        o.qty = m.qty;
        o.status = Status::Live;
        add_open(pos, m.side, m.qty);

        Book& book = books_[m.symbol_code];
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

    // 들어온 주문 in을 반대편 호가에 맞춘다. 가격 우선, 같은 가격에서는 먼저 온 주문 우선.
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
                long long price = resting.price;  // 체결가 = 먼저 있던 주문의 가격
                fill(in, in_pos, price, q);
                fill(resting, positions_[{resting.account, resting.symbol}], price, q);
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

    // 남은 수량만 취소한다
    void cancel_order(Order& o) {
        long long leaves = o.qty - o.filled;
        Book& book = books_[o.symbol];
        if (o.side == Side::Buy)
            unlink(o, book.bids);
        else
            unlink(o, book.asks);
        remove_open(positions_[{o.account, o.symbol}], o.side, leaves);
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

    std::unordered_map<std::string, long long> refs_;  // 종목코드 -> 기준가
    std::unordered_map<long long, Order> orders_;
    std::unordered_map<std::string, Book> books_;
    std::map<std::pair<std::string, std::string>, Position> positions_;
    bool kill_on_ = false;
    Tally tally_;
};

}  // namespace match
