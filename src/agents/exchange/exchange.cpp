#include "lobex/agents/exchange/exchange.hpp"

#include "lobex/agents/exchange/cda_matching_engine.hpp"
#include "lobex/agents/exchange/exchange_message_handler.hpp"
#include "lobex/agents/exchange/fba_matching_engine.hpp"
#include "lobex/agents/exchange/market_data_publisher.hpp"
#include "lobex/agents/exchange/matching_engine.hpp"
#include "lobex/agents/exchange/order_router.hpp"
#include "lobex/kernel/event_fields.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/messages/agent_messages.hpp"

#include <algorithm>
#include <type_traits>
#include <stdexcept>
#include <utility>

namespace lobex {

namespace {

[[nodiscard]] bool validSide(Side side)
{
    return side == Side::Buy || side == Side::Sell;
}

[[nodiscard]] std::unique_ptr<MatchingEngine> makeMatchingEngine(EngineType engine)
{
    if (engine == EngineType::FrequentBatchAuction) {
        return std::make_unique<FbaMatchingEngine>();
    }
    return std::make_unique<CdaMatchingEngine>();
}

}

Exchange::Exchange(ExchangeConfig config)
    : Exchange(MarketVenueConfig{
          .id = "STANDALONE",
          .exchangeId = 1'000'000'000,
          .exchange = std::move(config),
      })
{
}

Exchange::Exchange(MarketVenueConfig venueConfig)
    : BaseAgent(venueConfig.exchangeId, venueConfig.id + "-exchange", "Exchange"),
      marketId_(std::move(venueConfig.id)),
      config_(std::move(venueConfig.exchange)),
      matchingEngine_(makeMatchingEngine(config_.engine)),
      marketDataPublisher_(std::make_unique<MarketDataPublisher>()),
      orderRouter_(std::make_unique<OrderRouter>(*this)),
      messageHandler_(std::make_unique<ExchangeMessageHandler>(*this)),
      batchIntervalRng_(config_.batchIntervalSeed),
      sessionState_(config_.initialSession),
      manuallyHalted_(config_.initialSession == ExchangeSessionState::Halted),
      closed_(config_.initialSession == ExchangeSessionState::Closed),
      history_(config_.history)
{
    if (config_.batchInterval == 0) {
        config_.batchInterval = 1;
    }
    if (config_.minBatchInterval == 0) {
        config_.minBatchInterval = config_.batchInterval;
    }
    if (config_.maxBatchInterval == 0) {
        config_.maxBatchInterval = config_.batchInterval;
    }
    if (config_.maxBatchInterval < config_.minBatchInterval) {
        config_.maxBatchInterval = config_.minBatchInterval;
    }
    if (config_.marketClose < config_.marketOpen) {
        config_.marketClose = config_.marketOpen;
    }
    resetBatchClock(config_.marketOpen);

    for (const auto& symbol : config_.symbols) {
        if (symbol.empty()) {
            continue;
        }
        knownSymbols_.insert(symbol);
        books_.try_emplace(symbol, config_.expectedOrders);
    }
    refreshSession();
}

Exchange::~Exchange() = default;

const MarketId& Exchange::marketId() const
{
    return marketId_;
}

MatchingEngine& Exchange::matchingEngine()
{
    return *matchingEngine_;
}

const MatchingEngine& Exchange::matchingEngine() const
{
    return *matchingEngine_;
}

bool Exchange::admitParticipant(AgentId participant, VenuePermissions permissions)
{
    if (!hasOrchestrator() || !orchestrator().hasParticipant(participant)) {
        return false;
    }
    venueAccess_.admit(participant, permissions);
    return true;
}

void Exchange::disconnectParticipant(AgentId participant)
{
    venueAccess_.remove(participant);
    marketDataPublisher_->removeSubscriber(participant);
}

const VenueAccessRegistry& Exchange::venueAccess() const
{
    return venueAccess_;
}

ExchangeMessageHandler& Exchange::messageHandler()
{
    return *messageHandler_;
}

const ExchangeMessageHandler& Exchange::messageHandler() const
{
    return *messageHandler_;
}

MarketDataPublisher& Exchange::marketDataPublisher()
{
    return *marketDataPublisher_;
}

const MarketDataPublisher& Exchange::marketDataPublisher() const
{
    return *marketDataPublisher_;
}

OrderRouter& Exchange::orderRouter()
{
    return *orderRouter_;
}

const OrderRouter& Exchange::orderRouter() const
{
    return *orderRouter_;
}

EngineType Exchange::engineType() const
{
    return matchingEngine_->engineType();
}

ExchangeSessionState Exchange::sessionState() const
{
    return sessionState_;
}

Timestamp Exchange::now() const
{
    return hasOrchestrator() ? currentTime() : now_;
}

Timestamp Exchange::nextBatchTime() const
{
    return nextBatchTime_;
}

Timestamp Exchange::marketClose() const
{
    return config_.marketClose;
}

Timestamp Exchange::computationDelay() const
{
    return config_.computationDelay;
}

const std::vector<OrderEvent>& Exchange::events() const
{
    return history_.events();
}

const std::vector<Trade>& Exchange::trades() const
{
    return history_.trades();
}

const std::vector<BatchAuctionReport>& Exchange::batchAuctionReports() const
{
    return history_.batchAuctionReports();
}

std::uint64_t Exchange::totalEventCount() const
{
    return history_.totalEvents();
}

std::uint64_t Exchange::totalTradeCount() const
{
    return history_.totalTrades();
}

const LimitOrderBook& Exchange::book(const Symbol& symbol) const
{
    const auto found = findBook(symbol);
    if (!found) {
        throw std::out_of_range("unknown lobex symbol: " + symbol);
    }
    return *found;
}

std::optional<BestBookLevel> Exchange::bestBid(const Symbol& symbol) const
{
    return book(symbol).bestLevel(Side::Buy);
}

std::optional<BestBookLevel> Exchange::bestAsk(const Symbol& symbol) const
{
    return book(symbol).bestLevel(Side::Sell);
}

std::vector<DepthLevel> Exchange::depth(const Symbol& symbol, Side side, std::size_t maxLevels) const
{
    return book(symbol).depth(side, maxLevels);
}

std::optional<Price> Exchange::lastTradePrice(const Symbol& symbol) const
{
    const auto found = lastTradeBySymbol_.find(symbol);
    return found == lastTradeBySymbol_.end()
        ? std::nullopt : std::optional<Price>{found->second.price};
}

OrderId Exchange::submit(NewOrderRequest request)
{
    const auto timestamp = now();
    refreshSession();
    if (const auto reason = validate(request)) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.userRef, .orderId = std::nullopt, .reason = *reason});
        return 0;
    }

    Order incoming{
        .id = nextOrderId(),
        .agentId = request.agentId,
        .userRef = request.userRef,
        .symbol = std::move(request.symbol),
        .side = request.side,
        .price = request.price,
        .quantity = request.quantity,
        .tif = request.tif,
        .receivedAt = timestamp,
        .sequence = nextSequence_++,
        .type = request.type,
        .intermarketSweepEligibility = request.intermarketSweepEligibility,
    };

    bindClientOrder(incoming.agentId, incoming.userRef, incoming.id);

    push(OrderAccepted{
        .timestamp = timestamp,
        .orderId = incoming.id,
        .agentId = incoming.agentId,
        .userRef = incoming.userRef,
        .symbol = incoming.symbol,
        .side = incoming.side,
        .quantity = incoming.quantity,
        .price = incoming.price,
        .tif = incoming.tif,
        .type = incoming.type,
    });

    const auto orderId = incoming.id;
    matchingEngine_->processOrder(*this, std::move(incoming));
    return orderId;
}

