#include "checked_cash.hpp"
#include "lobex/agents/trading/trading_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/kernel/event_fields.hpp"
#include "lobex/oracle/oracle.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>
#include <limits>
#include <random>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace lobex {
namespace {

UserRef eventUserRef(const OrderEvent& event)
{
    return std::visit([](const auto& value) -> UserRef {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, OrderAccepted> || std::is_same_v<T, OrderRejected> ||
                      std::is_same_v<T, OrderCanceled> || std::is_same_v<T, OrderExecuted>) {
            return value.userRef;
        }
        return 0;
    }, event);
}

using detail::addCash;
using detail::subtractCash;
using detail::multiplyCash;

Cash inventoryMark(Position inventory, Price price)
{
    return multiplyCash(inventory, price);
}

Cash orderNotional(Quantity quantity, Price price)
{
    if (price < 0 || quantity > static_cast<Quantity>(std::numeric_limits<Cash>::max())) {
        throw std::overflow_error("order notional exceeds cash range");
    }
    return multiplyCash(static_cast<Cash>(quantity), price);
}

const std::vector<DepthLevel>& emptyDepth()
{
    static const std::vector<DepthLevel> empty;
    return empty;
}

void validateMarkets(const std::vector<MarketId>& markets)
{
    std::set<MarketId> unique;
    for (const auto& market : markets) {
        if (market.empty() || !unique.insert(market).second) {
            throw std::invalid_argument("trading/subscribed markets require nonempty, unique venue ids");
        }
    }
}

}

TradingAgent::TradingAgent(AgentId id, std::string name, std::string type, Cash startingCash)
    : BaseAgent(id, std::move(name), std::move(type)),
      startingCash_(startingCash),
      cash_(startingCash)
{
}

void TradingAgent::setTradingMarkets(std::vector<MarketId> markets)
{
    if (marketsStarted_) throw std::logic_error("cannot change trading markets after startup");
    validateMarkets(markets);
    if (markets.empty()) throw std::invalid_argument("tradingMarkets must contain at least one venue");
    if (!tradingMarkets_.empty() && tradingMarkets_ != markets) {
        throw std::invalid_argument("tradingMarkets conflicts with the strategy's configured venues");
    }
    tradingMarkets_ = std::move(markets);
}

void TradingAgent::setSubscribedMarkets(std::vector<MarketId> markets)
{
    if (marketsStarted_) throw std::logic_error("cannot change subscribed markets after startup");
    validateMarkets(markets);
    subscribedMarkets_ = std::move(markets);
}

const std::vector<MarketId>& TradingAgent::tradingMarkets() const { return tradingMarkets_; }
const std::vector<MarketId>& TradingAgent::subscribedMarkets() const { return subscribedMarkets_; }

bool TradingAgent::tradesOn(const MarketId& marketId) const
{
    return std::find(tradingMarkets_.begin(), tradingMarkets_.end(), marketId) != tradingMarkets_.end();
}

bool TradingAgent::observes(const MarketId& marketId) const
{
    return std::find(subscribedMarkets_.begin(), subscribedMarkets_.end(), marketId) != subscribedMarkets_.end();
}

void TradingAgent::setDefaultRoutingInstruction(RoutingInstruction instruction)
{
    if (marketsStarted_) {
        throw std::logic_error("cannot change default routing instruction after startup");
    }
    defaultRoutingInstruction_ = instruction;
}

RoutingInstruction TradingAgent::defaultRoutingInstruction() const
{
    return defaultRoutingInstruction_;
}

const MarketId& TradingAgent::singleTradingMarket() const
{
    if (tradingMarkets_.size() != 1) {
        throw std::invalid_argument(type() + " requires exactly one trading venue");
    }
    return tradingMarkets_.front();
}

Cash TradingAgent::cash() const
{
    return cash_;
}

Cash TradingAgent::startingCash() const
{
    return startingCash_;
}

Position TradingAgent::holdings(const Symbol& symbol) const
{
    const auto found = holdings_.find(symbol);
    return found == holdings_.end() ? 0 : found->second;
}

std::size_t TradingAgent::openOrderCount() const
{
    return openOrders_.size();
}

std::size_t TradingAgent::pendingOrderCount() const
{
    return pendingOrders_.size();
}

std::optional<OpenOrder> TradingAgent::openOrder(const MarketId& marketId, UserRef userRef) const
{
    const auto found = openOrders_.find(OrderKey{marketId, userRef});
    return found == openOrders_.end() ? std::nullopt : std::optional{found->second};
}

Oracle& TradingAgent::oracle() const
{
    return orchestrator().oracle();
}

