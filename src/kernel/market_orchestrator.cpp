#include "lobex/agents.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include "lobex/kernel/event_fields.hpp"
#include "lobex/messages/agent_messages.hpp"
#include "lobex/oracle/oracle.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace lobex {

namespace {

struct SettlementMessagePolicy {
    bool eligible{};
    bool mayOriginate{};
};

[[nodiscard]] SettlementMessagePolicy settlementMessagePolicy(const MessagePayload& payload)
{
    return std::visit(
        [](const auto& message) {
            using T = std::decay_t<decltype(message)>;
            if constexpr (std::is_same_v<T, SubmitOrderMessage> ||
                          std::is_same_v<T, CancelOrderMessage> ||
                          std::is_same_v<T, ReplaceOrderMessage>) {
                return SettlementMessagePolicy{true, message.routingContext.has_value()};
            } else if constexpr (std::is_same_v<T, OrderEventMessage> ||
                                 std::is_same_v<T, MarketDataMessage> ||
                                 std::is_same_v<T, MarketDataIncrementalMessage> ||
                                 std::is_same_v<T, OrderHistoryMessage> ||
                                 std::is_same_v<T, DepthUpdateMessage> ||
                                 std::is_same_v<T, TradePrintMessage> ||
                                 std::is_same_v<T, VenueBboUpdateMessage> ||
                                 std::is_same_v<T, MarketStatusMessage> ||
                                 std::is_same_v<T, BatchAuctionMessage> ||
                                 std::is_same_v<T, NbboUpdateMessage> ||
                                 std::is_same_v<T, RoutedOrderEventMessage>) {
                return SettlementMessagePolicy{true, true};
            }
            return SettlementMessagePolicy{};
        },
        payload);
}

}

MarketOrchestrator::MarketOrchestrator(MarketSimulationConfig config, AgentId id)
    : id_(id),
      name_("market-orchestrator"),
      type_("MarketOrchestrator"),
      config_(std::move(config)),
      now_(config_.kernel.startTime),
      latencyModel_(config_.kernel.latencyModel == nullptr
          ? std::make_unique<FixedJitterLatencyModel>(
                config_.kernel.defaultNetworkLatency, config_.kernel.networkLatencySeed)
          : config_.kernel.latencyModel->clone())
{
    if (config_.kernel.startTime > config_.kernel.stopTime) {
        throw std::invalid_argument("lobex start time exceeds stop time");
    }
    if (config_.markets.empty()) {
        throw std::invalid_argument("lobex market orchestrator requires at least one venue");
    }
    if (!config_.oracle) {
        throw std::invalid_argument("lobex market orchestrator requires an oracle");
    }
    for (const auto& market : config_.markets) {
        if (market.id.empty()) {
            throw std::invalid_argument("lobex market venue id cannot be empty");
        }
        for (const auto& symbol : market.exchange.symbols) {
            if (symbol.empty() || !config_.oracle->supportsSymbol(symbol)) {
                throw std::invalid_argument("lobex market symbol is not supported by the oracle: " + symbol);
            }
        }
        if (venues_.contains(market.id)) {
            throw std::invalid_argument("lobex duplicate market venue id: " + market.id);
        }
        reserveParticipantId(market.exchangeId, "exchange " + market.id);
        auto exchange = std::make_unique<Exchange>(market);
        auto* exchangeParticipant = exchange.get();
        venues_.emplace(market.id, std::move(exchange));
        participantsById_.emplace(market.exchangeId, exchangeParticipant);
    }
    initializeMonitoredSymbols();
    recorder_.initialize(config_.recording);
    dataSinks_.push_back(&recorder_);
    if (config_.journal.enabled) {
        journal_ = std::make_unique<SessionJournal>(config_.journal);
        dataSinks_.push_back(journal_.get());
    }
}

MarketOrchestrator::~MarketOrchestrator()
{
    config_.oracle->detachRecording(this);
}

SimulationDataSink& MarketOrchestrator::addDataSink(std::unique_ptr<SimulationDataSink> sink)
{
    if (sink == nullptr) throw std::invalid_argument("lobex cannot add a null simulation data sink");
    if (initialized_) throw std::logic_error("lobex data sinks must be added before simulation start");
    auto* result = sink.get();
    ownedDataSinks_.push_back(std::move(sink));
    dataSinks_.push_back(result);
    return *result;
}

