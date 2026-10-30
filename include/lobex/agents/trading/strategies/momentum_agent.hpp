#pragma once

#include "lobex/agents/trading/trading_agent.hpp"

#include <cstddef>
#include <deque>
#include <optional>
#include <string>

namespace lobex {

struct MomentumAgentConfig {
    Quantity minQuantity{1};
    Quantity maxQuantity{9};
    std::size_t shortWindow{20};
    std::size_t longWindow{50};
    Timestamp wakeInterval{100};
    double initialWakeMeanDelay{100.0};
};

class MomentumAgent : public TradingAgent {
public:
    MomentumAgent(AgentId id, std::string name, Symbol symbol, MomentumAgentConfig config = {},
        Cash startingCash = 10'000'000);

    [[nodiscard]] const MomentumAgentConfig& config() const { return config_; }
    [[nodiscard]] Quantity orderQuantity() const { return quantity_; }
    [[nodiscard]] std::size_t midpointObservationCount() const { return observationCount_; }
    [[nodiscard]] std::optional<long double> shortAverage() const { return shortAverage_; }
    [[nodiscard]] std::optional<long double> longAverage() const { return longAverage_; }

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onOrderEvent(const MarketId& marketId, const OrderEvent& event) override;
    void onMarketDataReceived(const MarketData& data) override;

private:
    enum class State { Idle, Canceling };

    void continueDecision();
    void evaluate(const MarketData& data);

    Symbol symbol_;
    MomentumAgentConfig config_;
    MarketId marketId_;
    Quantity quantity_{};
    State state_{State::Idle};
    std::optional<Timestamp> lastWakeTime_;
    std::optional<MarketData> latestMarketData_;
    std::deque<long double> midpoints_;
    std::size_t observationCount_{};
    std::optional<long double> shortAverage_;
    std::optional<long double> longAverage_;
};

}