void TradingAgent::requireSymbol(const Symbol& symbol) const
{
    if (symbol.empty()) {
        throw std::invalid_argument(type() + " requires a symbol");
    }
}

std::optional<Price> TradingAgent::lastTrade(const MarketId& marketId, const Symbol& symbol) const
{
    const auto found = marketData_.find({marketId, symbol});
    if (found == marketData_.end()) {
        return std::nullopt;
    }
    return found->second.lastTrade;
}

const std::vector<DepthLevel>& TradingAgent::knownBids(const MarketId& marketId, const Symbol& symbol) const
{
    const auto found = marketData_.find({marketId, symbol});
    return found == marketData_.end() ? emptyDepth() : found->second.delivered.bidDepth;
}

const std::vector<DepthLevel>& TradingAgent::knownAsks(const MarketId& marketId, const Symbol& symbol) const
{
    const auto found = marketData_.find({marketId, symbol});
    return found == marketData_.end() ? emptyDepth() : found->second.delivered.askDepth;
}

const TradingRiskLimits& TradingAgent::riskLimits() const
{
    return riskLimits_;
}

bool TradingAgent::canPlaceLimitOrder(const Symbol& symbol, Side side, Quantity quantity, Price price) const
{
    return canPlaceLimitOrderExcluding(symbol, side, quantity, price, std::nullopt);
}

bool TradingAgent::canPlaceLimitOrderExcluding(
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Price price,
    std::optional<OrderKey> excludedOrder) const
{
    return canPlaceOrderExcluding(symbol, side, quantity, price, excludedOrder);
}

bool TradingAgent::canPlaceOrderExcluding(const Symbol& symbol, Side side, Quantity quantity,
    std::optional<Price> price, std::optional<OrderKey> excludedOrder) const
{
    const auto maxCash = static_cast<Quantity>(std::numeric_limits<Cash>::max());
    if ((side != Side::Buy && side != Side::Sell) || symbol.empty() || quantity == 0 || quantity > maxCash ||
        (price && (*price <= 0 || quantity > maxCash / static_cast<Quantity>(*price))) ||
        (!price && riskLimits_.enforceCash && side == Side::Buy)) {
        return false;
    }
    if (riskLimits_.maxOrderQuantity && quantity > *riskLimits_.maxOrderQuantity) {
        return false;
    }


    Cash reservedBuyNotional = 0;
    Position openBuyQuantity = 0;
    Position openSellQuantity = 0;
    const auto reserve = [&](const OpenOrder& order, Quantity reservedQuantity, Cash notional) {
        if (order.side == Side::Buy) {
            if (!order.price && riskLimits_.enforceCash) return false;
            if (notional > std::numeric_limits<Cash>::max() - reservedBuyNotional) {
                return false;
            }
            reservedBuyNotional += notional;
        }
        if (order.symbol == symbol) {
            auto& total = order.side == Side::Buy ? openBuyQuantity : openSellQuantity;
            if (reservedQuantity > static_cast<Quantity>(std::numeric_limits<Position>::max() - total)) {
                return false;
            }
            total += static_cast<Position>(reservedQuantity);
        }
        return true;
    };
    for (const auto& [key, order] : openOrders_) {
        if (excludedOrder && key == *excludedOrder) {
            continue;
        }
        if (!reserve(order, order.quantity, orderNotional(order.quantity, order.price.value_or(0)))) {
            return false;
        }
    }
    for (const auto& [_, pending] : pendingOrders_) {
        auto reservedQuantity = pending.order.quantity;
        auto notional = orderNotional(pending.order.quantity, pending.order.price.value_or(0));
        if (pending.replaces) {
            const auto old = openOrders_.find(*pending.replaces);
            if (old != openOrders_.end()) {
                reservedQuantity -= std::min(reservedQuantity, old->second.quantity);
                notional -= std::min(notional, orderNotional(old->second.quantity, old->second.price.value_or(0)));
            }
        }
        if (!reserve(pending.order, reservedQuantity, notional)) {
            return false;
        }
    }

    const auto requestedNotional = orderNotional(quantity, price.value_or(0));
    if (riskLimits_.enforceCash && side == Side::Buy &&
        (cash_ < reservedBuyNotional || requestedNotional > cash_ - reservedBuyNotional)) {
        return false;
    }

    const auto current = holdings(symbol);
    const auto signedQuantity = static_cast<Position>(quantity);
    const auto openQuantity = side == Side::Buy ? openBuyQuantity : openSellQuantity;
    if (signedQuantity > std::numeric_limits<Position>::max() - openQuantity) {
        return false;
    }
    const auto exposure = openQuantity + signedQuantity;
    if ((side == Side::Buy && current > std::numeric_limits<Position>::max() - exposure) ||
        (side == Side::Sell && current < std::numeric_limits<Position>::min() + exposure)) {
        return false;
    }
    const auto projected = side == Side::Buy ? current + exposure : current - exposure;
    if (!riskLimits_.allowShort && projected < 0) {
        return false;
    }
    if (riskLimits_.maxLongPosition && projected > *riskLimits_.maxLongPosition) {
        return false;
    }
    if (riskLimits_.maxShortPosition && projected < -*riskLimits_.maxShortPosition) {
        return false;
    }
    return true;
}