AgentId MarketOrchestrator::id() const
{
    return id_;
}

const std::string& MarketOrchestrator::name() const
{
    return name_;
}

const std::string& MarketOrchestrator::type() const
{
    return type_;
}

Timestamp MarketOrchestrator::now() const
{
    return now_;
}

Timestamp MarketOrchestrator::stopTime() const
{
    return config_.kernel.stopTime;
}

std::optional<FundamentalRecord> MarketOrchestrator::terminalFundamental(const Symbol& symbol) const
{
    const auto found = terminalFundamentals_.find(symbol);
    return found == terminalFundamentals_.end() ? std::nullopt : std::optional{found->second};
}

Timestamp MarketOrchestrator::defaultComputationDelay() const
{
    return config_.kernel.defaultComputationDelay;
}

NetworkLatency MarketOrchestrator::defaultNetworkLatency() const
{
    return latencyModel_->defaultNetworkLatency();
}

NetworkLatency MarketOrchestrator::networkLatency(AgentId source, AgentId destination) const
{
    return latencyModel_->networkLatency(source, destination);
}

bool MarketOrchestrator::empty() const
{
    return events_.empty();
}

std::size_t MarketOrchestrator::queuedEvents() const
{
    return events_.size();
}

Oracle& MarketOrchestrator::oracle() const
{
    return *config_.oracle;
}

Exchange& MarketOrchestrator::exchange(const MarketId& marketId)
{
    const auto found = venues_.find(marketId);
    if (found == venues_.end()) {
        throw std::out_of_range("unknown lobex market venue: " + marketId);
    }
    return *found->second;
}

const Exchange& MarketOrchestrator::exchange(const MarketId& marketId) const
{
    const auto found = venues_.find(marketId);
    if (found == venues_.end()) {
        throw std::out_of_range("unknown lobex market venue: " + marketId);
    }
    return *found->second;
}

std::vector<MarketId> MarketOrchestrator::marketIds() const
{
    std::vector<MarketId> ids;
    ids.reserve(venues_.size());
    for (const auto& [id, _] : venues_) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool MarketOrchestrator::hasParticipant(AgentId participantId) const
{
    return participantsById_.contains(participantId);
}

Timestamp MarketOrchestrator::agentAvailableTime(AgentId agentId) const
{
    const auto found = participantAvailableTimes_.find(agentId);
    return found == participantAvailableTimes_.end() ? now() : found->second;
}

const SimulationDiagnostics& MarketOrchestrator::diagnostics() const
{
    return diagnostics_;
}

SimulationPhase MarketOrchestrator::phase() const
{
    return phase_;
}

void MarketOrchestrator::addAgent(std::unique_ptr<BaseAgent> agent)
{
    if (!agent) {
        throw std::invalid_argument("lobex market orchestrator cannot add a null agent");
    }
    const auto agentId = agent->id();
    reserveParticipantId(agentId, agent->type() + " " + agent->name());
    agent->initializeRandomStream(config_.randomSeed);
    agentsById_.emplace(agentId, agent.get());
    participantsById_.emplace(agentId, agent.get());
    agents_.push_back(std::move(agent));
}

void MarketOrchestrator::setDefaultComputationDelay(Timestamp delay)
{
    config_.kernel.defaultComputationDelay = delay;
}

void MarketOrchestrator::setDefaultNetworkLatency(NetworkLatency latency)
{
    validateLatency(latency);
    latencyModel_->setDefaultNetworkLatency(latency);
    config_.kernel.defaultNetworkLatency = latency;
}

void MarketOrchestrator::setNetworkLatency(AgentId source, AgentId destination, NetworkLatency latency)
{
    validateLatency(latency);
    latencyModel_->setNetworkLatency(source, destination, latency);
}

void MarketOrchestrator::schedule(Timestamp timestamp, Callback callback)
{
    if (!callback) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule an empty callback");
    }
    if (timestamp < now()) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule an event in the past");
    }
    if (phase_ != SimulationPhase::Trading) {
        return;
    }
    ++diagnostics_.scheduledCallbacks;
    enqueue(ScheduledEvent{
        .timestamp = timestamp,
        .sequence = nextSequence_++,
        .source = std::nullopt,
        .recipient = std::nullopt,
        .label = "callback",
        .settlementEligible = false,
        .callback = std::move(callback),
    });
    recordQueueDepth();
}

