#include "lobex/agents/trading/strategies/latency_arbitrage_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lobex {

LatencyArbitrageAgent::LatencyArbitrageAgent(LatencyArbitrageAgentConfig config)
    : TradingAgent(config.id, config.name, "LatencyArbitrageAgent"),
      config_(std::move(config))
{
    requireSymbol(config_.symbol);
    if (!std::isfinite(config_.alpha) || config_.alpha < 0.0) {
        throw std::invalid_argument("LatencyArbitrageAgent alpha must be finite and nonnegative");
    }
    if (config_.maxTargetPrice < 0) {
        throw std::invalid_argument("LatencyArbitrageAgent maxTargetPrice must be nonnegative");
    }
    if (!std::isfinite(config_.protectedSpreadFraction) ||
        config_.protectedSpreadFraction < 0.0 || config_.protectedSpreadFraction > 1.0) {
        throw std::invalid_argument(
            "LatencyArbitrageAgent protectedSpreadFraction must be between zero and one");
    }
    if (!std::isfinite(config_.limitPriceBias) ||
        config_.limitPriceBias < -1.0 || config_.limitPriceBias > 1.0) {
        throw std::invalid_argument(
            "LatencyArbitrageAgent limitPriceBias must be between negative one and one");
    }
}

const LatencyArbitrageAgentConfig& LatencyArbitrageAgent::config() const
{
    return config_;
}

const LatencyArbitrageAgentStats& LatencyArbitrageAgent::stats() const
{
    return stats_;
}

void LatencyArbitrageAgent::onSimulationStarting(Timestamp startTime)
{
    ensureConfiguredMarkets();
    TradingAgent::onSimulationStarting(startTime);
    for (const auto& marketId : tradingMarkets()) {
        if (config_.subscribeLocalBbo) {
            subscribeMarketData(marketId, config_.symbol, std::max<std::size_t>(1, config_.depthLevels), config_.marketDataFrequency);
        }
    }
}

void LatencyArbitrageAgent::wake(Timestamp timestamp)
{
    (void)timestamp;
    for (std::size_t index = 0; index < tradingMarkets().size(); ++index) {
        requestMarketData(tradingMarkets()[index], config_.symbol, index + 1, std::max<std::size_t>(1, config_.depthLevels));
    }
    evaluate();
}

void LatencyArbitrageAgent::onMarketDataReceived(const MarketData& data)
{
    if (data.symbol != config_.symbol) {
        return;
    }
    if (std::find(tradingMarkets().begin(), tradingMarkets().end(), data.marketId) == tradingMarkets().end()) {
        return;
    }
    venueData_[data.marketId] = data;
    evaluate();
}

void LatencyArbitrageAgent::onOrderEvent(const MarketId& marketId, const OrderEvent& event)
{
    if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted != nullptr && accepted->agentId == id()) {
        const auto pending = pendingByUserRef_.find(accepted->userRef);
        if (pending != pendingByUserRef_.end()) {
            liveLegs_[LegKey{.marketId = marketId, .userRef = accepted->userRef}] = pending->second;
            pendingByUserRef_.erase(pending);
        }
        clearInFlightIfResolved();
        return;
    }

    if (const auto* rejected = std::get_if<OrderRejected>(&event); rejected != nullptr && rejected->agentId == id()) {
        pendingByUserRef_.erase(rejected->userRef);
        if (!openOrder(marketId, rejected->userRef)) {
            liveLegs_.erase(LegKey{.marketId = marketId, .userRef = rejected->userRef});
        }
        clearInFlightIfResolved();
        return;
    }

    if (const auto* canceled = std::get_if<OrderCanceled>(&event); canceled != nullptr && canceled->agentId == id()) {
        if (!openOrder(marketId, canceled->userRef)) {
            liveLegs_.erase(LegKey{.marketId = marketId, .userRef = canceled->userRef});
        }
        clearInFlightIfResolved();
        return;
    }

    const auto* executed = std::get_if<OrderExecuted>(&event);
    if (executed == nullptr || executed->agentId != id()) {
        return;
    }

    const auto leg = liveLegs_.find(LegKey{.marketId = marketId, .userRef = executed->userRef});
    if (leg == liveLegs_.end()) {
        return;
    }

    if (leg->second == Side::Buy) {
        ++stats_.buyLegExecutions;
    } else {
        ++stats_.sellLegExecutions;
    }
    if (!openOrder(marketId, executed->userRef)) {
        liveLegs_.erase(leg);
    }
    clearInFlightIfResolved();
}

