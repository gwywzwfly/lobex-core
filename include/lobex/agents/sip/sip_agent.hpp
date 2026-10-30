#pragma once

#include "lobex/agents/base_agent.hpp"

#include <map>
#include <optional>
#include <vector>

namespace lobex {

struct SipAgentConfig {
    MarketId nbboMarketId{"NBBO"};
    std::vector<Symbol> symbols;
    Timestamp nbboComputationDelay{};
};

class SipAgent final : public BaseAgent {
public:
    SipAgent(AgentId id, std::string name, SipAgentConfig config);

    [[nodiscard]] const MarketId& nbboMarketId() const;
    [[nodiscard]] const SipAgentConfig& config() const;
    [[nodiscard]] std::optional<MarketData> nbbo(const Symbol& symbol) const;

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketData(const MarketData& data) override;

protected:
    void onMessage(const Message& message) override;

private:
    void scheduleNbboPublication(const Symbol& symbol);
    void publishNbbo(MarketData data, std::vector<MarketData> venueQuotes);
    [[nodiscard]] std::optional<MarketData> computeNbbo(const Symbol& symbol) const;
    [[nodiscard]] std::vector<MarketData> venueQuotes(const Symbol& symbol) const;

    struct Subscription {
        Timestamp frequency{};
        std::optional<Timestamp> lastSent;
    };

    SipAgentConfig config_;
    std::map<Symbol, std::map<MarketId, MarketData>> venueData_;

    std::map<Symbol, NbboUpdateMessage> nbboBySymbol_;
    std::map<AgentId, std::map<Symbol, Subscription>> subscribers_;
};

}