void MarketOrchestrator::scheduleAfter(Timestamp delay, Callback callback)
{
    schedule(now() + delay, std::move(callback));
}

void MarketOrchestrator::scheduleDeferredOutput(
    Timestamp timestamp,
    Callback callback,
    std::string label,
    bool settlementEligible)
{
    if (!callback) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule an empty deferred output");
    }
    if (timestamp < now()) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule deferred output in the past");
    }
    if (phase_ == SimulationPhase::Finished ||
        (phase_ == SimulationPhase::Settlement && !settlementEligible)) {
        return;
    }
    auto complete = [this, callback = std::move(callback)]() mutable {
        const auto previous = std::exchange(dispatchingDeferredOutput_, true);
        try {
            callback();
        } catch (...) {
            dispatchingDeferredOutput_ = previous;
            throw;
        }
        dispatchingDeferredOutput_ = previous;
    };
    if (timestamp == now()) {
        complete();
        return;
    }

    ++diagnostics_.scheduledCallbacks;
    enqueue(ScheduledEvent{
        .timestamp = timestamp,
        .sequence = nextSequence_++,
        .source = std::nullopt,
        .recipient = std::nullopt,
        .label = std::move(label),
        .settlementEligible = settlementEligible,
        .callback = std::move(complete),
    });
    recordQueueDepth();
}

void MarketOrchestrator::transmitMessage(AgentId source, AgentId destination,
    std::shared_ptr<const MessagePayload> payload, std::string label)
{
    if (!hasParticipant(source)) {
        throw std::invalid_argument("lobex message source is not a registered participant: " + std::to_string(source));
    }
    if (!payload) throw std::invalid_argument("lobex message payload must not be null");
    const auto settlementPolicy = settlementMessagePolicy(*payload);
    if (phase_ == SimulationPhase::Finished ||
        (phase_ == SimulationPhase::Settlement && !settlementPolicy.mayOriginate)) {
        return;
    }
    const auto sentAt = now();
    sendMessageWithLabel(source, destination, [this, source, destination, sentAt, payload = std::move(payload)] {
        auto* recipient = findMarketEntity(destination);
        if (recipient == nullptr) {
            return;
        }
        recipient->gateway().receive(Message{
            .source = source,
            .destination = destination,
            .sentAt = sentAt,
            .payload = *payload,
        });
        if (findAgent(destination) != nullptr) {
            if (const auto* marketData = std::get_if<MarketDataMessage>(payload.get())) {
                logAgentMarketData(destination, marketData->data);
            } else if (const auto* nbbo = std::get_if<NbboUpdateMessage>(payload.get())) {
                logAgentMarketData(destination, nbbo->data);
            } else if (const auto* marketEvent = std::get_if<OrderEventMessage>(payload.get())) {
                logAgentEvent(
                    destination,
                    marketEvent->marketId,
                    marketEvent->event,
                    "order_event");
            }
        }
    }, std::move(label), settlementPolicy.eligible);
}

void MarketOrchestrator::scheduleWake(AgentId agentId, Timestamp timestamp)
{
    if (phase_ != SimulationPhase::Trading || findAgent(agentId) == nullptr) {
        return;
    }
    scheduleMessage(std::max(timestamp, now()), id_, agentId, [this, agentId] {
        auto* target = findAgent(agentId);
        if (target == nullptr) {
            return;
        }
        target->wake(now());
        logAgentWake(*target);
        deliverExchangeEvents();
    }, "wake");
}

void MarketOrchestrator::scheduleAgentTimer(AgentId agentId, Timestamp timestamp, Callback callback)
{
    if (phase_ != SimulationPhase::Trading || findAgent(agentId) == nullptr) {
        return;
    }
    scheduleMessage(std::max(timestamp, now()), id_, agentId, std::move(callback), "agent_timer");
}

bool MarketOrchestrator::submitOrder(const MarketId& marketId, NewOrderRequest request)
{
    const auto target = venues_.find(marketId);
    auto* source = findMarketEntity(request.agentId);
    if (phase_ != SimulationPhase::Trading || target == venues_.end() ||
        source == nullptr || !target->second->venueAccess().canTrade(request.agentId)) {
        return false;
    }
    source->gateway().send(
        target->second->id(),
        SubmitOrderMessage{.marketId = marketId, .request = std::move(request), .routingContext = std::nullopt},
        "submit_order");
    return true;
}