Cash TradingAgent::realizedCashPnl() const
{
    return subtractCash(cash_, startingCash_);
}

Cash TradingAgent::markedToMarket(const Symbol& symbol, Price markPrice) const
{
    return addCash(cash_, inventoryMark(holdings(symbol), markPrice));
}

Cash TradingAgent::pnlMarkedTo(const Symbol& symbol, Price markPrice) const
{
    return subtractCash(markedToMarket(symbol, markPrice), startingCash_);
}

Cash TradingAgent::privateInventoryValue(const Symbol& symbol) const
{
    return privateValueAtPosition(holdings(symbol));
}

PortfolioValuation TradingAgent::valuePortfolio(Position inventory, Cash cash, Price markPrice) const
{
    PortfolioValuation result;
    result.cashChange = subtractCash(cash, startingCash_);
    result.inventoryValue = inventoryMark(inventory, markPrice);
    result.markedValue = addCash(cash, result.inventoryValue);
    result.markedPnl = subtractCash(result.markedValue, startingCash_);
    result.privateInventoryValue = privateValueAtPosition(inventory);
    result.economicValue = addCash(result.markedValue, result.privateInventoryValue);
    result.economicSurplus = subtractCash(result.economicValue, startingCash_);
    return result;
}

Cash TradingAgent::economicSurplusMarkedTo(const Symbol& symbol, Price markPrice) const
{
    return valuePortfolio(holdings(symbol), cash_, markPrice).economicSurplus;
}

Cash TradingAgent::executionSurplus(const Symbol& symbol) const
{
    const auto found = executionSurplus_.find(symbol);
    return found == executionSurplus_.end() ? 0 : found->second;
}

Cash TradingAgent::totalExecutionSurplus() const
{
    Cash total = 0;
    for (const auto& [_, surplus] : executionSurplus_) {
        total += surplus;
    }
    return total;
}

TraderPnlSnapshot TradingAgent::pnlSnapshot(const Symbol& symbol, Price markPrice) const
{
    const auto valuation = valuePortfolio(holdings(symbol), cash_, markPrice);
    return TraderPnlSnapshot{
        .startingCash = startingCash_,
        .cash = cash_,
        .realizedCashPnl = valuation.cashChange,
        .symbol = symbol,
        .inventory = holdings(symbol),
        .markPrice = markPrice,
        .markedValue = valuation.markedValue,
        .markedPnl = valuation.markedPnl,
        .executionSurplus = executionSurplus(symbol),
        .privateInventoryValue = valuation.privateInventoryValue,
        .economicSurplus = valuation.economicSurplus,
    };
}

Cash TradingAgent::netAssetValue(const std::unordered_map<Symbol, Price>& marks) const
{
    Cash value = cash_;
    for (const auto& [symbol, position] : holdings_) {
        const auto found = marks.find(symbol);
        if (found != marks.end()) {
            value += static_cast<Cash>(position * static_cast<Position>(found->second));
        }
    }
    return value;
}

Cash TradingAgent::netAssetPnl(const std::unordered_map<Symbol, Price>& marks) const
{
    return netAssetValue(marks) - startingCash_;
}

void TradingAgent::setRiskLimits(TradingRiskLimits limits)
{
    if ((limits.maxLongPosition && *limits.maxLongPosition < 0) ||
        (limits.maxShortPosition && *limits.maxShortPosition < 0)) {
        throw std::invalid_argument("lobex position limit magnitudes must be nonnegative");
    }
    riskLimits_ = limits;
}