void Exchange::cancel(CancelRequest request)
{
    refreshSession();

    const auto orderId = resolveClientOrder(request.agentId, request.userRef);

    if (closed_) {
        push(OrderRejected{.timestamp = now(), .agentId = request.agentId, .userRef = request.userRef,
            .orderId = orderId, .reason = RejectReason::Closed});
        return;
    }

    if (!orderId) {
        push(OrderRejected{.timestamp = now(), .agentId = request.agentId, .userRef = request.userRef,
            .orderId = std::nullopt, .reason = RejectReason::UnknownOrder});
        return;
    }

    if (matchingEngine_->cancelPending(
            *this, *orderId, request.agentId, request.userRef, request.remainingQuantity)) {
        return;
    }
    if (cancelResting(*orderId, request.agentId, request.userRef, request.remainingQuantity)) {
        return;
    }

    push(OrderRejected{.timestamp = now(), .agentId = request.agentId, .userRef = request.userRef,
        .orderId = *orderId, .reason = RejectReason::UnknownOrder});
}

OrderId Exchange::replace(ReplaceOrderRequest request)
{
    const auto timestamp = now();
    refreshSession();
    const auto orderId = resolveClientOrder(request.agentId, request.originalUserRef);

    if (!acceptsOrders()) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.replacementUserRef, .orderId = orderId, .reason = inactiveRejectReason()});
        return 0;
    }
    if (request.replacementUserRef != 0 &&
        resolveClientOrder(request.agentId, request.replacementUserRef)) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.replacementUserRef, .orderId = orderId,
            .reason = RejectReason::DuplicateUserRef});
        return 0;
    }
    if (request.quantity == 0) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.replacementUserRef, .orderId = orderId, .reason = RejectReason::InvalidQuantity});
        return 0;
    }
    if (request.tif != TimeInForce::Day && request.tif != TimeInForce::ImmediateOrCancel) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId, .userRef = request.replacementUserRef,
            .orderId = orderId, .reason = RejectReason::InvalidTimeInForce});
        return 0;
    }
    if (request.price <= 0) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.replacementUserRef, .orderId = orderId, .reason = RejectReason::InvalidPrice});
        return 0;
    }

    if (!orderId) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.replacementUserRef, .orderId = std::nullopt, .reason = RejectReason::UnknownOrder});
        return 0;
    }

    auto old = matchingEngine_->extractPendingForReplace(*this, *orderId, request.agentId);
    if (!old) {
        old = extractRestingForReplace(*orderId, request.agentId);
    }
    if (!old) {
        push(OrderRejected{.timestamp = timestamp, .agentId = request.agentId,
            .userRef = request.replacementUserRef, .orderId = *orderId, .reason = RejectReason::UnknownOrder});
        return 0;
    }

    return submit({
        .agentId = old->agentId,
        .userRef = request.replacementUserRef,
        .symbol = old->symbol,
        .side = old->side,
        .quantity = request.quantity,
        .price = request.price,
        .tif = request.tif,
        .intermarketSweepEligibility = old->intermarketSweepEligibility,
    });
}

