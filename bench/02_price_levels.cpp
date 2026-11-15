// 실험 2. 호가창의 가격 레벨 저장 방식
//
// 호가창(매수 쪽만)은 "가격 -> 그 가격에 쌓인 수량"이다. 대부분의 변화는 최우선 호가 근처에서 일어난다.
// 같은 연산 열을 세 가지 구조에 적용하고 연산 1건의 시간을 잰다.
//
//   std_map       : 가격마다 노드를 따로 할당하는 트리. 최우선가 근처를 고쳐도 뿌리부터 포인터를 따라 내려간다.
//   sorted_vector : 가격순으로 정렬한 배열. 최우선가가 맨 뒤에 있어서 뒤에서부터 몇 칸만 본다.
//   flat_ladder   : 가격을 틱 번호로 바꿔 배열 위치로 쓴다. 찾는 과정이 없다.
//
// 빌드: g++ -std=c++20 -O2 bench/02_price_levels.cpp -o 02_price_levels
#include <map>

#include "common.hpp"

enum OpType : std::uint8_t { kAdd, kReduce, kReadBest };

struct Op {
    std::uint8_t type;
    std::int32_t price;  // 틱 번호 (0 .. range-1)
    std::int32_t qty;
};

struct Level {
    std::int32_t price;
    std::int64_t qty;
};

// ---------------------------------------------------------------- 세 가지 호가창
class MapBook {
public:
    void clear() { levels_.clear(); }
    void add(std::int32_t price, std::int32_t qty) { levels_[price] += qty; }
    void reduce(std::int32_t price, std::int32_t qty) {
        auto it = levels_.find(price);
        it->second -= qty;
        if (it->second == 0) levels_.erase(it);  // 수량이 0이 된 레벨은 지운다
    }
    Level best() const { return {levels_.begin()->first, levels_.begin()->second}; }
    std::size_t size() const { return levels_.size(); }

private:
    std::map<std::int32_t, std::int64_t, std::greater<>> levels_;  // 높은 가격이 맨 앞
};