void TradingAgent::onSimulationStarting(Timestamp startTime)
{
    wakeStartTime_ = startTime;
    if (tradingMarkets_.empty()) {
        throw std::invalid_argument(name() + " requires explicit tradingMarkets");
    }

    for (const auto& market : tradingMarkets_) (void)orchestrator().exchange(market);
    for (const auto& market : subscribedMarkets_) (void)orchestrator().exchange(market);
    for (const auto& market : tradingMarkets_) {
        (void)orchestrator().exchange(market).admitParticipant(
            id(), VenuePermissions{.trading = true});
    }
    for (const auto& market : subscribedMarkets_) {
        (void)orchestrator().exchange(market).admitParticipant(
            id(), VenuePermissions{.marketData = true});
    }
    marketsStarted_ = true;
    if (valuation_) valuation_->initialize(rng());
    if (valuation_ && valuation_->privateValueConfig().enabled) {
        const auto& config = valuation_->privateValueConfig();
        orchestrator().recordSimulationData({}, startTime, PrivateValuesRecord{
            .agentId = id(), .type = type(), .tradingMarkets = tradingMarkets_,
            .radius = config.maxPosition, .variance = config.variance, .lotSize = config.lotSize,
            .minimumPosition = riskLimits_.allowShort
                ? std::max(-config.maxPosition, -riskLimits_.maxShortPosition.value_or(config.maxPosition)) : Position{},
            .maximumPosition = std::min(config.maxPosition, riskLimits_.maxLongPosition.value_or(config.maxPosition)),
            .values = valuation_->privateValues()});
    }
}

void TradingAgent::setValuation(std::unique_ptr<AgentValuation> valuation)
{
    if (marketsStarted_) {
        throw std::logic_error("lobex valuation attachment cannot change after startup");
    }
    valuation_ = std::move(valuation);
}

AgentValuation* TradingAgent::valuation() noexcept { return valuation_.get(); }
const AgentValuation* TradingAgent::valuation() const noexcept { return valuation_.get(); }

void TradingAgent::setWakeModel(std::unique_ptr<WakeModel> model)
{
    if (marketsStarted_) throw std::logic_error("lobex wake model attachment cannot change after startup");
    wakeModel_ = std::move(model);
}

WakeModel* TradingAgent::wakeModel() noexcept { return wakeModel_.get(); }
const WakeModel* TradingAgent::wakeModel() const noexcept { return wakeModel_.get(); }

WakeContext TradingAgent::wakeContext(Timestamp timestamp) const
{
    return {wakeStartTime_, orchestrator().stopTime(), timestamp};
}

std::optional<Timestamp> TradingAgent::scheduleModelWake(Timestamp timestamp, bool initial, Timestamp minimumDelay)
{
    if (!wakeModel_ || timestamp > orchestrator().stopTime()) return std::nullopt;
    const auto context = wakeContext(timestamp);
    const auto delay = initial ? wakeModel_->initialDelay(context, rng()) : wakeModel_->recurringDelay(context, rng());
    if (!delay) return std::nullopt;
    const auto next = wakeTimeAfter(timestamp, std::max(*delay, minimumDelay), context.stopTime);
    if (next) scheduleWake(*next);
    return next;
}

std::optional<Timestamp> TradingAgent::scheduleInitialWake(Timestamp timestamp, Timestamp minimumDelay)
{
    return scheduleModelWake(timestamp, true, minimumDelay);
}

std::optional<Timestamp> TradingAgent::scheduleNextWake(Timestamp timestamp, Timestamp minimumDelay)
{
    return scheduleModelWake(timestamp, false, minimumDelay);
}

Price TradingAgent::observeFundamentalValue(const Symbol& symbol, Timestamp timestamp)
{
    const auto observation = oracle().observedPrice(symbol, timestamp, randomStreamId(), rng());
    if (!observation) {
        throw std::runtime_error("lobex oracle has no fundamental observation for " + symbol);
    }
    const auto value = valuation_ ? valuation_->observeFundamentalValue(
        symbol, timestamp, *observation, orchestrator().stopTime())
        : *observation;
    ValuationRecord record{.agentId = id(), .symbol = symbol, .observation = observation, .valuation = value};
    if (const auto estimates = valuation_ ? valuation_->lastEstimates(symbol) : std::nullopt) {
        record.hasEstimate = true;
        record.posteriorTimestamp = estimates->first.timestamp;
        record.posteriorMean = estimates->first.mean;
        record.posteriorVariance = estimates->first.variance;
        record.forecastTimestamp = estimates->second.timestamp;
        record.forecastMean = estimates->second.mean;
        record.forecastVariance = estimates->second.variance;
    }
    orchestrator().recordSimulationData({}, timestamp, std::move(record));
    return value;
}

void TradingAgent::reportState(const Symbol& symbol, const std::string& reason)
{
    if (!hasOrchestrator()) return;
    const auto valuationTime = std::min(currentTime(), orchestrator().stopTime());
    auto mark = reason == "final" ? orchestrator().terminalFundamental(symbol) : oracle().latestFundamental(symbol);
    if (mark && (mark->timestamp > valuationTime || (reason == "final" && mark->timestamp != orchestrator().stopTime()))) {
        mark.reset();
    }
    const auto market = marketMark(symbol);
    orchestrator().recordSimulationData({}, currentTime(), TraderStateRecord{
        .agentId = id(), .name = name(), .type = type(), .reason = reason,
        .tradingMarkets = tradingMarkets_, .subscribedMarkets = subscribedMarkets_,
        .openOrders = openOrderCount(), .pendingOrders = pendingOrderCount(), .marketMark = market,
        .pnl = pnlSnapshot(symbol, market ? market->price : Price{}),
        .fundamentalMark = mark,
        .fundamentalPnl = mark ? std::optional{pnlSnapshot(symbol, mark->value)} : std::nullopt});
}

