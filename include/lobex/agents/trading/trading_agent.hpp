#pragma once

#include "lobex/agents/base_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"
#include "lobex/agents/trading/valuation/agent_valuation.hpp"
#include "lobex/agents/trading/market_data_book.hpp"
#include "lobex/kernel/simulation_data_sink.hpp"

#include <optional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace lobex {

class Oracle;

struct OpenOrder {
    UserRef userRef{};
    OrderId orderId{};
    MarketId marketId;
    Symbol symbol;
    Side side{};
    Quantity quantity{};
    std::optional<Price> price;
    TimeInForce tif{TimeInForce::Day};
    RoutingInstruction routing{RoutingInstruction::DoNotRoute};
    std::optional<Price> accountingUnitValue;
    OrderType type{OrderType::Limit};
    IntermarketSweepEligibility intermarketSweepEligibility{
        IntermarketSweepEligibility::NotEligible};
};

struct TradingRiskLimits {
    bool enforceCash{};
    bool allowShort{true};
    std::optional<Quantity> maxOrderQuantity;
    std::optional<Position> maxLongPosition;
    std::optional<Position> maxShortPosition;
};

struct PortfolioValuation {
    Cash cashChange{};
    Cash inventoryValue{};
    Cash markedValue{};
    Cash markedPnl{};
    Cash privateInventoryValue{};
    Cash economicValue{};
    Cash economicSurplus{};
};

class TradingAgent : public BaseAgent {
public:
    TradingAgent(AgentId id, std::string name, std::string type, Cash startingCash = 10000000);


    void setTradingMarkets(std::vector<MarketId> markets);
    void setSubscribedMarkets(std::vector<MarketId> markets);
    [[nodiscard]] const std::vector<MarketId>& tradingMarkets() const;
    [[nodiscard]] const std::vector<MarketId>& subscribedMarkets() const;
    [[nodiscard]] bool tradesOn(const MarketId& marketId) const;
    [[nodiscard]] bool observes(const MarketId& marketId) const;
    void setDefaultRoutingInstruction(RoutingInstruction instruction);
    [[nodiscard]] RoutingInstruction defaultRoutingInstruction() const;

    [[nodiscard]] Cash cash() const;
    [[nodiscard]] Cash startingCash() const;
    [[nodiscard]] Position holdings(const Symbol& symbol) const;
    [[nodiscard]] std::size_t openOrderCount() const;
    [[nodiscard]] std::size_t pendingOrderCount() const;
    [[nodiscard]] std::optional<OpenOrder> openOrder(const MarketId& marketId, UserRef userRef) const;
    [[nodiscard]] std::optional<Price> lastTrade(const MarketId& marketId, const Symbol& symbol) const;
    [[nodiscard]] const std::vector<DepthLevel>& knownBids(const MarketId& marketId, const Symbol& symbol) const;
    [[nodiscard]] const std::vector<DepthLevel>& knownAsks(const MarketId& marketId, const Symbol& symbol) const;
    [[nodiscard]] const TradingRiskLimits& riskLimits() const;
    [[nodiscard]] bool canPlaceLimitOrder(const Symbol& symbol, Side side, Quantity quantity, Price price) const;
    [[nodiscard]] Cash realizedCashPnl() const;
    [[nodiscard]] Cash markedToMarket(const Symbol& symbol, Price markPrice) const;
    [[nodiscard]] Cash pnlMarkedTo(const Symbol& symbol, Price markPrice) const;
    [[nodiscard]] Cash privateInventoryValue(const Symbol& symbol) const;


    [[nodiscard]] PortfolioValuation valuePortfolio(Position inventory, Cash cash, Price markPrice) const;
    [[nodiscard]] Cash economicSurplusMarkedTo(const Symbol& symbol, Price markPrice) const;

    [[nodiscard]] Cash executionSurplus(const Symbol& symbol) const;
    [[nodiscard]] Cash totalExecutionSurplus() const;
    [[nodiscard]] TraderPnlSnapshot pnlSnapshot(const Symbol& symbol, Price markPrice) const;