class SortedVectorBook {
public:
    void clear() { levels_.clear(); }
    void add(std::int32_t price, std::int32_t qty) {
        // 뒤(최우선가)에서부터 내려가며 자리를 찾는다. 연산이 최우선가 근처에 몰려 있으면 몇 칸만 본다.
        std::size_t i = levels_.size();
        while (i > 0 && levels_[i - 1].price > price) --i;
        if (i > 0 && levels_[i - 1].price == price)
            levels_[i - 1].qty += qty;
        else
            levels_.insert(levels_.begin() + static_cast<std::ptrdiff_t>(i), Level{price, qty});
    }
    void reduce(std::int32_t price, std::int32_t qty) {
        std::size_t i = levels_.size() - 1;
        while (levels_[i].price != price) --i;
        levels_[i].qty -= qty;
        if (levels_[i].qty == 0) levels_.erase(levels_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    Level best() const { return levels_.back(); }
    std::size_t size() const { return levels_.size(); }

private:
    std::vector<Level> levels_;  // 가격 오름차순, 최우선가(가장 높은 매수가)가 맨 뒤
};

class LadderBook {
public:
    explicit LadderBook(std::size_t range) : qty_(range, 0) {}
    void clear() {
        std::fill(qty_.begin(), qty_.end(), 0);
        best_ = 0;
        count_ = 0;
    }
    void add(std::int32_t price, std::int32_t qty) {
        if (qty_[price] == 0) ++count_;
        qty_[price] += qty;
        if (price > best_) best_ = price;
    }
    void reduce(std::int32_t price, std::int32_t qty) {
        qty_[price] -= qty;
        if (qty_[price] == 0) {
            --count_;
            // 최우선가가 비면 아래로 내려가며 다음 레벨을 찾는다. 바로 옆 칸이라 같은 캐시 라인일 때가 많다.
            while (best_ > 0 && qty_[best_] == 0) --best_;
        }
    }
    Level best() const { return {best_, qty_[best_]}; }
    std::size_t size() const { return count_; }

private:
    std::vector<std::int64_t> qty_;  // qty_[틱 번호] = 수량 (0이면 빈 레벨)
    std::int32_t best_ = 0;
    std::size_t count_ = 0;
};

// ---------------------------------------------------------------- 작업 부하
// 초기 호가창(레벨 depth개)과 연산 열을 만든다. 생성기가 스스로 호가창을 흉내 내며
// "존재하는 레벨만 줄인다", "호가창이 비지 않는다"를 보장하므로 세 구현은 검사 없이 같은 연산을 적용한다.
struct Workload {
    std::size_t range = 0;
    std::vector<Level> initial;  // 섞인 순서 (실제 호가창은 가격순으로 만들어지지 않는다)
    std::vector<Op> ops;
};

Workload make_workload(int depth, std::size_t op_count, bool near_best, std::uint64_t seed) {
    const int margin = 256;
    bench::Rng rng(seed);
    Workload w;
    w.range = static_cast<std::size_t>(depth + 2 * margin);
    std::vector<std::int64_t> ref(w.range, 0);
    for (int p = margin; p < margin + depth; ++p) {
        ref[p] = static_cast<std::int64_t>(1 + rng.below(1000));
        w.initial.push_back({p, ref[p]});
    }
    for (std::size_t i = w.initial.size(); i > 1; --i) std::swap(w.initial[i - 1], w.initial[rng.below(i)]);

    const int start_best = margin + depth - 1;
    int best = start_best;
    int live = depth;

    w.ops.reserve(op_count);
    while (w.ops.size() < op_count) {
        double r = rng.uniform();
        if (r < 0.20) {
            w.ops.push_back({kReadBest, 0, 0});
            continue;
        }
        // 최우선가에서 몇 틱 떨어진 가격인가.
        //   near_best : 0이 가장 흔하고 멀수록 드물다 (평균 약 3틱)
        //   whole_book: 호가창 전체에서 고르게 고른다
        int offset = 0;
        if (near_best)
            while (offset < depth - 1 && rng.chance(0.75)) ++offset;
        else
            offset = static_cast<int>(rng.below(static_cast<std::uint64_t>(depth)));
        int price = std::max(0, best - offset);

        bool want_reduce = r >= 0.60;
        if (want_reduce && ref[price] > 0) {
            bool may_remove = live > depth;  // 레벨 수가 depth 근처에 머물게 한다
            std::int64_t qty;
            if (may_remove && rng.chance(0.5))
                qty = ref[price];  // 레벨 전체 제거
            else if (ref[price] > 1)
                qty = static_cast<std::int64_t>(1 + rng.below(static_cast<std::uint64_t>(ref[price] - 1)));
            else
                qty = 0;  // 1주 남은 레벨은 건드리지 않고 아래에서 추가로 바꾼다
            if (qty > 0) {
                ref[price] -= qty;
                if (ref[price] == 0) {
                    --live;
                    while (ref[best] == 0) --best;
                }
                w.ops.push_back({kReduce, price, static_cast<std::int32_t>(qty)});
                continue;
            }
        }
        // 추가. 가끔 최우선가보다 한 틱 높은 새 가격이 들어온다 (가격이 너무 멀리 떠내려가지 않게 조절).
        bool improve = (best < start_best - 64) ? rng.chance(0.5) : (best < start_best + 64 && rng.chance(0.03));
        if (improve) price = best + 1;
        std::int32_t qty = static_cast<std::int32_t>(1 + rng.below(1000));
        if (ref[price] == 0) ++live;
        ref[price] += qty;
        if (price > best) best = price;
        w.ops.push_back({kAdd, price, qty});
    }
    return w;
}

// 연산 열을 호가창에 적용한다. 세 구현이 같은 코드를 쓰도록 템플릿 함수 하나로 둔다.
template <class Book>
std::uint64_t apply_ops(Book& book, const std::vector<Op>& ops) {
    std::uint64_t checksum = 0;
    for (const Op& op : ops) {
        if (op.type == kAdd) {
            book.add(op.price, op.qty);
        } else if (op.type == kReduce) {
            book.reduce(op.price, op.qty);
        } else {
            Level b = book.best();
            checksum += static_cast<std::uint64_t>(b.price) * 31 + static_cast<std::uint64_t>(b.qty);
        }
    }
    Level b = book.best();
    return checksum + static_cast<std::uint64_t>(b.price) * 1000003 + book.size();
}

template <class Book>
void load(Book& book, const std::vector<Level>& initial) {
    book.clear();
    for (const Level& lv : initial) book.add(lv.price, static_cast<std::int32_t>(lv.qty));
}

int main(int argc, char** argv) {
    bench::Csv csv(bench::output_dir(argc, argv), "02_price_levels");
    const std::size_t kOps = 1 << 20;

    std::printf("[02] price levels   ops: 40%% add, 40%% reduce/remove, 20%% read best\n");

    // near_best : 연산이 최우선가 근처에 몰린 경우 (실제 호가창에 가깝다). 레벨 10만 개까지.
    // whole_book: 연산이 호가창 전체에 퍼진 경우 (구조마다 약한 지점을 보려고 넣었다). 레벨 1만 개까지.
    //             sorted_vector는 이 경우 연산당 수천 칸을 옮기므로 10만 개는 재지 않는다.
    struct Case {
        bool near_best;
        int depth;
    };
    const std::vector<Case> cases = {{true, 10},   {true, 100},  {true, 1'000},  {true, 10'000}, {true, 100'000},
                                     {false, 10},  {false, 100}, {false, 1'000}, {false, 10'000}};
    for (const Case& c : cases) {
        const bool near_best = c.near_best;
        const int depth = c.depth;
        Workload w = make_workload(depth, kOps, near_best, 11);
        MapBook map_book;
        SortedVectorBook vec_book;
        LadderBook ladder_book(w.range);

        std::vector<bench::Variant> variants;
        variants.push_back({"std_map", [&] { return apply_ops(map_book, w.ops); }, [&] { load(map_book, w.initial); }});
        variants.push_back(
            {"sorted_vector", [&] { return apply_ops(vec_book, w.ops); }, [&] { load(vec_book, w.initial); }});
        variants.push_back(
            {"flat_ladder", [&] { return apply_ops(ladder_book, w.ops); }, [&] { load(ladder_book, w.initial); }});

        bench::compare(csv, near_best ? "near_best" : "whole_book", depth, static_cast<double>(kOps), variants);
    }
    return 0;
}