std::optional<MarketMark> TradingAgent::marketMark(const Symbol& symbol) const
{
    const auto found = marketMarks_.find(symbol);
    return found == marketMarks_.end() ? std::nullopt : std::optional{found->second};
}

void TradingAgent::setOrderCancelDelay(Timestamp delay)
{
    orderCancelDelay_ = delay;
}

Timestamp TradingAgent::orderCancelDelay() const
{
    return orderCancelDelay_;
}

std::optional<Timestamp> TradingAgent::cancellationDeadline(TimeInForce tif) const
{
    if (orderCancelDelay_ == 0 || tif != TimeInForce::Day ||
        orderCancelDelay_ > std::numeric_limits<Timestamp>::max() - currentTime()) {
        return std::nullopt;
    }
    return currentTime() + orderCancelDelay_;
}

UserRef TradingAgent::placeLimitOrder(
    const MarketId& marketId,
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Price price,
    TimeInForce tif,
    std::optional<Price> accountingUnitValue,
    std::optional<RoutingInstruction> routing,
    IntermarketSweepEligibility intermarketSweepEligibility)
{
    if (!tradesOn(marketId) || !canPlaceLimitOrder(symbol, side, quantity, price)) {
        return 0;
    }
    auto unitValue = accountingUnitValue;
    if (!unitValue) {
        unitValue = surplusUnitValue(symbol, side, quantity, price, currentTime());
    }
    const auto userRef = nextUserRef_++;
    const auto routingInstruction = routing.value_or(defaultRoutingInstruction_);
    const auto submitted = orchestrator().submitOrder(
        marketId,
        {
            .agentId = id(),
            .userRef = userRef,
            .symbol = symbol,
            .side = side,
            .quantity = quantity,
            .price = price,
            .tif = tif,
            .routing = routingInstruction,
            .intermarketSweepEligibility = intermarketSweepEligibility,
        });
    if (submitted) {
        pendingOrders_.emplace(userRef, PendingOrder{.order = OpenOrder{
            .userRef = userRef, .marketId = marketId, .symbol = symbol, .side = side, .quantity = quantity,
            .price = price, .tif = tif, .routing = routingInstruction, .accountingUnitValue = unitValue,
            .intermarketSweepEligibility = intermarketSweepEligibility},
            .replaces = std::nullopt,
            .cancelOnAccept = false,
            .cancelAt = cancellationDeadline(tif)});
    }
    return submitted ? userRef : 0;
}

UserRef TradingAgent::placeMarketOrder(const MarketId& marketId, const Symbol& symbol, Side side, Quantity quantity,
    TimeInForce tif, std::optional<Price> accountingUnitValue, std::optional<RoutingInstruction> routing,
    IntermarketSweepEligibility intermarketSweepEligibility)
{
    if (tif != TimeInForce::ImmediateOrCancel || !tradesOn(marketId) ||
        !canPlaceOrderExcluding(symbol, side, quantity, std::nullopt, std::nullopt)) {
        return 0;
    }
    const auto userRef = nextUserRef_++;
    const auto instruction = routing.value_or(defaultRoutingInstruction_);
    const auto submitted = orchestrator().submitOrder(marketId, {
        .agentId = id(), .userRef = userRef, .symbol = symbol, .side = side, .quantity = quantity,
        .tif = tif, .routing = instruction, .type = OrderType::Market,
        .intermarketSweepEligibility = intermarketSweepEligibility});
    if (submitted) {
        pendingOrders_.emplace(userRef, PendingOrder{.order = OpenOrder{
            .userRef = userRef, .marketId = marketId, .symbol = symbol, .side = side, .quantity = quantity,
            .tif = tif, .routing = instruction, .accountingUnitValue = accountingUnitValue,
            .type = OrderType::Market,
            .intermarketSweepEligibility = intermarketSweepEligibility}});
    }
    return submitted ? userRef : 0;
}

void TradingAgent::cancelAllOrders()
{
    for (auto& [_, pending] : pendingOrders_) {
        pending.cancelOnAccept = true;
    }
    std::vector<OpenOrder> orders;
    orders.reserve(openOrders_.size());
    for (const auto& [_, order] : openOrders_) {
        orders.push_back(order);
    }
    for (const auto& order : orders) {
        cancelOrder(order.marketId, order.userRef);
    }
}

