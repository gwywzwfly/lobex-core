#pragma once

#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"

#include <optional>
#include <string>

namespace lobex {

struct ValueAgentConfig {
    Quantity minQuantity{20};
    Quantity maxQuantity{49};
    double aggressionProbability{0.1};
    std::uint64_t depthSpread{2};
    WakeScheduleConfig wakeSchedule{.model = WakeModelType::ExponentialDelay,
        .initialMaxDelay = 99, .meanDelay = 200};
};

class ValueAgent : public TradingAgent {
public:
    ValueAgent(AgentId id, std::string name, Symbol symbol, ValueAgentConfig config = {}, Cash startingCash = 100000);
    [[nodiscard]] const ValueAgentConfig& config() const { return config_; }
    [[nodiscard]] Quantity orderQuantity() const { return quantity_; }
    [[nodiscard]] std::optional<Price> lastValuation() const { return lastValuation_; }
    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onOrderEvent(const MarketId& marketId, const OrderEvent& event) override;

private:
    enum class State { Idle, Canceling, AwaitingSpread };
    void requestSpreadWhenReady();

    Symbol symbol_;
    ValueAgentConfig config_;
    Quantity quantity_{};
    State state_{State::Idle};
    std::uint64_t nextRequestId_{1};
    std::optional<std::uint64_t> pendingRequestId_;
    Timestamp requestTime_{};
    std::optional<Timestamp> lastWakeTime_;
    std::optional<Price> lastValuation_;
};

}