bool MarketOrchestrator::cancelOrder(const MarketId& marketId, CancelRequest request)
{
    const auto target = venues_.find(marketId);
    auto* source = findMarketEntity(request.agentId);
    if (phase_ != SimulationPhase::Trading || target == venues_.end() ||
        source == nullptr || !target->second->venueAccess().canTrade(request.agentId)) {
        return false;
    }
    source->gateway().send(
        target->second->id(),
        CancelOrderMessage{.marketId = marketId, .request = request, .routingContext = std::nullopt},
        "cancel_order");
    return true;
}

bool MarketOrchestrator::replaceOrder(const MarketId& marketId, ReplaceOrderRequest request)
{
    const auto target = venues_.find(marketId);
    auto* source = findMarketEntity(request.agentId);
    if (phase_ != SimulationPhase::Trading || target == venues_.end() ||
        source == nullptr || !target->second->venueAccess().canTrade(request.agentId)) {
        return false;
    }
    source->gateway().send(
        target->second->id(),
        ReplaceOrderMessage{.marketId = marketId, .request = request, .routingContext = std::nullopt},
        "replace_order");
    return true;
}

bool MarketOrchestrator::requestMarketData(
    const MarketId& marketId,
    AgentId requester,
    const Symbol& symbol,
    std::uint64_t requestId,
    std::size_t depthLevels)
{
    const auto target = venues_.find(marketId);
    auto* source = findMarketEntity(requester);
    if (phase_ != SimulationPhase::Trading || target == venues_.end() ||
        source == nullptr || !target->second->venueAccess().isAdmitted(requester)) {
        return false;
    }
    source->gateway().send(
        target->second->id(),
        MarketDataRequestMessage{
            .marketId = marketId,
            .requester = requester,
            .symbol = symbol,
            .requestId = requestId,
            .depthLevels = depthLevels,
        },
        "market_data_request");
    return true;
}

bool MarketOrchestrator::subscribeMarketData(
    const MarketId& marketId,
    AgentId agentId,
    const Symbol& symbol,
    std::size_t depthLevels,
    Timestamp frequency)
{
    return subscribeMarketDataFeed(marketId, agentId, symbol,
        frequency == 0 ? MarketDataFeedType::AggregateDepth : MarketDataFeedType::SampledSnapshots,
        depthLevels, true, frequency);
}

bool MarketOrchestrator::unsubscribeMarketData(const MarketId& marketId, AgentId agentId, const Symbol& symbol)
{
    const auto aggregate = unsubscribeMarketDataFeed(
        marketId, agentId, symbol, MarketDataFeedType::AggregateDepth);
    const auto sampled = unsubscribeMarketDataFeed(
        marketId, agentId, symbol, MarketDataFeedType::SampledSnapshots);
    return aggregate || sampled;
}

bool MarketOrchestrator::subscribeMarketDataFeed(
    const MarketId& marketId,
    AgentId agentId,
    const Symbol& symbol,
    MarketDataFeedType feedType,
    std::size_t depthLevels,
    bool sendInitialSnapshot,
    Timestamp frequency)
{
    const auto target = venues_.find(marketId);
    auto* source = findMarketEntity(agentId);
    if (phase_ != SimulationPhase::Trading || target == venues_.end() ||
        source == nullptr || !target->second->venueAccess().canReceiveMarketData(agentId)) return false;
    source->gateway().send(
        target->second->id(),
        MarketDataSubscriptionMessage{
            .marketId = marketId,
            .subscriber = agentId,
            .symbol = symbol,
            .depthLevels = depthLevels,
            .frequency = frequency,
            .feedType = feedType,
            .sendInitialSnapshot = sendInitialSnapshot,
            .subscribe = true,
        },
        "market_data_feed_subscribe");
    return true;
}

bool MarketOrchestrator::unsubscribeMarketDataFeed(
    const MarketId& marketId,
    AgentId agentId,
    const Symbol& symbol,
    MarketDataFeedType feedType)
{
    const auto target = venues_.find(marketId);
    auto* source = findMarketEntity(agentId);
    if (phase_ != SimulationPhase::Trading || target == venues_.end() ||
        source == nullptr || !target->second->venueAccess().canReceiveMarketData(agentId)) return false;
    source->gateway().send(target->second->id(), MarketDataSubscriptionMessage{
        .marketId = marketId,
        .subscriber = agentId,
        .symbol = symbol,
        .feedType = feedType,
        .sendInitialSnapshot = false,
        .subscribe = false,
    }, "market_data_feed_unsubscribe");
    return true;
}

