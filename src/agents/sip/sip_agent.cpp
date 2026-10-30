#include "lobex/agents/sip/sip_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace lobex {

SipAgent::SipAgent(AgentId id, std::string name, SipAgentConfig config)
    : BaseAgent(id, std::move(name), "SipAgent"),
      config_(std::move(config))
{
    if (config_.symbols.empty() ||
        std::any_of(config_.symbols.begin(), config_.symbols.end(), [](const Symbol& symbol) {
            return symbol.empty();
        })) {
        throw std::invalid_argument("SipAgent requires non-empty symbols");
    }
}

const MarketId& SipAgent::nbboMarketId() const
{
    return config_.nbboMarketId;
}

const SipAgentConfig& SipAgent::config() const
{
    return config_;
}

std::optional<MarketData> SipAgent::nbbo(const Symbol& symbol) const
{
    const auto found = nbboBySymbol_.find(symbol);
    return found == nbboBySymbol_.end() ? std::nullopt : std::optional<MarketData>{found->second.data};
}

void SipAgent::onSimulationStarting(Timestamp startTime)
{
    (void)startTime;
    for (const auto& marketId : orchestrator().marketIds()) {
        (void)orchestrator().exchange(marketId).admitParticipant(
            id(), VenuePermissions{.marketData = true});
        for (const auto& symbol : config_.symbols) {
            orchestrator().subscribeMarketDataFeed(
                marketId,
                id(),
                symbol,
                MarketDataFeedType::VenueBbo,
                1,
                true);
        }
    }
}

void SipAgent::wake(Timestamp timestamp)
{
    (void)timestamp;
}

void SipAgent::onMessage(const Message& message)
{
    if (const auto* subscription = std::get_if<SipMarketDataSubscriptionMessage>(&message.payload)) {
        if (message.source != subscription->subscriber || subscription->symbol.empty()) {
            return;
        }
        if (!subscription->subscribe) {
            const auto subscriber = subscribers_.find(subscription->subscriber);
            if (subscriber == subscribers_.end()) {
                return;
            }
            subscriber->second.erase(subscription->symbol);
            if (subscriber->second.empty()) {
                subscribers_.erase(subscriber);
            }
            return;
        }
        subscribers_[subscription->subscriber][subscription->symbol] = Subscription{
            .frequency = subscription->frequency,
            .lastSent = std::nullopt,
        };
        if (const auto cached = nbboBySymbol_.find(subscription->symbol); cached != nbboBySymbol_.end()) {
            subscribers_[subscription->subscriber][subscription->symbol].lastSent = orchestrator().now();
            sendMessage(subscription->subscriber, cached->second, "sip_market_data_initial");
        }
        return;
    }
    BaseAgent::onMessage(message);
}

void SipAgent::onMarketData(const MarketData& data)
{
    if (data.marketId == config_.nbboMarketId) {
        return;
    }
    auto& byVenue = venueData_[data.symbol];
    const auto previous = byVenue.find(data.marketId);
    if (previous != byVenue.end()) {
        const auto previousSequence = previous->second.sourceSequence;
        if (previousSequence != 0 &&
            (data.sourceSequence == 0 || data.sourceSequence <= previousSequence)) {
            return;
        }
        if (previousSequence == 0 && data.sourceSequence == 0 &&
            data.timestamp < previous->second.timestamp) {
            return;
        }
    }
    byVenue[data.marketId] = data;
    scheduleNbboPublication(data.symbol);
}

void SipAgent::scheduleNbboPublication(const Symbol& symbol)
{
    if (!hasOrchestrator()) {
        return;
    }
    auto consolidated = computeNbbo(symbol);
    if (!consolidated) {
        return;
    }
    if (config_.nbboComputationDelay > std::numeric_limits<Timestamp>::max() - orchestrator().now()) {
        throw std::overflow_error("lobex SIP NBBO computation delay exceeds timestamp range");
    }
    const auto completionTime = orchestrator().now() + config_.nbboComputationDelay;
    consolidated->timestamp = completionTime;
    auto protectedQuotes = venueQuotes(symbol);
    orchestrator().scheduleDeferredOutput(
        completionTime,
        [this, data = std::move(*consolidated), protectedQuotes = std::move(protectedQuotes)]() mutable {
            publishNbbo(std::move(data), std::move(protectedQuotes));
        },
        "sip_nbbo_release");
}

void SipAgent::publishNbbo(MarketData data, std::vector<MarketData> venueQuotes)
{
    const auto symbol = data.symbol;
    nbboBySymbol_[symbol] = NbboUpdateMessage{.data = data, .venueQuotes = venueQuotes};
    for (auto& [subscriber, bySymbol] : subscribers_) {
        const auto found = bySymbol.find(symbol);
        if (found == bySymbol.end()) {
            continue;
        }
        auto& subscription = found->second;
        if (subscription.lastSent && subscription.frequency != 0 &&
            orchestrator().now() < *subscription.lastSent + subscription.frequency) {
            continue;
        }
        subscription.lastSent = orchestrator().now();
        sendMessage(
            subscriber,
            NbboUpdateMessage{.data = data, .venueQuotes = venueQuotes},
            "sip_market_data");
    }
}

std::optional<MarketData> SipAgent::computeNbbo(const Symbol& symbol) const
{
    const auto foundSymbol = venueData_.find(symbol);
    if (foundSymbol == venueData_.end()) {
        return std::nullopt;
    }

    MarketData nbbo{
        .marketId = config_.nbboMarketId,
        .symbol = symbol,
        .bestBidMarketId = {},
        .bestAskMarketId = {},
        .bidDepth = {},
        .askDepth = {},
        .bidOrders = {},
        .askOrders = {},
    };

    for (const auto& [marketId, data] : foundSymbol->second) {
        if (data.hasBestBid &&
            (!nbbo.hasBestBid || data.bestBidPrice > nbbo.bestBidPrice ||
             (data.bestBidPrice == nbbo.bestBidPrice && marketId < nbbo.bestBidMarketId))) {
            nbbo.hasBestBid = true;
            nbbo.bestBidMarketId = marketId;
            nbbo.bestBidOrderId = data.bestBidOrderId;
            nbbo.bestBidPrice = data.bestBidPrice;
            nbbo.bestBidQuantity = data.bestBidQuantity;
        }

        if (data.hasBestAsk &&
            (!nbbo.hasBestAsk || data.bestAskPrice < nbbo.bestAskPrice ||
             (data.bestAskPrice == nbbo.bestAskPrice && marketId < nbbo.bestAskMarketId))) {
            nbbo.hasBestAsk = true;
            nbbo.bestAskMarketId = marketId;
            nbbo.bestAskOrderId = data.bestAskOrderId;
            nbbo.bestAskPrice = data.bestAskPrice;
            nbbo.bestAskQuantity = data.bestAskQuantity;
        }

    }

    if (nbbo.hasBestBid) {
        nbbo.bidDepth.push_back(DepthLevel{.price = nbbo.bestBidPrice, .quantity = nbbo.bestBidQuantity});
    }
    if (nbbo.hasBestAsk) {
        nbbo.askDepth.push_back(DepthLevel{.price = nbbo.bestAskPrice, .quantity = nbbo.bestAskQuantity});
    }
    return nbbo;
}

std::vector<MarketData> SipAgent::venueQuotes(const Symbol& symbol) const
{
    std::vector<MarketData> result;
    const auto found = venueData_.find(symbol);
    if (found == venueData_.end()) {
        return result;
    }
    result.reserve(found->second.size());
    for (const auto& [marketId, data] : found->second) {
        (void)marketId;
        result.push_back(data);
    }
    return result;
}

}
