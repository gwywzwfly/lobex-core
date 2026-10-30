#pragma once

#include "lobex/agents/trading/trading_agent.hpp"

#include <optional>
#include <string>

namespace lobex {

enum class NoiseQuoteSource { LocalBbo, SipNbbo };

struct NoiseAgentConfig {
    Quantity minQuantity{20};
    Quantity maxQuantity{49};
    NoiseQuoteSource quoteSource{NoiseQuoteSource::LocalBbo};
    std::optional<AgentId> sipAgentId;
    MarketId nbboMarketId{"NBBO"};

    std::optional<Timestamp> activationTime;
};

class NoiseAgent : public TradingAgent {
public:
    NoiseAgent(AgentId id, std::string name, Symbol symbol, NoiseAgentConfig config = {}, Cash startingCash = 10000000);
    [[nodiscard]] const NoiseAgentConfig& config() const { return config_; }
    [[nodiscard]] Quantity orderQuantity() const { return quantity_; }
    [[nodiscard]] std::optional<Timestamp> activationTime() const { return activationTime_; }
    [[nodiscard]] bool hasActivated() const { return activated_; }
    [[nodiscard]] std::optional<Side> chosenSide() const { return side_; }
    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;

private:
    enum class State { Waiting, AwaitingSpread, Done };
    void submitAtQuote(const MarketData* data);

    Symbol symbol_;
    NoiseAgentConfig config_;
    Quantity quantity_{};
    std::optional<Timestamp> activationTime_;
    bool activated_{};
    State state_{State::Waiting};
    Timestamp requestTime_{};
    std::optional<Side> side_;
    std::optional<MarketData> nbbo_;
};

}
