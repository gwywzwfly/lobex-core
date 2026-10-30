#pragma once

#include "lobex/agents/trading/trading_agent.hpp"

namespace lobex {

struct OrderBookImbalanceConfig {
    std::size_t depthLevels{10};
    double entryThreshold{0.17};
    double trailDistance{0.085};
    Quantity targetQuantity{100};
    Timestamp marketDataFrequency{1};
    Timestamp startDelay{1};
};


class OrderBookImbalanceAgent : public TradingAgent {
public:
    OrderBookImbalanceAgent(AgentId id, std::string name, Symbol symbol,
        OrderBookImbalanceConfig config = {}, Cash startingCash = 1000000);

    [[nodiscard]] const OrderBookImbalanceConfig& config() const { return config_; }
    [[nodiscard]] Position targetPosition() const { return targetPosition_; }
    [[nodiscard]] std::optional<double> lastBidFraction() const { return lastBidFraction_; }
    [[nodiscard]] std::optional<double> trailingStop() const { return trailingStop_; }

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onOrderEvent(const MarketId& marketId, const OrderEvent& event) override;

private:
    void requestFreshDepth();
    void updateTarget(double bidFraction);
    [[nodiscard]] std::optional<Price> requiredPrice(const MarketData& data, Side side, Quantity quantity) const;

    Symbol symbol_;
    OrderBookImbalanceConfig config_;
    Position targetPosition_{};
    Position trailingSide_{};
    bool exiting_{};
    bool subscribed_{};
    bool cancelRequested_{};
    std::uint64_t nextRequestId_{1};
    std::optional<std::uint64_t> pendingRequestId_;
    std::optional<Timestamp> lastReceivedTimestamp_;
    std::optional<Timestamp> lastDecisionTimestamp_;
    std::optional<double> lastBidFraction_;
    std::optional<double> trailingStop_;
};

}
