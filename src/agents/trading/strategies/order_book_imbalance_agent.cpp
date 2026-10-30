#include "lobex/agents/trading/strategies/order_book_imbalance_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace lobex {

OrderBookImbalanceAgent::OrderBookImbalanceAgent(AgentId id, std::string name, Symbol symbol,
    OrderBookImbalanceConfig config, Cash startingCash)
    : TradingAgent(id, std::move(name), "OrderBookImbalanceAgent", startingCash),
      symbol_(std::move(symbol)), config_(config)
{
    requireSymbol(symbol_);
    if (config_.depthLevels == 0 || !std::isfinite(config_.entryThreshold) ||
        config_.entryThreshold < 0 || config_.entryThreshold >= 0.5 ||
        !std::isfinite(config_.trailDistance) || config_.trailDistance <= 0 || config_.trailDistance >= 1 ||
        config_.targetQuantity == 0 || config_.targetQuantity > static_cast<Quantity>(std::numeric_limits<Position>::max() / 2) ||
        startingCash < 0) {
        throw std::invalid_argument("OBI requires positive depth/quantity, 0 <= entryThreshold < 0.5, 0 < trailDistance < 1 and nonnegative cash");
    }
    setRiskLimits({
        .enforceCash = false,
        .allowShort = true,
        .maxOrderQuantity = std::nullopt,
        .maxLongPosition = static_cast<Position>(config_.targetQuantity),
        .maxShortPosition = static_cast<Position>(config_.targetQuantity)});
}

void OrderBookImbalanceAgent::onSimulationStarting(Timestamp startTime)
{
    (void)singleTradingMarket();
    TradingAgent::onSimulationStarting(startTime);
    if (startTime <= orchestrator().stopTime() && config_.startDelay <= orchestrator().stopTime() - startTime) {
        scheduleWake(startTime + config_.startDelay);
    }
}

void OrderBookImbalanceAgent::wake(Timestamp)
{
    if (subscribed_) return;
    subscribed_ = subscribeMarketData(singleTradingMarket(), symbol_, config_.depthLevels,
                                     config_.marketDataFrequency);
    if (subscribed_) requestFreshDepth();
}

void OrderBookImbalanceAgent::requestFreshDepth()
{
    if (pendingRequestId_ || currentTime() > orchestrator().stopTime()) return;
    pendingRequestId_ = nextRequestId_++;
    if (!requestMarketData(singleTradingMarket(), symbol_, *pendingRequestId_, config_.depthLevels)) {
        pendingRequestId_.reset();
    }
}

void OrderBookImbalanceAgent::onMarketDataReceived(const MarketData& data)
{
    if (!subscribed_ || data.marketId != singleTradingMarket() || data.symbol != symbol_ ||
        data.timestamp > currentTime()) return;
    if (data.requestId != 0) {
        if (!pendingRequestId_ || data.requestId != *pendingRequestId_) return;
        pendingRequestId_.reset();
    } else if (pendingRequestId_) {
        return;
    }
    if (lastReceivedTimestamp_ && data.timestamp < *lastReceivedTimestamp_) return;
    lastReceivedTimestamp_ = data.timestamp;

    if (lastDecisionTimestamp_ && data.timestamp <= *lastDecisionTimestamp_) return;
    if (pendingOrderCount() != 0 || openOrderCount() != 0) {
        if (!cancelRequested_) {
            cancelRequested_ = true;
            cancelAllOrders();
        }
        return;
    }
    cancelRequested_ = false;
    lastDecisionTimestamp_ = data.timestamp;
    const auto volume = [this](const auto& depth) {
        long double total = 0;
        for (std::size_t i = 0; i < std::min(config_.depthLevels, depth.size()); ++i) {
            if (depth[i].price > 0) total += static_cast<long double>(depth[i].quantity);
        }
        return total;
    };
    const auto bid = volume(data.bidDepth), ask = volume(data.askDepth);
    if (bid == 0 || ask == 0) {
        lastBidFraction_.reset();
        return;
    }
    lastBidFraction_ = static_cast<double>(bid / (bid + ask));
    updateTarget(*lastBidFraction_);
    const auto inventory = holdings(symbol_);

    if (inventory > std::numeric_limits<Position>::max() / 2 ||
        inventory < -std::numeric_limits<Position>::max() / 2) {
        throw std::overflow_error("OBI holdings exceed the supported target-difference range");
    }
    const auto delta = targetPosition_ - inventory;
    if (delta == 0) return;
    const auto side = delta > 0 ? Side::Buy : Side::Sell;
    const auto quantity = static_cast<Quantity>(delta > 0 ? delta : -delta);
    if (const auto price = requiredPrice(data, side, quantity)) {

        placeLimitOrder(data.marketId, symbol_, side, quantity, *price, TimeInForce::Day, *price);
    }
}

void OrderBookImbalanceAgent::updateTarget(double fraction)
{
    const auto inventory = holdings(symbol_);
    const auto size = static_cast<Position>(config_.targetQuantity);
    if (inventory == 0) {
        trailingSide_ = 0;
        trailingStop_.reset();
        targetPosition_ = 0;
        if (exiting_) {
            exiting_ = false;
            return;
        }
        if (fraction < 0.5 - config_.entryThreshold) {
            targetPosition_ = size;
            trailingSide_ = 1;
            trailingStop_ = fraction + config_.trailDistance;
        } else if (fraction > 0.5 + config_.entryThreshold) {
            targetPosition_ = -size;
            trailingSide_ = -1;
            trailingStop_ = fraction - config_.trailDistance;
        }
        return;
    }
    const Position side = inventory > 0 ? 1 : -1;
    if (trailingSide_ != side || !trailingStop_) {
        trailingSide_ = side;
        trailingStop_ = fraction + (side > 0 ? config_.trailDistance : -config_.trailDistance);
    }
    if (!exiting_) {
        if (side > 0) {
            trailingStop_ = std::min(*trailingStop_, fraction + config_.trailDistance);
            exiting_ = fraction > *trailingStop_;
        } else {
            trailingStop_ = std::max(*trailingStop_, fraction - config_.trailDistance);
            exiting_ = fraction < *trailingStop_;
        }
    }
    targetPosition_ = exiting_ ? 0 : side * size;
}

std::optional<Price> OrderBookImbalanceAgent::requiredPrice(const MarketData& data, Side side, Quantity quantity) const
{
    const auto& depth = side == Side::Buy ? data.askDepth : data.bidDepth;
    std::optional<Price> worst;
    for (std::size_t i = 0; i < std::min(config_.depthLevels, depth.size()); ++i) {
        const auto& level = depth[i];
        if (level.price <= 0 || level.quantity == 0) continue;
        worst = level.price;
        if (level.quantity >= quantity) return worst;
        quantity -= level.quantity;
    }
    return worst;
}

void OrderBookImbalanceAgent::onOrderEvent(const MarketId& marketId, const OrderEvent&)
{
    if (marketId != singleTradingMarket() || !cancelRequested_ ||
        pendingOrderCount() != 0 || openOrderCount() != 0) return;
    cancelRequested_ = false;
    requestFreshDepth();
}

}
