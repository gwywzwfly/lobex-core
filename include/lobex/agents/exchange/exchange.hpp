#pragma once

#include "lobex/agents/exchange/limit_order_book.hpp"
#include "lobex/agents/exchange/exchange_history_store.hpp"
#include "lobex/agents/exchange/venue_access_registry.hpp"
#include "lobex/messages/order_events.hpp"
#include "lobex/messages/market_data.hpp"
#include "lobex/agents/base_agent.hpp"

#include <memory>
#include <deque>
#include <limits>
#include <optional>
#include <random>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace lobex {

class CdaMatchingEngine;
class ExchangeMessageHandler;
class FbaMatchingEngine;
class MarketDataPublisher;
class MatchingEngine;
class MarketOrchestrator;
class OrderRouter;

struct ExchangeRoutingConfig {
    bool enabled{};
    AgentId sipAgentId{};
    Timestamp nbboFrequency{};
};

struct ExchangeConfig {
    EngineType engine{EngineType::ContinuousDoubleAuction};
    Symbols symbols;
    std::size_t expectedOrders{1024};
    Timestamp batchInterval{10};
    BatchIntervalMode batchIntervalMode{BatchIntervalMode::Fixed};
    Timestamp minBatchInterval{0};
    Timestamp maxBatchInterval{0};
    std::uint64_t batchIntervalSeed{1};
    Timestamp marketOpen{0};
    Timestamp marketClose{std::numeric_limits<Timestamp>::max()};
    ExchangeSessionState initialSession{ExchangeSessionState::Open};
    bool rejectUnknownSymbols{true};
    bool selfMatchPrevention{true};
    Timestamp computationDelay{0};
    Timestamp fbaComputationDelay{0};
    ExchangeRoutingConfig routing;
    ExchangeHistoryConfig history;
};

struct MarketVenueConfig {
    MarketId id;
    AgentId exchangeId{};
    ExchangeConfig exchange;
};

class Exchange final : public BaseAgent {
public:
    explicit Exchange(ExchangeConfig config);
    explicit Exchange(MarketVenueConfig config);
    ~Exchange() override;

    [[nodiscard]] const MarketId& marketId() const;
    [[nodiscard]] MatchingEngine& matchingEngine();
    [[nodiscard]] const MatchingEngine& matchingEngine() const;
    [[nodiscard]] bool admitParticipant(AgentId participant, VenuePermissions permissions);
    void disconnectParticipant(AgentId participant);
    [[nodiscard]] const VenueAccessRegistry& venueAccess() const;
    [[nodiscard]] ExchangeMessageHandler& messageHandler();
    [[nodiscard]] const ExchangeMessageHandler& messageHandler() const;
    [[nodiscard]] MarketDataPublisher& marketDataPublisher();
    [[nodiscard]] const MarketDataPublisher& marketDataPublisher() const;
    [[nodiscard]] OrderRouter& orderRouter();
    [[nodiscard]] const OrderRouter& orderRouter() const;
    [[nodiscard]] EngineType engineType() const;
    [[nodiscard]] ExchangeSessionState sessionState() const;
    [[nodiscard]] Timestamp now() const;
    [[nodiscard]] Timestamp nextBatchTime() const;
    [[nodiscard]] Timestamp marketClose() const;
    [[nodiscard]] Timestamp computationDelay() const override;
    [[nodiscard]] const std::vector<OrderEvent>& events() const;
    [[nodiscard]] const std::vector<Trade>& trades() const;
    [[nodiscard]] const std::vector<BatchAuctionReport>& batchAuctionReports() const;
    [[nodiscard]] std::uint64_t totalEventCount() const;
    [[nodiscard]] std::uint64_t totalTradeCount() const;
    [[nodiscard]] const LimitOrderBook& book(const Symbol& symbol) const;
    [[nodiscard]] std::optional<BestBookLevel> bestBid(const Symbol& symbol) const;
    [[nodiscard]] std::optional<BestBookLevel> bestAsk(const Symbol& symbol) const;
    [[nodiscard]] std::vector<DepthLevel> depth(const Symbol& symbol, Side side, std::size_t maxLevels) const;
    [[nodiscard]] std::optional<Price> lastTradePrice(const Symbol& symbol) const;
    void reportBookSnapshot(const Symbol& symbol, std::size_t depthLevels);

    OrderId submit(NewOrderRequest request);
    void cancel(CancelRequest request);
    OrderId replace(ReplaceOrderRequest request);

