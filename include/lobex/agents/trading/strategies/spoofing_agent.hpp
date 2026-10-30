#pragma once

#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"
#include "lobex/agents/trading/strategies/detail/spoof_quote_ledger.hpp"

#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lobex {

struct SpoofingPeriodConfig {
    std::optional<Timestamp> startTime;
    std::optional<Timestamp> endTime;
};

struct SpoofingAgentConfig {
    AgentId id{};
    std::string name{"spoofing-agent"};
    Symbol symbol;
    MarketId spoofMarketId;
    MarketId executionMarketId;
    Quantity spoofQuantity{160};
    Side desiredSide{Side::Sell};
    Quantity desiredOrderQuantity{1};

    Price minimumGenuinePriceOffset{1};
    Price spoofTickOffset{1};
    std::optional<SpoofingPeriodConfig> spoofingPeriod{SpoofingPeriodConfig{}};

    std::size_t maxDesiredOrders{};
    WakeScheduleConfig wakeSchedule{.minDelay = 1, .maxDelay = 3};
};

struct SpoofingAgentStats {
    std::size_t tradingWakes{};
    std::size_t desiredOrderSubmissions{};
    std::size_t desiredExecutions{};
    std::size_t spoofSubmissions{};
    std::size_t spoofExecutions{};
};

class SpoofingAgent : public TradingAgent {
public:
    explicit SpoofingAgent(SpoofingAgentConfig config);

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onOrderEvent(const MarketId& marketId, const OrderEvent& event) override;

    [[nodiscard]] const SpoofingAgentConfig& config() const;
    [[nodiscard]] const SpoofingAgentStats& stats() const;
    [[nodiscard]] bool isSpoofOrder(const MarketId& marketId, UserRef userRef) const;
    [[nodiscard]] bool isDesiredOrder(const MarketId& marketId, UserRef userRef) const;
    [[nodiscard]] bool spoofExecuted(const MarketId& marketId, UserRef userRef) const;
    [[nodiscard]] bool isSpoofOrder(UserRef userRef) const;
    [[nodiscard]] bool isDesiredOrder(UserRef userRef) const;
    [[nodiscard]] bool spoofExecuted(UserRef userRef) const;

protected:
    [[nodiscard]] std::optional<Price> surplusUnitValue(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Price limitPrice,
        Timestamp timestamp) const override;

private:
    struct OrderKey {
        MarketId marketId;
        UserRef userRef{};

        [[nodiscard]] bool operator==(const OrderKey&) const = default;
    };

    struct OrderKeyHash {
        [[nodiscard]] std::size_t operator()(const OrderKey& key) const;
    };

    using Snapshot = MarketData;

    struct DesiredPlan {
        Price price{};
        Price unitValue{};
    };

    struct SpoofPlan {
        Side side{};
        Price price{};
        Price quoteAnchor{};
    };

    struct PendingSpoof {
        MarketId marketId;
        Side side{};
        Price price{};
        Price quoteAnchor{};
        bool cancelOnAccept{};
    };

    struct ActiveSpoof {
        OrderId orderId{};
        Side side{};
        Price price{};
        Price quoteAnchor{};
    };

    struct PendingDesiredOrder {
        MarketId marketId;
        std::uint64_t cycle{};
    };

    void cancelActiveSpoofs();
    void cancelUnsafeSpoofs(const Snapshot& snapshot);
    void requestOpportunityData();
    void evaluateOpportunity(bool newDecision = false);
    void observeCycleValues(Timestamp timestamp);
    [[nodiscard]] std::optional<DesiredPlan> desiredPlan() const;
    [[nodiscard]] std::optional<SpoofPlan> spoofPlan() const;
    [[nodiscard]] bool hasActiveDesiredInterest() const;
    [[nodiscard]] bool hasLiveDesiredOrder() const;
    void maybePostDesiredOrder(const DesiredPlan& plan);
    void maybePlaceOrRefreshSpoof(const SpoofPlan& plan);
    [[nodiscard]] bool spoofingActive(Timestamp timestamp) const;
    void scheduleTradingWake(Timestamp timestamp, bool initial = false);
    void ensureConfiguredMarkets();

    SpoofingAgentConfig config_;
    SpoofingAgentStats stats_;
    std::uint64_t nextRequestId_{1};
    std::uint64_t tradingCycle_{};
    std::optional<Timestamp> nextTradingWake_;
    std::optional<Price> desiredUnitValue_;
    std::unordered_map<std::uint64_t, MarketId> pendingMarketDataRequests_;
    std::unordered_map<MarketId, Snapshot> venueSnapshots_;

    detail::SpoofQuoteLedger spoofQuoteLedger_;
    std::unordered_map<UserRef, PendingSpoof> pendingSpoofByRef_;
    std::unordered_map<UserRef, PendingDesiredOrder> pendingDesiredOrderByRef_;
    std::unordered_set<OrderKey, OrderKeyHash> activeDesiredOrders_;
    std::unordered_map<OrderKey, ActiveSpoof, OrderKeyHash> activeSpoofs_;
    std::unordered_map<MarketId, Price> lastSpoofAnchorByMarket_;
    std::unordered_set<OrderKey, OrderKeyHash> spoofOrders_;
    std::unordered_set<OrderKey, OrderKeyHash> desiredOrders_;
    std::size_t acceptedDesiredOrders_{};
    std::unordered_set<OrderKey, OrderKeyHash> executedDesiredOrders_;
    std::unordered_set<OrderKey, OrderKeyHash> executedSpoofs_;
};

}