std::optional<LatencyArbitrageAgent::Opportunity> LatencyArbitrageAgent::findOpportunity()
{
    const MarketData* bestBid = nullptr;
    const MarketData* bestAsk = nullptr;

    for (const auto& [_, data] : venueData_) {
        if (data.symbol != config_.symbol) {
            continue;
        }
        if (data.hasBestBid && quoteSideSafe(data, Side::Buy) &&
            (bestBid == nullptr || data.bestBidPrice > bestBid->bestBidPrice ||
             (data.bestBidPrice == bestBid->bestBidPrice && data.marketId < bestBid->marketId))) {
            bestBid = &data;
        }
        if (data.hasBestAsk && quoteSideSafe(data, Side::Sell) &&
            (bestAsk == nullptr || data.bestAskPrice < bestAsk->bestAskPrice ||
             (data.bestAskPrice == bestAsk->bestAskPrice && data.marketId < bestAsk->marketId))) {
            bestAsk = &data;
        }
    }

    if (bestBid == nullptr || bestAsk == nullptr || bestBid->marketId == bestAsk->marketId) {
        return std::nullopt;
    }
    const auto threshold =
        (1.0L + static_cast<long double>(config_.alpha)) *
        static_cast<long double>(bestAsk->bestAskPrice);
    if (static_cast<long double>(bestBid->bestBidPrice) <= threshold) {
        return std::nullopt;
    }
    if (config_.maxTargetPrice != 0 && bestAsk->bestAskPrice > config_.maxTargetPrice) {
        return std::nullopt;
    }

    const auto quantity = std::min({config_.maxOrderQuantity, bestBid->bestBidQuantity, bestAsk->bestAskQuantity});
    if (quantity == 0) {
        return std::nullopt;
    }

    const auto spread = bestBid->bestBidPrice - bestAsk->bestAskPrice;
    const auto protectedTicks = std::min(
        spread,
        static_cast<Price>(std::ceil(
            static_cast<long double>(spread) * config_.protectedSpreadFraction)));
    const auto concessionTicks = spread - protectedTicks;
    const auto buyShare = (static_cast<long double>(config_.limitPriceBias) + 1.0L) / 2.0L;
    const auto buyConcession = std::min(
        concessionTicks,
        static_cast<Price>(std::round(
            static_cast<long double>(concessionTicks) * buyShare)));
    const auto sellConcession = concessionTicks - buyConcession;

    return Opportunity{
        .askMarket = bestAsk->marketId,
        .bidMarket = bestBid->marketId,
        .buyLimit = bestAsk->bestAskPrice + buyConcession,
        .sellLimit = bestBid->bestBidPrice - sellConcession,
        .quantity = quantity,
    };
}

bool LatencyArbitrageAgent::quoteSideSafe(const MarketData& data, Side side) const
{
    const auto& safeTimes = side == Side::Buy ? safeBidUntil_ : safeAskUntil_;
    const auto found = safeTimes.find(data.marketId);
    return found == safeTimes.end() || data.timestamp >= found->second;
}

void LatencyArbitrageAgent::evaluate()
{
    if (inFlight_) {
        return;
    }

    const auto opportunity = findOpportunity();
    if (!opportunity) {
        return;
    }

    ++stats_.opportunitiesObserved;
    submitPair(*opportunity);
}

void LatencyArbitrageAgent::submitPair(const Opportunity& opportunity)
{
    rememberSafeTimes(opportunity);
    inFlight_ = true;

    orchestrator().schedule(orchestrator().now() + config_.routeDelay, [this, opportunity] {
        const auto buyUserRef = placeLimitOrder(opportunity.askMarket, config_.symbol,
            Side::Buy, opportunity.quantity, opportunity.buyLimit, TimeInForce::ImmediateOrCancel);
        const auto sellUserRef = placeLimitOrder(opportunity.bidMarket, config_.symbol,
            Side::Sell, opportunity.quantity, opportunity.sellLimit, TimeInForce::ImmediateOrCancel);
        if (buyUserRef != 0) {
            pendingByUserRef_[buyUserRef] = Side::Buy;
        }
        if (sellUserRef != 0) {
            pendingByUserRef_[sellUserRef] = Side::Sell;
        }
        if (buyUserRef != 0 && sellUserRef != 0) {
            ++stats_.submittedPairs;
        }
        clearInFlightIfResolved();
    });
}

void LatencyArbitrageAgent::clearInFlightIfResolved()
{
    if (inFlight_ && pendingByUserRef_.empty() && liveLegs_.empty()) {
        inFlight_ = false;
    }
}

void LatencyArbitrageAgent::rememberSafeTimes(const Opportunity& opportunity)
{
    const auto safeUntil = orchestrator().now() + config_.quoteSafeDelay;
    safeAskUntil_[opportunity.askMarket] = safeUntil;
    safeBidUntil_[opportunity.bidMarket] = safeUntil;
}

void LatencyArbitrageAgent::ensureConfiguredMarkets()
{
    if (tradingMarkets().size() < 2) {
        throw std::invalid_argument("LatencyArbitrageAgent requires at least two tradingMarkets");
    }
}

bool LatencyArbitrageAgent::LegKey::operator==(const LegKey& other) const
{
    return marketId == other.marketId && userRef == other.userRef;
}

std::size_t LatencyArbitrageAgent::LegKeyHash::operator()(const LegKey& key) const
{
    return std::hash<MarketId>{}(key.marketId) ^ (std::hash<UserRef>{}(key.userRef) << 1U);
}

}
