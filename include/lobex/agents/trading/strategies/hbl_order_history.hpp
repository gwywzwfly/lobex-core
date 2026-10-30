#pragma once

#include "lobex/core/trade.hpp"
#include "lobex/messages/order_events.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace lobex {

enum class HblBeliefWeighting { OrderCount, Quantity };

struct HblOrderEvidence {
    OrderId orderId{};
    Side side{};
    Price price{};
    double offered{};
    double filled{};
    double rejected{};
};

struct HblOrderHistoryStorageStats {
    std::size_t orders{};
    std::size_t recentTrades{};
    std::size_t cancellations{};
};

// Gu/Wang history: recent trades determine the lower boundary, not an upper
// cutoff. Keep older records because a long-resting fill can move it backwards.
class HblOrderHistory {
public:
    explicit HblOrderHistory(std::size_t length) : length_(length) {}

    void accept(const OrderAccepted& event);

    void trade(const Trade& event);

    // The history feed delivers each cancellation once, including our own.
    // Same-time partial cancellations are valid.
    void cancel(const OrderCanceled& event);

    [[nodiscard]] std::optional<Timestamp> lowerBound() const;

    // Exact price-level sufficient statistics for the production HBL path.
    [[nodiscard]] std::vector<HblOrderEvidence> aggregatedEvidence(
        Timestamp now, double gracePeriod, HblBeliefWeighting weighting);

    [[nodiscard]] HblOrderHistoryStorageStats storageStats() const;

private:
    struct Observation {
        std::optional<OrderAccepted> acceptance;
        long double filled{};
        std::unordered_set<std::uint64_t> tradeIds;
        std::vector<std::pair<Timestamp, Quantity>> cancellations;
        bool inAggregate{};
        std::uint64_t aggregateVersion{};
    };

    struct LevelKey {
        Side side{};
        Price price{};

        bool operator<(const LevelKey& other) const
        {
            return price != other.price ? price < other.price
                                        : static_cast<char>(side) < static_cast<char>(other.side);
        }
    };

    struct LevelTotals {
        std::size_t records{};
        long double offeredQuantity{};
        long double filledQuantity{};
        long double fixedRejectedQuantity{};
        long double matureLiveQuantity{};
        long double immatureLiveQuantity{};
        long double immatureLiveSubmissionTime{};
        long double offeredOrders{};
        long double filledOrders{};
        long double fixedRejectedOrders{};
        long double matureLiveOrders{};
        long double immatureLiveOrders{};
        long double immatureLiveOrderSubmissionTime{};
    };

    struct Contribution {
        long double offeredQuantity{};
        long double filledQuantity{};
        long double fixedRejectedQuantity{};
        long double liveQuantity{};
        long double filledOrders{};
        long double fixedRejectedOrders{};
        long double liveOrders{};
        Timestamp submissionTime{};
    };

    struct MaturityEntry {
        Timestamp timestamp{};
        OrderId orderId{};
        std::uint64_t version{};
    };

    struct LaterMaturity {
        bool operator()(const MaturityEntry& a, const MaturityEntry& b) const
        {
            if (a.timestamp != b.timestamp) return a.timestamp > b.timestamp;
            if (a.orderId != b.orderId) return a.orderId > b.orderId;
            return a.version > b.version;
        }
    };

    [[nodiscard]] Contribution contribution(const Observation& state, Timestamp now) const;

    [[nodiscard]] bool mature(Timestamp submissionTime, Timestamp now) const;

    [[nodiscard]] Timestamp maturityTime(Timestamp submissionTime) const;

    [[nodiscard]] bool eligible(const Observation& state) const;

    void addIfEligible(Observation& state);

    void addAggregateContribution(Observation& state);

    void removeAggregateContribution(Observation& state);

    void advanceAggregateTo(Timestamp now);

    void prepareAggregateFor(Timestamp eventTime);

    void syncAggregateWindow();

    void rebuildAggregate(Timestamp now, double gracePeriod);

    std::size_t length_;
    std::map<OrderId, Observation> orders_;
    std::map<std::pair<Timestamp, OrderId>, OrderId> bySubmission_;
    std::map<std::pair<Timestamp, std::uint64_t>, std::pair<OrderId, OrderId>> recentTrades_;
    Timestamp latestEventTimestamp_{};
    bool aggregateInitialized_{};
    Timestamp aggregateTime_{};
    double aggregateGracePeriod_{1.0};
    std::optional<Timestamp> aggregateLowerBound_;
    std::map<LevelKey, LevelTotals> levels_;
    std::priority_queue<MaturityEntry, std::vector<MaturityEntry>, LaterMaturity> maturityQueue_;
};

}  // namespace lobex