void Exchange::advanceTo(Timestamp timestamp)
{
    if (hasOrchestrator()) {
        if (timestamp != currentTime()) {
            throw std::invalid_argument("attached exchange time is controlled by the scheduler");
        }
    } else {
        if (timestamp < now_) {
            return;
        }
        now_ = timestamp;
    }
    refreshSession();
    matchingEngine_->onAdvance(*this);
}

void Exchange::runUntilIdle()
{
    refreshSession();
    matchingEngine_->runUntilIdle(*this);
}

void Exchange::open()
{
    if (closed_) {
        return;
    }
    const auto previousState = sessionState_;
    manuallyHalted_ = false;
    refreshSession();
    if (closed_) {
        return;
    }
    if (engineType() == EngineType::FrequentBatchAuction &&
        previousState != ExchangeSessionState::Open && sessionState_ == ExchangeSessionState::Open) {
        resetBatchClock(now());
    }
    if (sessionState_ != previousState) {
        notifySessionChanged();
    }
}

void Exchange::halt()
{
    if (closed_ || manuallyHalted_) {
        return;
    }
    manuallyHalted_ = true;
    sessionState_ = ExchangeSessionState::Halted;
    notifySessionChanged();
}

void Exchange::resume()
{
    if (closed_ || !manuallyHalted_) {
        return;
    }
    manuallyHalted_ = false;
    refreshSession();
    if (closed_) {
        return;
    }
    if (engineType() == EngineType::FrequentBatchAuction) {
        resetBatchClock(std::max(now(), config_.marketOpen));
    }
    notifySessionChanged();
}