bool TradingAgent::cancelOrder(const MarketId& marketId, UserRef userRef, Quantity remainingQuantity)
{
    const auto order = openOrder(marketId, userRef);
    if (!order || (remainingQuantity != 0 && remainingQuantity >= order->quantity)) {
        return false;
    }
    return orchestrator().cancelOrder(marketId, {
        .agentId = id(), .userRef = userRef, .remainingQuantity = remainingQuantity});
}

UserRef TradingAgent::replaceOrder(
    const MarketId& marketId,
    UserRef originalUserRef,
    Quantity quantity,
    Price price,
    TimeInForce tif,
    std::optional<Price> accountingUnitValue)
{
    const OrderKey key{marketId, originalUserRef};
    const auto found = openOrders_.find(key);
    if (found == openOrders_.end() || found->second.type != OrderType::Limit) {
        return 0;
    }
    for (const auto& [_, pending] : pendingOrders_) {
        if (pending.replaces && *pending.replaces == key) {
            return 0;
        }
    }
    if (!canPlaceLimitOrderExcluding(found->second.symbol, found->second.side, quantity, price, key)) {
        return 0;
    }
    auto order = found->second;
    order.quantity = quantity;
    order.price = price;
    order.tif = tif;
    order.accountingUnitValue = accountingUnitValue ? accountingUnitValue : order.accountingUnitValue;
    const auto userRef = nextUserRef_++;
    order.userRef = userRef;
    const auto submitted = orchestrator().replaceOrder(
        marketId,
        {.agentId = id(), .originalUserRef = originalUserRef, .replacementUserRef = userRef,
            .quantity = quantity, .price = price, .tif = tif});
    if (submitted) {
        pendingOrders_.emplace(userRef, PendingOrder{.order = std::move(order), .replaces = key,
            .cancelAt = cancellationDeadline(tif)});
    }
    return submitted ? userRef : 0;
}

bool TradingAgent::requestMarketData(const MarketId& marketId, const Symbol& symbol, std::uint64_t requestId, std::size_t depthLevels)
{
    return (tradesOn(marketId) || observes(marketId)) &&
        orchestrator().requestMarketData(marketId, id(), symbol, requestId, depthLevels);
}

bool TradingAgent::subscribeMarketData(const MarketId& marketId, const Symbol& symbol, std::size_t depthLevels, Timestamp frequency)
{
    return subscribeMarketDataFeed(marketId, symbol,
        frequency == 0 ? MarketDataFeedType::AggregateDepth : MarketDataFeedType::SampledSnapshots,
        depthLevels, true, frequency);
}

bool TradingAgent::unsubscribeMarketData(const MarketId& marketId, const Symbol& symbol)
{
    const auto result = orchestrator().unsubscribeMarketData(marketId, id(), symbol);
    if (const auto found = marketData_.find({marketId, symbol}); found != marketData_.end()) {
        found->second.subscribedDepth.reset();
    }
    return result;
}

bool TradingAgent::subscribeMarketDataFeed(
    const MarketId& marketId,
    const Symbol& symbol,
    MarketDataFeedType feedType,
    std::size_t depthLevels,
    bool sendInitialSnapshot,
    Timestamp frequency)
{
    if (!observes(marketId) || !orchestrator().subscribeMarketDataFeed(
        marketId, id(), symbol, feedType, depthLevels, sendInitialSnapshot, frequency)) return false;
    if (feedType == MarketDataFeedType::AggregateDepth ||
        feedType == MarketDataFeedType::SampledSnapshots ||
        feedType == MarketDataFeedType::VenueBbo) {
        marketData_[{marketId, symbol}].subscribedDepth = std::max<std::size_t>(1, depthLevels);
    }
    return true;
}

bool TradingAgent::unsubscribeMarketDataFeed(
    const MarketId& marketId, const Symbol& symbol, MarketDataFeedType feedType)
{
    const auto result = orchestrator().unsubscribeMarketDataFeed(marketId, id(), symbol, feedType);
    if (feedType == MarketDataFeedType::AggregateDepth ||
        feedType == MarketDataFeedType::SampledSnapshots ||
        feedType == MarketDataFeedType::VenueBbo) {
        if (const auto found = marketData_.find({marketId, symbol}); found != marketData_.end()) {
            found->second.subscribedDepth.reset();
        }
    }
    return result;
}

bool TradingAgent::subscribeSipMarketData(AgentId sipAgentId, const Symbol& symbol,
    Timestamp frequency, const MarketId& expectedNbboMarketId)
{
    return orchestrator().subscribeSipMarketData(sipAgentId, id(), symbol, frequency, expectedNbboMarketId);
}