bool MarketOrchestrator::subscribeSipMarketData(
    AgentId sipAgentId,
    AgentId subscriberId,
    const Symbol& symbol,
    Timestamp frequency,
    const MarketId& expectedNbboMarketId)
{
    const auto* sip = dynamic_cast<SipAgent*>(findAgent(sipAgentId));
    if (phase_ != SimulationPhase::Trading || sip == nullptr ||
        (!expectedNbboMarketId.empty() && sip->nbboMarketId() != expectedNbboMarketId) ||
        findMarketEntity(subscriberId) == nullptr || symbol.empty()) {
        return false;
    }
    findMarketEntity(subscriberId)->gateway().send(
        sipAgentId,
        SipMarketDataSubscriptionMessage{
            .subscriber = subscriberId,
            .symbol = symbol,
            .frequency = frequency,
            .subscribe = true,
        },
        "sip_market_data_subscribe");
    return true;
}

bool MarketOrchestrator::unsubscribeSipMarketData(
    AgentId sipAgentId,
    AgentId subscriberId,
    const Symbol& symbol)
{
    if (phase_ != SimulationPhase::Trading || dynamic_cast<SipAgent*>(findAgent(sipAgentId)) == nullptr ||
        findMarketEntity(subscriberId) == nullptr || symbol.empty()) {
        return false;
    }
    findMarketEntity(subscriberId)->gateway().send(
        sipAgentId,
        SipMarketDataSubscriptionMessage{
            .subscriber = subscriberId,
            .symbol = symbol,
            .subscribe = false,
        },
        "sip_market_data_unsubscribe");
    return true;
}

void MarketOrchestrator::scheduleBatchClear(const MarketId& marketId, Timestamp timestamp)
{
    exchange(marketId).scheduleBatchClear(timestamp);
}

void MarketOrchestrator::prepareVenuesThrough(Timestamp horizon)
{
    for (const auto& marketId : marketIds()) {
        exchange(marketId).scheduleThrough(horizon);
    }
}

void MarketOrchestrator::deliverExchangeEvents()
{
    for (const auto& marketId : marketIds()) {
        exchange(marketId).dispatchPendingEvents();
    }
}

void MarketOrchestrator::run()
{
    if (stopped_) {
        return;
    }
    initializeAgents();
    prepareVenuesThrough(stopTime());
    runEventsUntil(stopTime());

    if (stopTime() == std::numeric_limits<Timestamp>::max()) {
        for (auto& [_, target] : venues_) {
            target->runUntilIdle();
            target->dispatchPendingEvents();
        }
        monitor();
        runEventsUntil(stopTime());
    }

    if (stopTime() != std::numeric_limits<Timestamp>::max() && now() >= stopTime()) {
        finalizeSettlement();
        stopAgents();
        recordTerminal();
    }
    flushDataSinks();
}

void MarketOrchestrator::runUntil(Timestamp timestamp)
{
    if (stopped_ || timestamp < now()) {
        return;
    }
    initializeAgents();
    prepareVenuesThrough(timestamp);
    runEventsUntil(std::min(timestamp, stopTime()));
    monitor();
    if (stopTime() != std::numeric_limits<Timestamp>::max() && now() == stopTime()) {
        finalizeSettlement();
        stopAgents();
        recordTerminal();
    }
    flushDataSinks();
}

BaseAgent* MarketOrchestrator::findAgent(AgentId agentId)
{
    const auto found = agentsById_.find(agentId);
    return found == agentsById_.end() ? nullptr : found->second;
}

const BaseAgent* MarketOrchestrator::findAgent(AgentId agentId) const
{
    const auto found = agentsById_.find(agentId);
    return found == agentsById_.end() ? nullptr : found->second;
}

BaseAgent* MarketOrchestrator::findMarketEntity(AgentId agentId)
{
    const auto found = participantsById_.find(agentId);
    return found == participantsById_.end() ? nullptr : found->second;
}

const BaseAgent* MarketOrchestrator::findMarketEntity(AgentId agentId) const
{
    const auto found = participantsById_.find(agentId);
    return found == participantsById_.end() ? nullptr : found->second;
}