void Exchange::close()
{
    if (closed_) {
        return;
    }
    closed_ = true;
    sessionState_ = ExchangeSessionState::Closed;
    manuallyHalted_ = false;
    notifySessionChanged();
    matchingEngine_->onClose(*this);

    std::vector<OrderId> ids;
    ids.reserve(activeOrders_.size());
    for (const auto& [id, _] : activeOrders_) {
        ids.push_back(id);
    }

    for (const auto id : ids) {
        const auto active = activeOrders_.find(id);
        if (active == activeOrders_.end()) {
            continue;
        }
        auto& targetBook = mutableBook(active->second);
        const auto canceled = targetBook.cancelOrder(id);
        if (!canceled) {
            continue;
        }
        matchingEngine_->onOrderRemoved(id);
        activeOrders_.erase(id);
        recordBookMutation(canceled->orderBeforeCancel.symbol, PublicOrderDeleted{
            .orderId = id,
            .ownerAgentId = canceled->orderBeforeCancel.agentId,
            .side = canceled->orderBeforeCancel.side,
            .removedQuantity = canceled->canceled,
            .price = *canceled->orderBeforeCancel.price,
        });
        push(OrderCanceled{
            .timestamp = now(),
            .orderId = id,
            .agentId = canceled->orderBeforeCancel.agentId,
            .userRef = canceled->orderBeforeCancel.userRef,
            .canceledQuantity = canceled->canceled,
            .reason = CancelReason::Closed,
        });
    }
}

void Exchange::onSimulationStarting(Timestamp startTime)
{
    (void)startTime;
    orderRouter_->onSimulationStarting();
}

void Exchange::onMessage(const Message& message)
{
    messageHandler_->handle(message);
    dispatchPendingEvents();
}

void Exchange::wake(Timestamp timestamp)
{
    (void)timestamp;
    runUntilIdle();
    dispatchPendingEvents();
}

void Exchange::scheduleBatchClear(Timestamp timestamp)
{
    if (!hasOrchestrator() || orchestrator().phase() != SimulationPhase::Trading) return;
    orchestrator().schedule(timestamp, [this, timestamp] {
        advanceTo(timestamp);
        runUntilIdle();
        dispatchPendingEvents();
    });
}

void Exchange::scheduleThrough(Timestamp horizon)
{
    if (!hasOrchestrator()) return;
    horizon = std::min(horizon, orchestrator().stopTime());
    if (horizon == std::numeric_limits<Timestamp>::max() || horizon < now()) return;
    if (!schedulingHorizon_ || horizon > *schedulingHorizon_) schedulingHorizon_ = horizon;
    scheduleNextBatch();
}

void Exchange::scheduleNextBatch()
{
    if (!hasOrchestrator() || !schedulingHorizon_ ||
        orchestrator().phase() != SimulationPhase::Trading ||
        engineType() != EngineType::FrequentBatchAuction ||
        sessionState_ == ExchangeSessionState::Halted || sessionState_ == ExchangeSessionState::Closed) return;
    if (nextBatchTime_ > *schedulingHorizon_ || nextBatchTime_ > orchestrator().stopTime() ||
        nextBatchTime_ > config_.marketClose) return;
    const auto timestamp = std::max(nextBatchTime_, now());
    if (scheduledBatchTime_ == timestamp) return;
    scheduledBatchTime_ = timestamp;
    const auto generation = batchGeneration_;

    orchestrator().schedule(timestamp, [this, timestamp, generation] {
        if (generation != batchGeneration_ || scheduledBatchTime_ != timestamp) return;
        scheduledBatchTime_.reset();
        if (orchestrator().phase() != SimulationPhase::Trading) return;
        advanceTo(timestamp);
        if (sessionState_ != ExchangeSessionState::Open) return;
        runUntilIdle();
        dispatchPendingEvents();
        scheduleNextBatch();
    });
}

void Exchange::dispatchPendingEvents()
{
    if (!hasOrchestrator()) return;
    const auto isFba = engineType() == EngineType::FrequentBatchAuction;
    // A routed local remainder can create physical book/history observations
    // without another private acceptance, so CDA also drains that output.
    const bool publishCurrentMarketData = !isFba;
    while (!pendingOutputs_.empty()) {
        auto output = std::move(pendingOutputs_.front());
        pendingOutputs_.pop_front();
        const auto* event = std::get_if<OrderEvent>(&output);
        if (!event) {
            const auto report = std::get<BatchAuctionReport>(std::move(output));
            auto outcomes = std::move(pendingFbaReportEvents_);
            pendingFbaReportEvents_.clear();
            orchestrator().scheduleDeferredOutput(report.reportTimestamp,
                [this, report, outcomes = std::move(outcomes)] {
                    marketDataPublisher_->releaseBatchReport(*this, report);
                    for (const auto& outcome : outcomes) messageHandler_->deliverOrderEvent(outcome);
                    messageHandler_->publishMarketData();
                }, "fba_report_release");
            continue;
        }
        if (!isFba) {
            messageHandler_->deliverOrderEvent(*event);
            continue;
        }
        const auto* canceled = std::get_if<OrderCanceled>(event);
        if (std::holds_alternative<OrderExecuted>(*event) ||
            (canceled && canceled->reason == CancelReason::ImmediateOrCancel)) {
            pendingFbaReportEvents_.push_back(*event);
            continue;
        }
        messageHandler_->deliverOrderEvent(*event);
    }
    if (publishCurrentMarketData) messageHandler_->publishMarketData();
}

