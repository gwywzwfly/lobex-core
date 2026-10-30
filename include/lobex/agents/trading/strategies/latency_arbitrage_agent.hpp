#pragma once

#include "lobex/agents/trading/trading_agent.hpp"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace lobex {

struct LatencyArbitrageAgentConfig {
    AgentId id{};
    std::string name{"latency-arbitrager"};
    Symbol symbol;
    Quantity maxOrderQuantity{100};
    double alpha{};
    double protectedSpreadFraction{};
    double limitPriceBias{};
    Timestamp routeDelay{};
    Timestamp quoteSafeDelay{1};
    std::size_t depthLevels{1};
    Timestamp marketDataFrequency{};
    bool subscribeLocalBbo{true};
    Price maxTargetPrice{};
};

struct LatencyArbitrageAgentStats {
    std::size_t opportunitiesObserved{};
    std::size_t submittedPairs{};
    std::size_t buyLegExecutions{};
    std::size_t sellLegExecutions{};
};

class LatencyArbitrageAgent final : public TradingAgent {
public:
    explicit LatencyArbitrageAgent(LatencyArbitrageAgentConfig config);

    [[nodiscard]] const LatencyArbitrageAgentConfig& config() const;
    [[nodiscard]] const LatencyArbitrageAgentStats& stats() const;

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onOrderEvent(const MarketId& marketId, const OrderEvent& event) override;

private:
    struct Opportunity {
        MarketId askMarket;
        MarketId bidMarket;
        Price buyLimit{};
        Price sellLimit{};
        Quantity quantity{};
    };

    struct LegKey {
        MarketId marketId;
        UserRef userRef{};

        [[nodiscard]] bool operator==(const LegKey& other) const;
    };

    struct LegKeyHash {
        [[nodiscard]] std::size_t operator()(const LegKey& key) const;
    };

    [[nodiscard]] std::optional<Opportunity> findOpportunity();
    [[nodiscard]] bool quoteSideSafe(const MarketData& data, Side side) const;
    void evaluate();
    void submitPair(const Opportunity& opportunity);
    void clearInFlightIfResolved();
    void rememberSafeTimes(const Opportunity& opportunity);
    void ensureConfiguredMarkets();

    LatencyArbitrageAgentConfig config_;
    std::unordered_map<MarketId, MarketData> venueData_;
    std::unordered_map<MarketId, Timestamp> safeBidUntil_;
    std::unordered_map<MarketId, Timestamp> safeAskUntil_;
    std::unordered_map<UserRef, Side> pendingByUserRef_;
    std::unordered_map<LegKey, Side, LegKeyHash> liveLegs_;
    LatencyArbitrageAgentStats stats_;
    bool inFlight_{};
};

}
