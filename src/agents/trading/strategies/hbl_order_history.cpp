#include "lobex/agents/trading/strategies/hbl_order_history.hpp"

namespace lobex {

void HblOrderHistory::accept(const OrderAccepted& event)
{
    if (length_ == 0 || event.type != OrderType::Limit || !event.price) return;
    latestEventTimestamp_ = std::max(latestEventTimestamp_, event.timestamp);
    prepareAggregateFor(event.timestamp);
    auto& order = orders_[event.orderId];
    if (order.acceptance) return;
    order.acceptance = event;
    bySubmission_.emplace(std::pair{event.timestamp, event.orderId}, event.orderId);
    syncAggregateWindow();
    addIfEligible(order);
}

void HblOrderHistory::trade(const Trade& event)
{
    if (length_ == 0 || event.quantity == 0) return;
    latestEventTimestamp_ = std::max(latestEventTimestamp_, event.timestamp);
    prepareAggregateFor(event.timestamp);
    for (const auto id : {event.buyOrderId, event.sellOrderId}) {
        auto& order = orders_[id];
        if (order.tradeIds.insert(event.tradeId).second) {
            removeAggregateContribution(order);
            order.filled += static_cast<long double>(event.quantity);
            addIfEligible(order);
        }
    }
    recentTrades_.emplace(std::pair{event.timestamp, event.tradeId},
        std::pair{event.buyOrderId, event.sellOrderId});
    while (recentTrades_.size() > length_) recentTrades_.erase(recentTrades_.begin());
    syncAggregateWindow();
    for (const auto id : {event.buyOrderId, event.sellOrderId}) addIfEligible(orders_.at(id));
}

void HblOrderHistory::cancel(const OrderCanceled& event)
{
    if (length_ != 0 && event.canceledQuantity != 0) {
        latestEventTimestamp_ = std::max(latestEventTimestamp_, event.timestamp);
        prepareAggregateFor(event.timestamp);
        auto& order = orders_[event.orderId];
        removeAggregateContribution(order);
        const auto position = std::upper_bound(order.cancellations.begin(), order.cancellations.end(),
            event.timestamp, [](Timestamp time, const auto& cancellation) {
                return time < cancellation.first;
            });
        order.cancellations.insert(position, {event.timestamp, event.canceledQuantity});
        addIfEligible(order);
    }
}

std::optional<Timestamp> HblOrderHistory::lowerBound() const
{
    if (length_ == 0 || recentTrades_.size() < length_) return std::nullopt;
    std::optional<Timestamp> lower;
    for (const auto& [key, ids] : recentTrades_) {
        for (const auto id : {ids.first, ids.second}) {
            const auto found = orders_.find(id);
            // Do not guess the window if a fill arrived before its acceptance.
            if (found == orders_.end() || !found->second.acceptance) return std::nullopt;
            const auto time = found->second.acceptance->timestamp;
            lower = lower ? std::min(*lower, time) : time;
        }
    }
    return lower;
}

HblOrderHistoryStorageStats HblOrderHistory::storageStats() const
{
    HblOrderHistoryStorageStats stats{orders_.size(), recentTrades_.size(), 0};
    for (const auto& [_, order] : orders_) stats.cancellations += order.cancellations.size();
    return stats;
}

}  // namespace lobex