bool Exchange::isKnownSymbol(const Symbol& symbol) const
{
    if (!config_.rejectUnknownSymbols) {
        return true;
    }
    return knownSymbols_.contains(symbol);
}

LimitOrderBook& Exchange::mutableBook(const Symbol& symbol)
{
    auto [book, _] = books_.try_emplace(symbol, config_.expectedOrders);
    return book->second;
}

const LimitOrderBook* Exchange::findBook(const Symbol& symbol) const
{
    const auto found = books_.find(symbol);
    if (found == books_.end()) {
        return nullptr;
    }
    return &found->second;
}

OrderId Exchange::nextOrderId()
{
    return nextOrderId_++;
}

bool Exchange::crosses(Side incomingSide, Price incomingPrice, Price restingPrice)
{
    return incomingSide == Side::Buy ? incomingPrice >= restingPrice : incomingPrice <= restingPrice;
}

Timestamp Exchange::sampleBatchInterval()
{
    if (config_.batchIntervalMode == BatchIntervalMode::UniformRandom) {
        std::uniform_int_distribution<Timestamp> interval(config_.minBatchInterval, config_.maxBatchInterval);
        return interval(batchIntervalRng_);
    }
    return config_.batchInterval;
}

void Exchange::resetBatchClock(Timestamp anchor)
{
    const auto interval = sampleBatchInterval();
    if (interval > std::numeric_limits<Timestamp>::max() - anchor) {
        nextBatchTime_ = std::numeric_limits<Timestamp>::max();
        return;
    }
    nextBatchTime_ = anchor + interval;
}

void Exchange::notifySessionChanged()
{
    ++batchGeneration_;
    scheduledBatchTime_.reset();
    scheduleNextBatch();
    marketDataPublisher_->recordMarketStatus(*this);
    if (hasOrchestrator()) messageHandler_->publishMarketData();
}

bool Exchange::acceptsOrders() const
{
    return sessionState_ == ExchangeSessionState::Open && !closed_;
}

RejectReason Exchange::inactiveRejectReason() const
{
    if (closed_ || sessionState_ == ExchangeSessionState::Closed) {
        return RejectReason::Closed;
    }
    if (sessionState_ == ExchangeSessionState::Halted) {
        return RejectReason::Halted;
    }
    return RejectReason::NotOpen;
}

std::optional<RejectReason> Exchange::validate(const NewOrderRequest& request) const
{
    if (!acceptsOrders()) {
        return inactiveRejectReason();
    }
    if (request.userRef != 0 && resolveClientOrder(request.agentId, request.userRef)) {
        return RejectReason::DuplicateUserRef;
    }
    if (!validSide(request.side)) {
        return RejectReason::InvalidSide;
    }
    if (request.quantity == 0) {
        return RejectReason::InvalidQuantity;
    }
    if (request.type != OrderType::Limit && request.type != OrderType::Market) {
        return RejectReason::InvalidOrderType;
    }
    if (request.tif != TimeInForce::Day && request.tif != TimeInForce::ImmediateOrCancel) {
        return RejectReason::InvalidTimeInForce;
    }
    if (request.type == OrderType::Market && request.tif != TimeInForce::ImmediateOrCancel) {
        return RejectReason::InvalidTimeInForce;
    }
    if ((request.type == OrderType::Limit && (!request.price || *request.price <= 0)) ||
        (request.type == OrderType::Market && request.price)) {
        return RejectReason::InvalidPrice;
    }
    if (request.type == OrderType::Market && engineType() != EngineType::ContinuousDoubleAuction) {
        return RejectReason::UnsupportedOrderType;
    }
    if (!isKnownSymbol(request.symbol)) {
        return RejectReason::UnknownSymbol;
    }
    return std::nullopt;
}

