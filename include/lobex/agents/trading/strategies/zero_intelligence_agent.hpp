#pragma once

#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"

#include <string>

namespace lobex {

struct SurplusRange {
    Surplus min{0};
    Surplus max{500};
};

class ZeroIntelligenceAgent : public TradingAgent {
public:
    ZeroIntelligenceAgent(
        AgentId id,
        std::string name,
        Symbol symbol,
        std::unique_ptr<AgentValuation> agentValuation,
        Quantity maxQuantity = 10,
        WakeScheduleConfig wakeSchedule = WakeScheduleConfig{},
        SurplusRange surplusRange = SurplusRange{},
        Quantity minQuantity = 1);

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;

protected:
    ZeroIntelligenceAgent(
        AgentId id,
        std::string name,
        Symbol symbol,
        std::unique_ptr<AgentValuation> agentValuation,
        Quantity maxQuantity,
        WakeScheduleConfig wakeSchedule,
        SurplusRange surplusRange,
        Quantity minQuantity,
        std::string type);

private:
    Symbol symbol_;
    Quantity maxQuantity_{};
    Quantity minQuantity_{1};
    SurplusRange surplusRange_;
};
}
