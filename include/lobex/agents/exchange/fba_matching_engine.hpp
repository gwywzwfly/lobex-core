#pragma once

#include "lobex/agents/exchange/limit_order_book.hpp"
#include "lobex/agents/exchange/matching_engine.hpp"
#include "lobex/messages/market_data.hpp"

#include <optional>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace lobex {

class FbaMatchingEngine final : public MatchingEngine {
public:

    [[nodiscard]] EngineType engineType() const override;
    void processOrder(Exchange& exchange, Order incoming) override;
    bool cancelPending(Exchange& exchange, OrderId orderId, AgentId agentId,
        UserRef userRef, Quantity remainingQuantity) override;
    std::optional<Order> extractPendingForReplace(
        Exchange& exchange, OrderId orderId, AgentId agentId) override;
    void onOrderRemoved(OrderId orderId) override;
    void onAdvance(Exchange& exchange) override;
    void onClose(Exchange& exchange) override;
    void runUntilIdle(Exchange& exchange) override;

private:
    struct ClearingResult {
        std::optional<Price> price;
        Quantity quantity{};
    };

    struct AllocatedOrder {
        Order order;
        Quantity quantity{};
    };

    struct PlannedMatch {
        std::size_t bid{};
        std::size_t ask{};
        Quantity quantity{};
    };

    [[nodiscard]] std::vector<PlannedMatch> planMatches(
        std::vector<AllocatedOrder>& bids, std::vector<AllocatedOrder>& asks, bool preventSelfMatch) const;

    [[nodiscard]] ClearingResult computeClearingPrice(const LimitOrderBook& book) const;
    [[nodiscard]] std::vector<AllocatedOrder> allocateSide(
        const LimitOrderBook& book, Side side, Price clearingPrice, Quantity clearingQuantity) const;
    [[nodiscard]] std::vector<AuctionCurvePoint> cumulativeCurve(const LimitOrderBook& book, Side side) const;
    [[nodiscard]] std::vector<AuctionCurvePoint> restingDepth(const LimitOrderBook& book, Side side) const;
    void runDueBatches(Exchange& exchange);
    void clearBatch(Exchange& exchange, const Symbol& symbol);
    void movePendingIntoBook(Exchange& exchange, const Symbol& symbol, Timestamp cutoff);

    std::unordered_map<Symbol, std::vector<Order>> pending_;
    std::unordered_map<OrderId, std::uint64_t> cohorts_;
    std::uint64_t batchNumber_{1};
    bool batchesExhausted_{};
};

}
