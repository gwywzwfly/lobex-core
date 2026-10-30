#pragma once

#include "lobex/agents/trading/strategies/hbl_order_history.hpp"
#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"

#include <map>
#include <optional>
#include <string>

namespace lobex {

struct HblFallbackSurplusRangeConfig {
    Surplus alphaMin{0};
    Surplus alphaMax{500};
};

class HeuristicBeliefLearningAgent : public TradingAgent {
public:


    HeuristicBeliefLearningAgent(
        AgentId id,
        std::string name,
        Symbol symbol,
        std::unique_ptr<AgentValuation> agentValuation,
        Quantity quantity = 10,
        std::size_t historyLength = 5,
        Position inventoryLimit = 100,
        WakeScheduleConfig wakeSchedule = WakeScheduleConfig{},
        HblFallbackSurplusRangeConfig surplusRange = HblFallbackSurplusRangeConfig{},
        HblBeliefWeighting beliefWeighting = HblBeliefWeighting::Quantity);

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onOrderHistory(const OrderHistoryMessage& message) override;

protected:
    [[nodiscard]] std::optional<Price> surplusUnitValue(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Price limitPrice,
        Timestamp timestamp) const override;

private:
    [[nodiscard]] Side chooseSide(const Symbol& symbol);
    [[nodiscard]] std::optional<Price> orderHistoryPrice(
        Side side, Price valuation, const MarketData& data);

    Symbol symbol_;
    Quantity quantity_{};
    std::size_t historyLength_{};
    Position inventoryLimit_{};
    HblFallbackSurplusRangeConfig surplusRange_;
    HblBeliefWeighting beliefWeighting_;
    std::map<MarketId, HblOrderHistory> histories_;
    double rejectionGracePeriod_{1.0};
    std::uint64_t nextRequestId_{1};
    std::optional<std::uint64_t> pendingRequestId_;
    MarketId pendingMarketId_;
};


}