OrderId Exchange::acceptRoutedParent(const NewOrderRequest& request)
{
    refreshSession();
    if (const auto reason = validate(request)) {
        messageHandler_->sendOrderEvent(request.agentId, OrderEvent{OrderRejected{
            .timestamp = now(),
            .agentId = request.agentId,
            .userRef = request.userRef,
            .orderId = std::nullopt,
            .reason = *reason,
        }});
        return 0;
    }
    const auto orderId = nextOrderId();
    bindClientOrder(request.agentId, request.userRef, orderId);
    messageHandler_->sendOrderEvent(request.agentId, OrderEvent{OrderAccepted{
        .timestamp = now(),
        .orderId = orderId,
        .agentId = request.agentId,
        .userRef = request.userRef,
        .symbol = request.symbol,
        .side = request.side,
        .quantity = request.quantity,
        .price = request.price,
        .tif = request.tif,
        .type = request.type,
    }});
    return orderId;
}

void Exchange::processAcceptedRoutedParent(OrderId orderId, NewOrderRequest request)
{
    Order incoming{
        .id = orderId,
        .agentId = request.agentId,
        .userRef = request.userRef,
        .symbol = std::move(request.symbol),
        .side = request.side,
        .price = request.price,
        .quantity = request.quantity,
        .tif = request.tif,
        .receivedAt = now(),
        .sequence = nextSequence_++,
        .type = request.type,
        .intermarketSweepEligibility = request.intermarketSweepEligibility,
    };
    // The logical parent was acknowledged privately before routing. Its local
    // remainder becomes a physical offer only now, with this quantity and time.
    marketDataPublisher_->recordOrderEvent(*this, OrderAccepted{
        .timestamp = incoming.receivedAt,
        .orderId = incoming.id,
        .agentId = incoming.agentId,
        .userRef = incoming.userRef,
        .symbol = incoming.symbol,
        .side = incoming.side,
        .quantity = incoming.quantity,
        .price = incoming.price,
        .tif = incoming.tif,
        .type = incoming.type,
    });
    matchingEngine_->processOrder(*this, std::move(incoming));
}

void Exchange::refreshSession()
{
    if (closed_ || sessionState_ == ExchangeSessionState::Closed) {
        closed_ = true;
        sessionState_ = ExchangeSessionState::Closed;
        return;
    }
    if (manuallyHalted_) {
        sessionState_ = ExchangeSessionState::Halted;
        return;
    }
    if (now() < config_.marketOpen) {
        sessionState_ = ExchangeSessionState::PreOpen;
        return;
    }
    if (now() > config_.marketClose) {
        close();
        return;
    }
    sessionState_ = ExchangeSessionState::Open;
}

void Exchange::execute(const Symbol& symbol, Order& aggressor, const Order& resting, Price price, LiquidityFlag aggressorFlag)
{
    auto& targetBook = mutableBook(symbol);
    const auto quantity = std::min(aggressor.quantity, resting.quantity);
    const auto fill = targetBook.fillOrder(resting.id, quantity);
    if (!fill) {
        return;
    }

    aggressor.quantity -= quantity;
    const auto restingBefore = fill->orderBeforeFill;
    if (fill->fullyFilled) {
        activeOrders_.erase(restingBefore.id);
    }

    const auto buyOrderId = aggressor.side == Side::Buy ? aggressor.id : restingBefore.id;
    const auto sellOrderId = aggressor.side == Side::Sell ? aggressor.id : restingBefore.id;
    const Trade trade{
        .timestamp = now(),
        .tradeId = nextTradeId_++,
        .symbol = symbol,
        .buyOrderId = buyOrderId,
        .sellOrderId = sellOrderId,
        .quantity = quantity,
        .price = price,
    };

    recordBookMutation(symbol, PublicOrderExecuted{
        .executionId = trade.tradeId,
        .orderId = restingBefore.id,
        .contraOrderId = aggressor.id,
        .ownerAgentId = restingBefore.agentId,
        .side = restingBefore.side,
        .executedQuantity = quantity,
        .remainingQuantity = fill->remaining,
        .price = price,
        .tradePrimary = true,
    });
    marketDataPublisher_->recordTrade(*this, trade, aggressor.side);

    push(OrderExecuted{
        .timestamp = now(),
        .orderId = aggressor.id,
        .agentId = aggressor.agentId,
        .userRef = aggressor.userRef,
        .tradeId = trade.tradeId,
        .contraOrderId = restingBefore.id,
        .contraAgentId = restingBefore.agentId,
        .quantity = quantity,
        .price = price,
        .liquidityFlag = aggressorFlag,
    });
    push(OrderExecuted{
        .timestamp = now(),
        .orderId = restingBefore.id,
        .agentId = restingBefore.agentId,
        .userRef = restingBefore.userRef,
        .tradeId = trade.tradeId,
        .contraOrderId = aggressor.id,
        .contraAgentId = aggressor.agentId,
        .quantity = quantity,
        .price = price,
        .liquidityFlag = aggressorFlag == LiquidityFlag::Batch ? LiquidityFlag::Batch : LiquidityFlag::Added,
    });
    recordTrade(trade);
}

