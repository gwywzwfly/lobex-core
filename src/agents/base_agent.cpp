#include "lobex/agents/base_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/messages/agent_messages.hpp"

#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

namespace lobex {
namespace {

[[nodiscard]] std::uint64_t stableHash(std::string_view value)
{
    std::uint64_t result = 14695981039346656037ULL;
    for (const auto ch : value) {
        result ^= static_cast<unsigned char>(ch);
        result *= 1099511628211ULL;
    }
    return result;
}

[[nodiscard]] std::uint64_t mixSeed(std::uint64_t value)
{
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}

}

BaseAgent::BaseAgent(AgentId id, std::string name, std::string type)
    : id_(id), name_(std::move(name)), type_(std::move(type)), gateway_(*this), rng_(mixSeed(id))
{
}

AgentId BaseAgent::id() const
{
    return id_;
}

const std::string& BaseAgent::name() const
{
    return name_;
}

const std::string& BaseAgent::type() const
{
    return type_;
}

MessageGateway& BaseAgent::gateway()
{
    return gateway_;
}

const MessageGateway& BaseAgent::gateway() const
{
    return gateway_;
}

void BaseAgent::setRandomStreamIdentity(std::string identity)
{
    if (randomStreamInitialized_) {
        throw std::logic_error("lobex random stream identity cannot change after attachment");
    }
    if (identity.empty()) {
        throw std::invalid_argument("lobex random stream identity cannot be empty");
    }
    randomStreamIdentity_ = std::move(identity);
}

void BaseAgent::setRandomStreamNamespace(std::string streamNamespace)
{
    if (randomStreamInitialized_ || streamNamespace.empty()) {
        throw std::logic_error("Random stream namespace must be configured before initialization");
    }
    randomStreamNamespace_ = std::move(streamNamespace);
}

void BaseAgent::initializeRandomStream(std::uint64_t sessionSeed)
{
    const auto& streamNamespace = randomStreamNamespace_.empty() ? type_ : randomStreamNamespace_;
    const auto identity = randomStreamIdentity_.empty()
        ? streamNamespace + ":id:" + std::to_string(id_)
        : streamNamespace + ":" + randomStreamIdentity_;
    randomStreamId_ = stableHash(identity);
    rng_.seed(mixSeed(sessionSeed ^ randomStreamId_));
    randomStreamInitialized_ = true;
}

void BaseAgent::onSimulationInitializing(MarketOrchestrator& orchestrator)
{
    orchestrator_ = &orchestrator;
}

void BaseAgent::onSimulationStarting(Timestamp startTime)
{
    (void)startTime;
}

void BaseAgent::onSimulationStopping()
{
}

void BaseAgent::onSimulationTerminating()
{
}

void BaseAgent::onMessage(const Message& message)
{
    if (const auto* marketEvent = std::get_if<OrderEventMessage>(&message.payload)) {
        onMarketEvent(marketEvent->marketId, marketEvent->event);
        return;
    }
    if (const auto* marketData = std::get_if<MarketDataMessage>(&message.payload)) {
        onMarketData(marketData->data);
        return;
    }
    if (const auto* mutation = std::get_if<MarketDataIncrementalMessage>(&message.payload)) {
        onMarketDataMutation(*mutation);
        return;
    }
    if (const auto* history = std::get_if<OrderHistoryMessage>(&message.payload)) {
        onOrderHistory(*history);
        return;
    }
    if (const auto* depth = std::get_if<DepthUpdateMessage>(&message.payload)) {
        onDepthUpdate(*depth);
        return;
    }
    if (const auto* trade = std::get_if<TradePrintMessage>(&message.payload)) {
        onTradePrint(*trade);
        return;
    }
    if (const auto* bbo = std::get_if<VenueBboUpdateMessage>(&message.payload)) {
        onVenueBbo(*bbo);
        return;
    }
    if (const auto* status = std::get_if<MarketStatusMessage>(&message.payload)) {
        onMarketStatus(*status);
        return;
    }
    if (const auto* batch = std::get_if<BatchAuctionMessage>(&message.payload)) {
        onBatchAuction(*batch);
        return;
    }
    if (const auto* nbbo = std::get_if<NbboUpdateMessage>(&message.payload)) {
        onMarketData(nbbo->data);
    }
}

Timestamp BaseAgent::computationDelay() const
{
    return 0;
}

void BaseAgent::onMarketEvent(const MarketId& marketId, const OrderEvent& event)
{
    (void)marketId;
    (void)event;
}

void BaseAgent::onMarketData(const MarketData& data)
{
    (void)data;
}

void BaseAgent::onMarketDataMutation(const MarketDataIncrementalMessage& message)
{
    (void)message;
}

void BaseAgent::onOrderHistory(const OrderHistoryMessage& message)
{
    (void)message;
}

void BaseAgent::onDepthUpdate(const DepthUpdateMessage& message)
{
    (void)message;
}

void BaseAgent::onTradePrint(const TradePrintMessage& message)
{
    (void)message;
}

void BaseAgent::onVenueBbo(const VenueBboUpdateMessage& message)
{
    onMarketData(message.data);
}

void BaseAgent::onMarketStatus(const MarketStatusMessage& message)
{
    (void)message;
}

void BaseAgent::onBatchAuction(const BatchAuctionMessage& message)
{
    (void)message;
}

bool BaseAgent::hasOrchestrator() const
{
    return orchestrator_ != nullptr;
}

MarketOrchestrator& BaseAgent::orchestrator()
{
    if (orchestrator_ == nullptr) {
        throw std::logic_error("lobex agent is not attached to a market orchestrator");
    }
    return *orchestrator_;
}

const MarketOrchestrator& BaseAgent::orchestrator() const
{
    if (orchestrator_ == nullptr) {
        throw std::logic_error("lobex agent is not attached to a market orchestrator");
    }
    return *orchestrator_;
}

Timestamp BaseAgent::currentTime() const
{
    return orchestrator().now();
}

std::uint64_t BaseAgent::randomStreamId() const
{
    return randomStreamId_;
}

std::mt19937_64& BaseAgent::rng()
{
    return rng_;
}

void BaseAgent::scheduleWake(Timestamp timestamp)
{
    orchestrator().scheduleWake(id(), timestamp);
}

void BaseAgent::sendMessage(AgentId recipient, MessagePayload payload, std::string label)
{
    gateway_.send(recipient, std::move(payload), std::move(label));
}

}
