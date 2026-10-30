#pragma once

#include "lobex/agents/trading/strategies/zero_intelligence_agent.hpp"

namespace lobex {

class GiveawayAgent final : public ZeroIntelligenceAgent {
public:
    GiveawayAgent(
        AgentId id,
        std::string name,
        Symbol symbol,
        std::unique_ptr<AgentValuation> agentValuation,
        Quantity maxQuantity = 10,
        WakeScheduleConfig wakeSchedule = WakeScheduleConfig{},
        Quantity minQuantity = 1);
};

}