    void advanceTo(Timestamp timestamp);
    void runUntilIdle();
    void open();
    void halt();
    void resume();
    void close();
    void scheduleThrough(Timestamp horizon);
    void scheduleBatchClear(Timestamp timestamp);
    void dispatchPendingEvents();
    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;

protected:
    void onMessage(const Message& message) override;

private:
    friend class CdaMatchingEngine;
    friend class ExchangeMessageHandler;
    friend class FbaMatchingEngine;
    friend class MarketDataPublisher;
    friend class MarketOrchestrator;
    friend class OrderRouter;

    [[nodiscard]] bool isKnownSymbol(const Symbol& symbol) const;
    [[nodiscard]] LimitOrderBook& mutableBook(const Symbol& symbol);
    [[nodiscard]] const LimitOrderBook* findBook(const Symbol& symbol) const;
    [[nodiscard]] OrderId nextOrderId();
    [[nodiscard]] static bool crosses(Side incomingSide, Price incomingPrice, Price restingPrice);
    [[nodiscard]] Timestamp sampleBatchInterval();
    void resetBatchClock(Timestamp anchor);
    void notifySessionChanged();
    void scheduleNextBatch();
    [[nodiscard]] bool acceptsOrders() const;
    [[nodiscard]] RejectReason inactiveRejectReason() const;
    [[nodiscard]] std::optional<RejectReason> validate(const NewOrderRequest& request) const;
    [[nodiscard]] OrderId acceptRoutedParent(const NewOrderRequest& request);
    void processAcceptedRoutedParent(OrderId orderId, NewOrderRequest request);

    void refreshSession();
    void execute(const Symbol& symbol, Order& aggressor, const Order& resting, Price price, LiquidityFlag aggressorFlag);
    void cancelIocRemainders(const Symbol& symbol);
    [[nodiscard]] std::optional<OrderId> resolveClientOrder(AgentId agentId, UserRef userRef) const;
    void bindClientOrder(AgentId agentId, UserRef userRef, OrderId orderId);
    bool cancelResting(OrderId orderId, AgentId agentId, UserRef userRef, Quantity remainingQuantity);
    [[nodiscard]] std::optional<Order> extractRestingForReplace(OrderId orderId, AgentId agentId);
    void recordBookMutation(const Symbol& symbol, BookMutation mutation);
    void recordMarketDataMutation(const MarketDataHeader& header, const BookMutation& mutation);
    void recordTrade(Trade trade);
    void recordBatchAuction(BatchAuctionReport report);
    void advanceStandaloneBatchClock();
    void releaseStandaloneReports();
    void push(OrderEvent event);

    MarketId marketId_;
    ExchangeConfig config_;
    std::unique_ptr<MatchingEngine> matchingEngine_;
    std::unique_ptr<MarketDataPublisher> marketDataPublisher_;
    std::unique_ptr<OrderRouter> orderRouter_;
    VenueAccessRegistry venueAccess_;
    std::unique_ptr<ExchangeMessageHandler> messageHandler_;
    Timestamp now_{};
    Timestamp nextBatchTime_{};
    OrderId nextOrderId_{1};
    Sequence nextSequence_{1};
    TradeId nextTradeId_{1};
    std::mt19937_64 batchIntervalRng_;
    ExchangeSessionState sessionState_{ExchangeSessionState::Open};
    bool manuallyHalted_{};
    bool closed_{};
    std::unordered_set<Symbol> knownSymbols_;
    std::unordered_map<Symbol, LimitOrderBook> books_;
    std::unordered_map<OrderId, Symbol> activeOrders_;
    struct ClientOrderKey {
        AgentId agentId{};
        UserRef userRef{};
        bool operator==(const ClientOrderKey&) const = default;
    };
    struct ClientOrderKeyHash {
        std::size_t operator()(const ClientOrderKey& key) const noexcept
        {
            const auto first = std::hash<AgentId>{}(key.agentId);
            const auto second = std::hash<UserRef>{}(key.userRef);
            return first ^ (second + 0x9e3779b9U + (first << 6U) + (first >> 2U));
        }
    };


    std::unordered_map<ClientOrderKey, OrderId, ClientOrderKeyHash> orderIdByClientRef_;
    ExchangeHistoryStore history_;
    using PendingExchangeOutput = std::variant<OrderEvent, BatchAuctionReport>;
    std::deque<PendingExchangeOutput> pendingOutputs_;
    std::unordered_map<Symbol, Trade> lastTradeBySymbol_;
    std::vector<OrderEvent> pendingFbaReportEvents_;
    std::vector<BatchAuctionReport> standaloneReports_;
    std::optional<Timestamp> schedulingHorizon_;
    std::optional<Timestamp> scheduledBatchTime_;
    std::uint64_t batchGeneration_{};
};

}
