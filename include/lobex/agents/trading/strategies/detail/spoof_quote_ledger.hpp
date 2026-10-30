#pragma once
#include "lobex/messages/market_data.hpp"
#include <map>
#include <optional>
#include <stdexcept>
#include <vector>

namespace lobex::detail {



class SpoofQuoteLedger {
    using Price = lobex::Price;
    using Quantity = lobex::Quantity;
    using Timestamp = lobex::Timestamp;
    using UserRef = lobex::UserRef;
    struct Reduction { Timestamp time; Quantity quantity; };
    struct Entry {
        Price price; Quantity quantity; Timestamp submitted;
        std::optional<Timestamp> accepted;
        bool rejected = false;
        std::vector<Reduction> reductions;
    };
    std::map<UserRef, Entry> entries_;
    std::map<Price, std::vector<UserRef>> byPrice_;
public:
    void submit(UserRef ref, Price price, Quantity quantity, Timestamp time) {
        if (!entries_.emplace(ref, Entry{price, quantity, time, {}, false, {}}).second)
            throw std::runtime_error("Duplicate spoof ledger reference");
        byPrice_[price].push_back(ref);
    }
    void accept(UserRef ref, Timestamp time) {
        auto& e = entries_.at(ref);
        e.accepted = time;
    }
    void reduce(UserRef ref, Quantity quantity, Timestamp time) {
        auto& e = entries_.at(ref);
        Quantity total = quantity;
        for (const auto& r : e.reductions) total += r.quantity;
        if (total > e.quantity) throw std::runtime_error("Spoof ledger over-reduction");
        e.reductions.push_back({time, quantity});
    }
    void rejectSubmission(UserRef ref) {
        auto& e = entries_.at(ref);

        if (!e.accepted) e.rejected = true;
    }
    Quantity ownUpperBound(Price price, Timestamp snapshotTime) const {
        const auto found = byPrice_.find(price);
        if (found == byPrice_.end()) return 0;
        Quantity total = 0;
        for (auto ref : found->second) {
            const auto& e = entries_.at(ref);
            if (e.rejected || snapshotTime < e.submitted ||
                (e.accepted && snapshotTime < *e.accepted)) continue;
            auto q = e.quantity;




            for (const auto& r : e.reductions)
                if (r.time < snapshotTime) q -= r.quantity;
            total += q;
        }
        return total;
    }
    std::optional<Price> externalAnchor(const lobex::MarketData& quote, lobex::Side side) const {
        const auto& depth = side == lobex::Side::Buy ? quote.bidDepth : quote.askDepth;
        for (const auto& level : depth)
            if (level.quantity > ownUpperBound(level.price, quote.timestamp)) return level.price;
        return {};
    }
};
}