void Exchange::cancelIocRemainders(const Symbol& symbol)
{
    auto& targetBook = mutableBook(symbol);
    for (const auto orderId : targetBook.orderIds()) {
        const auto order = targetBook.getOrder(orderId);
        if (!order || order->tif != TimeInForce::ImmediateOrCancel) {
            continue;
        }
        const auto canceled = targetBook.cancelOrder(orderId);
        if (!canceled) {
            continue;
        }
        matchingEngine_->onOrderRemoved(orderId);
        activeOrders_.erase(orderId);
        recordBookMutation(symbol, PublicOrderDeleted{
            .orderId = orderId,
            .ownerAgentId = canceled->orderBeforeCancel.agentId,
            .side = canceled->orderBeforeCancel.side,
            .removedQuantity = canceled->canceled,
            .price = *canceled->orderBeforeCancel.price,
        });
        push(OrderCanceled{
            .timestamp = now(),
            .orderId = orderId,
            .agentId = canceled->orderBeforeCancel.agentId,
            .userRef = canceled->orderBeforeCancel.userRef,
            .canceledQuantity = canceled->canceled,
            .reason = CancelReason::ImmediateOrCancel,
        });
    }
}

std::optional<OrderId> Exchange::resolveClientOrder(AgentId agentId, UserRef userRef) const
{
    const auto found = orderIdByClientRef_.find(ClientOrderKey{agentId, userRef});
    return found == orderIdByClientRef_.end() ? std::nullopt : std::optional<OrderId>{found->second};
}

void Exchange::bindClientOrder(AgentId agentId, UserRef userRef, OrderId orderId)
{
    if (userRef == 0) {
        return;
    }
    orderIdByClientRef_.insert_or_assign(ClientOrderKey{agentId, userRef}, orderId);
}

bool Exchange::cancelResting(
    OrderId orderId, AgentId agentId, UserRef userRef, Quantity remainingQuantity)
{
    const auto active = activeOrders_.find(orderId);
    if (active == activeOrders_.end()) {
        return false;
    }

    auto& targetBook = mutableBook(active->second);
    const auto order = targetBook.getOrder(orderId);
    if (!order || order->agentId != agentId || order->userRef != userRef) {
        return false;
    }
    const auto canceled = targetBook.cancelOrder(orderId, remainingQuantity);
    if (!canceled) {
        return false;
    }
    if (canceled->fullyCanceled) {
        matchingEngine_->onOrderRemoved(orderId);
        activeOrders_.erase(orderId);
        recordBookMutation(canceled->orderBeforeCancel.symbol, PublicOrderDeleted{
            .orderId = orderId,
            .ownerAgentId = canceled->orderBeforeCancel.agentId,
            .side = canceled->orderBeforeCancel.side,
            .removedQuantity = canceled->canceled,
            .price = *canceled->orderBeforeCancel.price,
        });
    } else {
        recordBookMutation(canceled->orderBeforeCancel.symbol, PublicOrderCancelled{
            .orderId = orderId,
            .ownerAgentId = canceled->orderBeforeCancel.agentId,
            .side = canceled->orderBeforeCancel.side,
            .cancelledQuantity = canceled->canceled,
            .remainingQuantity = canceled->remaining,
            .price = *canceled->orderBeforeCancel.price,
        });
    }
    push(OrderCanceled{
        .timestamp = now(),
        .orderId = orderId,
        .agentId = canceled->orderBeforeCancel.agentId,
        .userRef = canceled->orderBeforeCancel.userRef,
        .canceledQuantity = canceled->canceled,
        .reason = CancelReason::UserRequested,
    });
    return true;
}