bool TradingAgent::unsubscribeSipMarketData(AgentId sipAgentId, const Symbol& symbol)
{
    return orchestrator().unsubscribeSipMarketData(sipAgentId, id(), symbol);
}

void TradingAgent::onMessage(const Message& message)
{
    BaseAgent::onMessage(message);
}

void TradingAgent::onMarketEvent(const MarketId& marketId, const OrderEvent& event)
{
    auto symbol = eventSymbol(event);
    if (symbol.empty()) {
        if (const auto order = openOrder(marketId, eventUserRef(event))) symbol = order->symbol;
    }
    updateOrderState(marketId, event);
    if (!symbol.empty()) reportState(symbol, "order_event");
    onOrderEvent(marketId, event);
}

void TradingAgent::updateOrderState(const MarketId& marketId, const OrderEvent& event)
{
    if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->agentId == id()) {
        std::optional<Price> unitValue;
        bool cancelOnAccept = false;
        std::optional<Timestamp> cancelAt;
        auto routing = RoutingInstruction::DoNotRoute;
        auto intermarketSweepEligibility = IntermarketSweepEligibility::NotEligible;
        if (const auto pending = pendingOrders_.find(accepted->userRef);
            pending != pendingOrders_.end() && pending->second.order.marketId == marketId) {
            unitValue = pending->second.order.accountingUnitValue;
            cancelOnAccept = pending->second.cancelOnAccept;
            cancelAt = pending->second.cancelAt;
            routing = pending->second.order.routing;
            intermarketSweepEligibility = pending->second.order.intermarketSweepEligibility;
            pendingOrders_.erase(pending);
        } else if (accepted->price) {
            unitValue = surplusUnitValue(accepted->symbol, accepted->side, accepted->quantity, *accepted->price, accepted->timestamp);
        }
        openOrders_[OrderKey{.marketId = marketId, .userRef = accepted->userRef}] = OpenOrder{
            .userRef = accepted->userRef,
            .orderId = accepted->orderId,
            .marketId = marketId,
            .symbol = accepted->symbol,
            .side = accepted->side,
            .quantity = accepted->quantity,
            .price = accepted->price,
            .tif = accepted->tif,
            .routing = routing,
            .accountingUnitValue = unitValue,
            .type = accepted->type,
            .intermarketSweepEligibility = intermarketSweepEligibility,
        };
        if (cancelOnAccept || (cancelAt && *cancelAt <= currentTime())) {
            cancelOrder(marketId, accepted->userRef);
        } else if (cancelAt && *cancelAt <= orchestrator().stopTime()) {
            const auto userRef = accepted->userRef;
            orchestrator().scheduleAgentTimer(id(), *cancelAt, [this, marketId, userRef] {
                if (openOrder(marketId, userRef)) {
                    cancelOrder(marketId, userRef);
                }
            });
        }
        return;
    }
    if (const auto* rejected = std::get_if<OrderRejected>(&event); rejected && rejected->agentId == id()) {
        const auto pending = pendingOrders_.find(rejected->userRef);
        if (pending != pendingOrders_.end() && pending->second.order.marketId == marketId) {
            pendingOrders_.erase(pending);
        }
        return;
    }
    if (const auto* execution = std::get_if<OrderExecuted>(&event); execution && execution->agentId == id()) {
        handleExecution(marketId, *execution);
        return;
    }
    if (const auto* canceled = std::get_if<OrderCanceled>(&event); canceled && canceled->agentId == id()) {
        const auto found = openOrders_.find(OrderKey{marketId, canceled->userRef});
        if (found != openOrders_.end()) {
            if (canceled->canceledQuantity >= found->second.quantity) {
                openOrders_.erase(found);
            } else {
                found->second.quantity -= canceled->canceledQuantity;
            }
        }
        return;
    }
}

void TradingAgent::onMarketData(const MarketData& data)
{
    auto& state = marketData_[{data.marketId, data.symbol}];
    if (data.hasLastTrade) {
        state.lastTrade = data.lastTradePrice;
        marketMarks_.insert_or_assign(data.symbol, MarketMark{data.marketId, currentTime(), data.lastTradePrice});
    }
    // Requested snapshots are delivered without replacing the subscribed stream's book.
    if (data.requestId == 0) state.book.reset(data);
    const auto delivered = data.requestId == 0 && state.subscribedDepth
        ? state.book.view(*state.subscribedDepth) : data;
    state.delivered = delivered;
    onMarketDataReceived(delivered);
}

void TradingAgent::onMarketDataMutation(const MarketDataIncrementalMessage& message)
{
    onMarketDataMutationReceived(message);
}