Timestamp MarketOrchestrator::participantComputationDelay(AgentId agentId) const
{
    const auto* participant = findMarketEntity(agentId);
    return participant == nullptr ? 0 : participant->computationDelay();
}

void MarketOrchestrator::reserveParticipantId(AgentId agentId, const std::string& owner)
{
    if (agentId == 0) {
        throw std::invalid_argument("lobex participant id cannot be 0: " + owner);
    }
    if ((id_ != 0 && agentId == id_) || participantsById_.contains(agentId)) {
        throw std::invalid_argument("lobex duplicate participant id " + std::to_string(agentId) + ": " + owner);
    }
    participantAvailableTimes_.try_emplace(agentId, now());
}

void MarketOrchestrator::initializeMonitoredSymbols()
{
    std::unordered_set<Symbol> seen;
    for (const auto& market : config_.markets) {
        for (const auto& symbol : market.exchange.symbols) {
            if (!symbol.empty() && seen.insert(symbol).second) {
                monitoredSymbols_.push_back(symbol);
            }
        }
    }
}

void MarketOrchestrator::monitor()
{
    if (!config_.recording.enabled) {
        return;
    }
    ++diagnostics_.monitorSamples;
    recorder_.recordDiagnostics(now(), diagnostics_, queuedEvents());
    for (const auto& agent : agents_) {
        if (auto* trader = dynamic_cast<TradingAgent*>(agent.get())) {
            for (const auto& symbol : monitoredSymbols_) trader->reportState(symbol, "snapshot");
        }
    }
    if (config_.recording.writeBookSnapshots && (!lastBookSnapshotTimestamp_ || *lastBookSnapshotTimestamp_ != now())) {
        lastBookSnapshotTimestamp_ = now();
        for (auto& [_, venue] : venues_) {
            for (const auto& symbol : monitoredSymbols_) venue->reportBookSnapshot(symbol, config_.recording.depthLevels);
        }
    }
}

void MarketOrchestrator::recordTerminal()
{
    if (!terminalStateReported_) {
        terminalStateReported_ = true;
        for (const auto& agent : agents_) {
            if (auto* trader = dynamic_cast<TradingAgent*>(agent.get())) {
                for (const auto& symbol : monitoredSymbols_) trader->reportState(symbol, "final");
            }
        }
    }
    recorder_.recordTerminal();
}

void MarketOrchestrator::recordSimulationData(
    const MarketId& marketId, Timestamp recordedTimestamp, SimulationRecordPayload payload)
{
    const SimulationRecord record{
        .sessionSequence = nextSimulationRecordSequence_++,
        .recordedTimestamp = recordedTimestamp,
        .marketId = marketId,
        .payload = std::move(payload),
    };
    for (auto* sink : dataSinks_) sink->record(record);
}

void MarketOrchestrator::flushDataSinks()
{
    for (auto* sink : dataSinks_) sink->flush();
}

void MarketOrchestrator::logMessageTrace(
    const std::string& recordType,
    const ScheduledEvent& event,
    Timestamp deliveryTimestamp,
    std::size_t queueDepth)
{
    recordSimulationData({}, now(), MessageTraceRecord{
        .recordType = recordType,
        .scheduledTimestamp = event.timestamp,
        .deliveryTimestamp = deliveryTimestamp,
        .messageSequence = event.sequence,
        .source = event.source,
        .destination = event.recipient,
        .label = event.label,
        .queueDepth = queueDepth,
    });
}
void MarketOrchestrator::logAgentRecord(
    AgentId agentId,
    const std::string& recordType,
    const MarketId& marketId,
    const OrderEvent* event,
    const MarketData* data,
    const Symbol& stateSymbol)
{
    auto* agent = findMarketEntity(agentId);
    const auto& symbol = !stateSymbol.empty() || monitoredSymbols_.size() != 1
        ? stateSymbol
        : monitoredSymbols_.front();
    if (auto* trader = dynamic_cast<TradingAgent*>(agent); trader && !symbol.empty()) {
        trader->reportState(symbol, recordType);
    }
    recorder_.recordAgent(now(), agentId, agent ? agent->name() : std::string{},
        agent ? agent->type() : std::string{}, recordType, marketId, event, data, symbol);
}
void MarketOrchestrator::logAgentLifecycle(BaseAgent& agent, const std::string& recordType)
{
    logAgentRecord(agent.id(), recordType, {}, nullptr, nullptr, {});
}