    void reportState(const Symbol& symbol, const std::string& reason);
    [[nodiscard]] std::optional<MarketMark> marketMark(const Symbol& symbol) const;
    [[nodiscard]] Cash netAssetValue(const std::unordered_map<Symbol, Price>& marks) const;
    [[nodiscard]] Cash netAssetPnl(const std::unordered_map<Symbol, Price>& marks) const;

    void setRiskLimits(TradingRiskLimits limits);


    void setOrderCancelDelay(Timestamp delay);
    [[nodiscard]] Timestamp orderCancelDelay() const;
    void setValuation(std::unique_ptr<AgentValuation> valuation);
    [[nodiscard]] AgentValuation* valuation() noexcept;
    [[nodiscard]] const AgentValuation* valuation() const noexcept;

    void setWakeModel(std::unique_ptr<WakeModel> model);
    [[nodiscard]] WakeModel* wakeModel() noexcept;
    [[nodiscard]] const WakeModel* wakeModel() const noexcept;
    void onSimulationStarting(Timestamp startTime) override;

    UserRef placeLimitOrder(
        const MarketId& marketId,
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Price price,
        TimeInForce tif = TimeInForce::Day,
        std::optional<Price> accountingUnitValue = std::nullopt,
        std::optional<RoutingInstruction> routing = std::nullopt,
        IntermarketSweepEligibility intermarketSweepEligibility =
            IntermarketSweepEligibility::NotEligible);

    UserRef placeMarketOrder(const MarketId& marketId, const Symbol& symbol, Side side, Quantity quantity,
        TimeInForce tif = TimeInForce::ImmediateOrCancel,
        std::optional<Price> accountingUnitValue = std::nullopt,
        std::optional<RoutingInstruction> routing = std::nullopt,
        IntermarketSweepEligibility intermarketSweepEligibility =
            IntermarketSweepEligibility::NotEligible);
    void cancelAllOrders();
    bool cancelOrder(const MarketId& marketId, UserRef userRef, Quantity remainingQuantity = 0);
    UserRef replaceOrder(const MarketId& marketId, UserRef originalUserRef, Quantity quantity, Price price,
        TimeInForce tif = TimeInForce::Day, std::optional<Price> accountingUnitValue = std::nullopt);
    bool requestMarketData(const MarketId& marketId, const Symbol& symbol, std::uint64_t requestId, std::size_t depthLevels = 1);
    bool subscribeMarketData(const MarketId& marketId, const Symbol& symbol, std::size_t depthLevels = 1, Timestamp frequency = 0);
    bool unsubscribeMarketData(const MarketId& marketId, const Symbol& symbol);
    bool subscribeMarketDataFeed(const MarketId& marketId, const Symbol& symbol,
        MarketDataFeedType feedType, std::size_t depthLevels = 1,
        bool sendInitialSnapshot = true, Timestamp frequency = 0);
    bool unsubscribeMarketDataFeed(
        const MarketId& marketId, const Symbol& symbol, MarketDataFeedType feedType);
    bool subscribeSipMarketData(AgentId sipAgentId, const Symbol& symbol,
        Timestamp frequency = 0, const MarketId& expectedNbboMarketId = {});
    bool unsubscribeSipMarketData(AgentId sipAgentId, const Symbol& symbol);
    void onMarketEvent(const MarketId& marketId, const OrderEvent& event) final;
    void onMarketData(const MarketData& data) final;
    void onMarketDataMutation(const MarketDataIncrementalMessage& message) final;
    void onDepthUpdate(const DepthUpdateMessage& message) final;
    void onTradePrint(const TradePrintMessage& message) final;
    void onVenueBbo(const VenueBboUpdateMessage& message) final;

protected:
    [[nodiscard]] WakeContext wakeContext(Timestamp timestamp) const;