std::optional<Order> Exchange::extractRestingForReplace(OrderId orderId, AgentId agentId)
{
    const auto active = activeOrders_.find(orderId);
    if (active == activeOrders_.end()) {
        return std::nullopt;
    }

    auto& targetBook = mutableBook(active->second);
    const auto old = targetBook.getOrder(orderId);
    if (!old || old->agentId != agentId) {
        return std::nullopt;
    }

    const auto canceled = targetBook.cancelOrder(orderId);
    if (!canceled) {
        return std::nullopt;
    }
    matchingEngine_->onOrderRemoved(orderId);
    activeOrders_.erase(orderId);
    recordBookMutation(old->symbol, PublicOrderDeleted{
        .orderId = orderId,
        .ownerAgentId = old->agentId,
        .side = old->side,
        .removedQuantity = canceled->canceled,
        .price = *old->price,
    });
    push(OrderCanceled{
        .timestamp = now(),
        .orderId = orderId,
        .agentId = old->agentId,
        .userRef = old->userRef,
        .canceledQuantity = canceled->canceled,
        .reason = CancelReason::UserRequested,
    });
    return old;
}

void Exchange::push(OrderEvent event)
{
    marketDataPublisher_->recordOrderEvent(*this, event);
    history_.append(event);
    if (hasOrchestrator()) {
        orchestrator().recordSimulationData(marketId_, eventTimestamp(event), event);
        pendingOutputs_.push_back(std::move(event));
    }
}

void Exchange::recordBookMutation(const Symbol& symbol, BookMutation mutation)
{
    marketDataPublisher_->recordMutation(*this, symbol, std::move(mutation));
}

void Exchange::recordTrade(Trade trade)
{
    lastTradeBySymbol_[trade.symbol] = trade;
    history_.append(trade);
    if (hasOrchestrator()) {
        orchestrator().recordSimulationData(
            marketId_, trade.timestamp, TradeRecord{.trade = trade, .fundamentalValue = std::nullopt});
    }
}

void Exchange::recordBatchAuction(BatchAuctionReport report)
{
    marketDataPublisher_->sealOrderHistory(report);
    history_.append(report);
    if (hasOrchestrator()) {
        orchestrator().recordSimulationData(
            marketId_, report.timestamp, BatchAuctionRecord{.report = report});
        pendingOutputs_.push_back(std::move(report));
    } else if (report.reportTimestamp <= now()) {
        marketDataPublisher().releaseBatchReport(*this, report);
    } else {
        standaloneReports_.push_back(std::move(report));
    }
}

void Exchange::advanceStandaloneBatchClock()
{
    if (!hasOrchestrator() && now_ < nextBatchTime_) {
        now_ = nextBatchTime_;
        refreshSession();
    }
}

void Exchange::releaseStandaloneReports()
{
    auto report = standaloneReports_.begin();
    while (report != standaloneReports_.end()) {
        if (report->reportTimestamp > now()) {
            ++report;
            continue;
        }
        marketDataPublisher().releaseBatchReport(*this, *report);
        report = standaloneReports_.erase(report);
    }
}

void Exchange::reportBookSnapshot(const Symbol& symbol, std::size_t depthLevels)
{
    if (!hasOrchestrator()) return;
    for (const auto side : {Side::Buy, Side::Sell}) {
        std::vector<DepthLevel> levels;
        try { levels = depth(symbol, side, depthLevels); }
        catch (const std::out_of_range&) {}
        orchestrator().recordSimulationData(marketId_, orchestrator().now(),
            BookSnapshotRecord{.symbol = symbol, .side = side, .levels = std::move(levels)});
    }
}

void Exchange::recordMarketDataMutation(
    const MarketDataHeader& header, const BookMutation& mutation)
{
    if (hasOrchestrator()) {
        orchestrator().recordSimulationData(
            marketId_, header.exchangeTimestamp, BookMutationRecord{.header = header, .mutation = mutation});
    }
}

}
