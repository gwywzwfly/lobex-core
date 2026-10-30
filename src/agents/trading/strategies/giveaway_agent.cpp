#include "lobex/agents/trading/strategies/giveaway_agent.hpp"

#include <utility>

namespace lobex {

GiveawayAgent::GiveawayAgent(
    AgentId id,
    std::string name,
    Symbol symbol,
    std::unique_ptr<AgentValuation> agentValuation,
    Quantity maxQuantity,
    WakeScheduleConfig wakeSchedule,
    Quantity minQuantity)
    : ZeroIntelligenceAgent(id, std::move(name), std::move(symbol), std::move(agentValuation),
          maxQuantity, wakeSchedule, SurplusRange{.min = 0, .max = 0}, minQuantity, "GiveawayAgent")
{
}

}