void MarketOrchestrator::logAgentWake(BaseAgent& agent)
{
    logAgentRecord(agent.id(), "wake", {}, nullptr, nullptr, {});
}

void MarketOrchestrator::logAgentEvent(AgentId agentId, const MarketId& marketId, const OrderEvent& event, const std::string& recordType)
{
    logAgentRecord(agentId, recordType, marketId, &event, nullptr, eventSymbol(event));
}

void MarketOrchestrator::logAgentMarketData(AgentId agentId, const MarketData& data)
{
    logAgentRecord(agentId, "market_data", data.marketId, nullptr, &data, data.symbol);
}

void MarketOrchestrator::sendMessageWithLabel(
    AgentId source,
    AgentId destination,
    Callback callback,
    std::string label,
    bool settlementEligible)
{
    auto deliveryTime = dispatchingDeferredOutput_
        ? networkDeliveryTime(source, destination)
        : messageDeliveryTime(source, destination);
    const auto processingDelay = dispatchingDeferredOutput_ ? 0 : participantComputationDelay(source);
    if (processingDelay > std::numeric_limits<Timestamp>::max() - deliveryTime) {
        throw std::overflow_error("lobex message processing delay exceeds timestamp range");
    }
    deliveryTime += processingDelay;
    auto& previousDeliveryTime = lastMessageDeliveryByRoute_[MessageRoute{.source = source, .destination = destination}];
    deliveryTime = std::max(deliveryTime, previousDeliveryTime);
    previousDeliveryTime = deliveryTime;

    scheduleMessage(
        deliveryTime,
        source,
        destination,
        std::move(callback),
        std::move(label),
        settlementEligible);
}

void MarketOrchestrator::scheduleMessage(
    Timestamp timestamp,
    std::optional<AgentId> source,
    AgentId recipient,
    Callback callback,
    std::string label,
    bool settlementEligible)
{
    if (!callback) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule an empty message");
    }
    if (timestamp < now()) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule a message in the past");
    }
    ++diagnostics_.scheduledMessages;
    ScheduledEvent event{
        .timestamp = timestamp,
        .sequence = nextSequence_++,
        .source = source,
        .recipient = recipient,
        .label = std::move(label),
        .settlementEligible = settlementEligible,
        .callback = std::move(callback),
    };
    logMessageTrace("scheduled", event, 0, queuedEvents() + 1);
    enqueue(std::move(event));
    recordQueueDepth();
}

void MarketOrchestrator::enqueue(ScheduledEvent event)
{
    if (event.timestamp < now()) {
        throw std::invalid_argument("lobex market orchestrator cannot schedule an event in the past");
    }
    events_.push(std::move(event));
}

void MarketOrchestrator::recordQueueDepth()
{
    diagnostics_.maxQueueDepth = std::max(diagnostics_.maxQueueDepth, queuedEvents());
}

Timestamp MarketOrchestrator::networkDeliveryTime(AgentId source, AgentId destination)
{
    const auto delay = latencyModel_->sampleDelay(source, destination);
    if (delay > std::numeric_limits<Timestamp>::max() - now()) {
        throw std::overflow_error("lobex network delivery time exceeds timestamp range");
    }
    return now() + delay;
}

Timestamp MarketOrchestrator::messageDeliveryTime(AgentId source, AgentId destination)
{
    const auto delivery = networkDeliveryTime(source, destination);
    if (defaultComputationDelay() > std::numeric_limits<Timestamp>::max() - delivery) {
        throw std::overflow_error("lobex message delivery time exceeds timestamp range");
    }
    return delivery + defaultComputationDelay();
}

void MarketOrchestrator::runEventsUntil(Timestamp timestamp)
{
    if (timestamp < now_) return;
    while (!events_.empty() && events_.top().timestamp <= timestamp) {
        auto event = events_.top();
        events_.pop();
        now_ = event.timestamp;
        dispatchScheduledEvent(std::move(event));
    }
    if (timestamp != std::numeric_limits<Timestamp>::max() ||
        stopTime() != std::numeric_limits<Timestamp>::max()) {
        now_ = timestamp;
    }
}

void MarketOrchestrator::runSettlementEvents()
{
    while (!events_.empty()) {
        auto event = events_.top();
        events_.pop();
        if (!event.settlementEligible) continue;
        now_ = event.timestamp;
        dispatchScheduledEvent(std::move(event));
    }
}