void TradingAgent::onDepthUpdate(const DepthUpdateMessage& message)
{
    auto& state = marketData_[{message.header.marketId, message.header.symbol}];
    if (!state.book.apply(message)) return;
    const auto delivered = state.book.view(state.subscribedDepth.value_or(1));
    state.delivered = delivered;
    onMarketDataReceived(delivered);
}

void TradingAgent::onTradePrint(const TradePrintMessage& message)
{
    auto& state = marketData_[{message.header.marketId, message.header.symbol}];
    state.lastTrade = message.trade.price;
    marketMarks_.insert_or_assign(message.header.symbol,
        MarketMark{message.header.marketId, currentTime(), message.trade.price});
    state.book.apply(message);
    onTradeReceived(message);
}

void TradingAgent::onVenueBbo(const VenueBboUpdateMessage& message)
{
    onMarketData(message.data);
    onVenueBboReceived(message);
}

void TradingAgent::onOrderEvent(const MarketId&, const OrderEvent&) {}
void TradingAgent::onMarketDataReceived(const MarketData&) {}
void TradingAgent::onMarketDataMutationReceived(const MarketDataIncrementalMessage& message)
{
    (void)message;
}
void TradingAgent::onTradeReceived(const TradePrintMessage&) {}
void TradingAgent::onVenueBboReceived(const VenueBboUpdateMessage&) {}

std::optional<Price> TradingAgent::surplusUnitValue(
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Price limitPrice,
    Timestamp timestamp) const
{
    if (valuation_ && valuation_->privateValueConfig().enabled) {
        return economicSurplusUnitValue(symbol, side, quantity, timestamp);
    }
    return limitPrice;
}

std::optional<Price> TradingAgent::economicSurplusUnitValue(
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Timestamp timestamp) const
{
    if (quantity == 0) {
        return std::nullopt;
    }

    const auto fundamental = oracle().fundamentalValue(symbol, timestamp);
    if (!fundamental) {
        throw std::runtime_error("lobex oracle has no fundamental value for " + symbol);
    }
    const auto privateValue = privateValueForTrade(symbol, side, quantity);
    const auto unitPrivateValue = static_cast<double>(privateValue) / static_cast<double>(quantity);
    return static_cast<Price>(std::max<Cash>(1, std::llround(static_cast<double>(*fundamental) + unitPrivateValue)));
}

Price TradingAgent::observedEconomicUnitValue(
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Timestamp timestamp)
{
    const auto observed = observeFundamentalValue(symbol, timestamp);
    return valuation_ ? valuation_->reservationValue(observed, holdings(symbol), side, quantity) : observed;
}

Cash TradingAgent::privateValueForTrade(const Symbol& symbol, Side side, Quantity quantity) const
{
    return valuation_ ? valuation_->privateValueForTrade(holdings(symbol), side, quantity) : 0;
}

Cash TradingAgent::privateValueAtPosition(Position position) const
{
    return valuation_ ? valuation_->privateValueAtPosition(position) : 0;
}

void TradingAgent::handleExecution(const MarketId& marketId, const OrderExecuted& execution)
{
    const auto found = openOrders_.find(OrderKey{.marketId = marketId, .userRef = execution.userRef});
    if (found == openOrders_.end()) {
        return;
    }
    if (execution.quantity == 0 || execution.quantity > found->second.quantity) {
        return;
    }

    auto& order = found->second;
    marketMarks_.insert_or_assign(order.symbol, MarketMark{marketId, currentTime(), execution.price});
    const auto notional = orderNotional(execution.quantity, execution.price);
    auto surplusUnit = order.accountingUnitValue;
    if (surplusUnit) {
        const auto valuation = static_cast<Cash>(execution.quantity * *surplusUnit);
        const auto surplus = order.side == Side::Buy ? valuation - notional : notional - valuation;
        executionSurplus_[order.symbol] += surplus;
    }
    if (order.side == Side::Buy) {
        holdings_[order.symbol] += static_cast<Position>(execution.quantity);
        cash_ -= notional;
    } else {
        holdings_[order.symbol] -= static_cast<Position>(execution.quantity);
        cash_ += notional;
    }

    if (execution.quantity >= order.quantity) {
        openOrders_.erase(found);
    } else {
        order.quantity -= execution.quantity;
    }
}

bool TradingAgent::OrderKey::operator==(const OrderKey& other) const
{
    return marketId == other.marketId && userRef == other.userRef;
}

std::size_t TradingAgent::OrderKeyHash::operator()(const OrderKey& key) const
{
    return std::hash<MarketId>{}(key.marketId) ^ (std::hash<UserRef>{}(key.userRef) << 1U);
}

}