    std::optional<Timestamp> scheduleInitialWake(Timestamp timestamp, Timestamp minimumDelay = 0);
    std::optional<Timestamp> scheduleNextWake(Timestamp timestamp, Timestamp minimumDelay = 0);
    void onMessage(const Message& message) final;

    [[nodiscard]] const MarketId& singleTradingMarket() const;
    virtual void onOrderEvent(const MarketId& marketId, const OrderEvent& event);
    virtual void onMarketDataReceived(const MarketData& data);
    virtual void onMarketDataMutationReceived(const MarketDataIncrementalMessage& message);
    virtual void onTradeReceived(const TradePrintMessage& message);
    virtual void onVenueBboReceived(const VenueBboUpdateMessage& message);
    [[nodiscard]] Oracle& oracle() const;
    void requireSymbol(const Symbol& symbol) const;
    [[nodiscard]] Price observeFundamentalValue(const Symbol& symbol, Timestamp timestamp);
    [[nodiscard]] virtual std::optional<Price> surplusUnitValue(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Price limitPrice,
        Timestamp timestamp) const;
    [[nodiscard]] std::optional<Price> economicSurplusUnitValue(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Timestamp timestamp) const;
    [[nodiscard]] Price observedEconomicUnitValue(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Timestamp timestamp);
    [[nodiscard]] Cash privateValueForTrade(const Symbol& symbol, Side side, Quantity quantity) const;
    [[nodiscard]] Cash privateValueAtPosition(Position position) const;

private:
    std::optional<Timestamp> scheduleModelWake(Timestamp timestamp, bool initial, Timestamp minimumDelay);
    struct OrderKey {
        MarketId marketId;
        UserRef userRef{};

        [[nodiscard]] bool operator==(const OrderKey& other) const;
    };

    struct OrderKeyHash {
        [[nodiscard]] std::size_t operator()(const OrderKey& key) const;
    };

    struct PendingOrder {
        OpenOrder order;
        std::optional<OrderKey> replaces;
        bool cancelOnAccept{};
        std::optional<Timestamp> cancelAt;
    };

    [[nodiscard]] bool canPlaceOrderExcluding(const Symbol& symbol, Side side, Quantity quantity,
        std::optional<Price> price, std::optional<OrderKey> excludedOrder) const;

    [[nodiscard]] bool canPlaceLimitOrderExcluding(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Price price,
        std::optional<OrderKey> excludedOrder) const;
    void updateOrderState(const MarketId& marketId, const OrderEvent& event);
    [[nodiscard]] std::optional<Timestamp> cancellationDeadline(TimeInForce tif) const;
    void handleExecution(const MarketId& marketId, const OrderExecuted& execution);

    Cash startingCash_{};
    std::vector<MarketId> tradingMarkets_;
    std::vector<MarketId> subscribedMarkets_;
    bool marketsStarted_{};
    RoutingInstruction defaultRoutingInstruction_{RoutingInstruction::DoNotRoute};
    Cash cash_{};
    TradingRiskLimits riskLimits_;
    Timestamp orderCancelDelay_{};
    UserRef nextUserRef_{1};
    std::unordered_map<Symbol, Position> holdings_;
    std::unordered_map<OrderKey, OpenOrder, OrderKeyHash> openOrders_;
    std::unordered_map<Symbol, MarketMark> marketMarks_;
    struct MarketDataState {
        MarketDataBook book;
        MarketData delivered;
        std::optional<std::size_t> subscribedDepth;
        std::optional<Price> lastTrade;
    };
    std::map<std::pair<MarketId, Symbol>, MarketDataState> marketData_;

    std::unordered_map<Symbol, Cash> executionSurplus_;
    std::unordered_map<UserRef, PendingOrder> pendingOrders_;
    std::unique_ptr<AgentValuation> valuation_;
    std::unique_ptr<WakeModel> wakeModel_;
    Timestamp wakeStartTime_{};
};

}