void MarketOrchestrator::dispatchScheduledEvent(ScheduledEvent event)
{
    if (phase_ != SimulationPhase::Trading && !event.settlementEligible) {
        return;
    }
    if (event.recipient) {
        const auto available = agentAvailableTime(*event.recipient);
        if (available > now()) {
            ++diagnostics_.requeuedMessages;
            logMessageTrace("requeued", event, available, queuedEvents() + 1);
            event.timestamp = available;
            event.sequence = nextSequence_++;
            enqueue(std::move(event));
            recordQueueDepth();
            return;
        }
    }

    ++diagnostics_.dispatchedCallbacks;
    if (event.recipient) {
        ++diagnostics_.deliveredMessages;
        logMessageTrace("delivered", event, now(), queuedEvents());
    }
    event.callback();
    if (event.recipient) {
        auto available = std::max(agentAvailableTime(*event.recipient), now());
        const auto processingDelay = participantComputationDelay(*event.recipient);
        const auto defaultDelay = defaultComputationDelay();
        if (processingDelay > std::numeric_limits<Timestamp>::max() - available ||
            defaultDelay > std::numeric_limits<Timestamp>::max() - available - processingDelay) {
            throw std::overflow_error("lobex participant availability exceeds timestamp range");
        }
        participantAvailableTimes_[*event.recipient] = available + processingDelay + defaultDelay;
    }
    if (phase_ == SimulationPhase::Trading) {
        monitor();
    }
}

bool MarketOrchestrator::LaterFirst::operator()(
    const ScheduledEvent& lhs, const ScheduledEvent& rhs) const
{
    if (lhs.timestamp != rhs.timestamp) return lhs.timestamp > rhs.timestamp;
    return lhs.sequence > rhs.sequence;
}

void MarketOrchestrator::initializeAgents()
{
    if (initialized_) {
        return;
    }
    config_.oracle->attachRecording(this, [this](const FundamentalRecord& value) {
        // Later forecasts can advance the oracle past close; retain F_T without querying it.
        if (value.timestamp == stopTime()) terminalFundamentals_.insert_or_assign(value.symbol, value);
        recordSimulationData({}, now(), value);
    });
    initialized_ = true;

    for (auto& [_, target] : venues_) {
        target->onSimulationInitializing(*this);
        logAgentLifecycle(*target, "simulation_initializing");
    }
    for (auto& agent : agents_) {
        agent->onSimulationInitializing(*this);
        logAgentLifecycle(*agent, "simulation_initializing");
    }

    for (auto& [_, target] : venues_) {
        target->onSimulationStarting(now());
        logAgentLifecycle(*target, "simulation_starting");
    }
    for (auto& agent : agents_) {
        agent->onSimulationStarting(now());
        logAgentLifecycle(*agent, "simulation_starting");
    }
}

void MarketOrchestrator::finalizeSettlement()
{
    if (phase_ != SimulationPhase::Trading) {
        return;
    }

    phase_ = SimulationPhase::Settlement;
    for (const auto& marketId : marketIds()) {
        auto& target = exchange(marketId);
        target.advanceTo(stopTime());
        target.close();
        target.dispatchPendingEvents();
    }
    runSettlementEvents();
    phase_ = SimulationPhase::Finished;
    monitor();
}

void MarketOrchestrator::stopAgents()
{
    if (stopped_) {
        return;
    }
    stopped_ = true;

    for (auto& agent : agents_) {
        agent->onSimulationStopping();
        logAgentLifecycle(*agent, "simulation_stopping");
    }
    for (auto& [_, target] : venues_) {
        target->onSimulationStopping();
        logAgentLifecycle(*target, "simulation_stopping");
    }

    for (auto& agent : agents_) {
        agent->onSimulationTerminating();
        logAgentLifecycle(*agent, "simulation_terminating");
    }
    for (auto& [_, target] : venues_) {
        target->onSimulationTerminating();
        logAgentLifecycle(*target, "simulation_terminating");
    }
}

bool MarketOrchestrator::MessageRoute::operator==(const MessageRoute& other) const
{
    return source == other.source && destination == other.destination;
}

std::size_t MarketOrchestrator::MessageRouteHash::operator()(const MessageRoute& route) const
{
    return std::hash<AgentId>{}(route.source) ^ (std::hash<AgentId>{}(route.destination) << 1U);
}

}
