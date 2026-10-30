#include "lobex/agents/trading/strategies/spoofing_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lobex {
namespace {

[[nodiscard]] Price subtractBounded(Price price, Price offset)
{
    return price > offset ? price - offset : 1;
}

}

SpoofingAgent::SpoofingAgent(SpoofingAgentConfig config)
    : TradingAgent(config.id, config.name, "SpoofingAgent"),
      config_(std::move(config))
{
    setValuation(std::make_unique<AgentValuation>());
    if (config_.id == 0) {
        throw std::invalid_argument("SpoofingAgent requires a non-zero agent id");
    }
    requireSymbol(config_.symbol);
    if (config_.spoofMarketId.empty() || config_.executionMarketId.empty()) {
        throw std::invalid_argument("SpoofingAgent requires spoofMarketId and executionMarketId");
    }
    setWakeModel(makeWakeModel(config_.wakeSchedule));
    if (config_.desiredOrderQuantity == 0) {
        throw std::invalid_argument("SpoofingAgent desiredOrderQuantity must be positive");
    }
    if (config_.minimumGenuinePriceOffset < 0 || config_.spoofTickOffset < 0) {
        throw std::invalid_argument("SpoofingAgent price offsets must be nonnegative");
    }
    if (config_.spoofTickOffset == 0) {
        throw std::invalid_argument("SpoofingAgent spoofTickOffset must be positive");
    }
    if (config_.spoofingPeriod && config_.spoofingPeriod->startTime &&
        config_.spoofingPeriod->endTime &&
        *config_.spoofingPeriod->startTime >= *config_.spoofingPeriod->endTime) {
        throw std::invalid_argument("SpoofingAgent spoofingPeriod requires startTime < endTime");
    }
}

void SpoofingAgent::onSimulationStarting(Timestamp startTime)
{
    ensureConfiguredMarkets();
    if (config_.spoofingPeriod) {
        const auto& period = *config_.spoofingPeriod;
        if ((period.startTime && (*period.startTime < startTime || *period.startTime > orchestrator().stopTime())) ||
            (period.endTime && (*period.endTime < startTime || *period.endTime > orchestrator().stopTime()))) {
            throw std::invalid_argument("SpoofingAgent spoofingPeriod bounds must lie within the session");
        }
    }
    TradingAgent::onSimulationStarting(startTime);
    subscribeMarketData(config_.executionMarketId, config_.symbol,
        config_.executionMarketId == config_.spoofMarketId ? 2 : 1, 0);
    if (config_.spoofMarketId != config_.executionMarketId) {
        subscribeMarketData(config_.spoofMarketId, config_.symbol, 2, 0);
    }
    if (config_.spoofingPeriod && config_.spoofingPeriod->startTime) {
        orchestrator().scheduleAgentTimer(id(), *config_.spoofingPeriod->startTime, [this] {
            evaluateOpportunity();
        });
    }
    if (config_.spoofingPeriod && config_.spoofingPeriod->endTime) {
        orchestrator().scheduleAgentTimer(id(), *config_.spoofingPeriod->endTime, [this] {
            cancelActiveSpoofs();
            lastSpoofAnchorByMarket_.clear();
        });
    }
    scheduleTradingWake(startTime, true);
}

void SpoofingAgent::wake(Timestamp timestamp)
{

    if (!nextTradingWake_ || timestamp < *nextTradingWake_) {
        return;
    }
    ++stats_.tradingWakes;
    ++tradingCycle_;
    cancelAllOrders();
    activeDesiredOrders_.clear();
    activeSpoofs_.clear();
    for (auto& [_, pending] : pendingSpoofByRef_) {
        pending.cancelOnAccept = true;
    }
    pendingMarketDataRequests_.clear();
    lastSpoofAnchorByMarket_.clear();
    observeCycleValues(timestamp);
    requestOpportunityData();
    scheduleTradingWake(timestamp);
}

void SpoofingAgent::onMarketDataReceived(const MarketData& data)
{
    if (data.symbol != config_.symbol) {
        return;
    }
    Snapshot snapshot = data;

    if (snapshot.bidDepth.empty() && snapshot.hasBestBid)
        snapshot.bidDepth.push_back({snapshot.bestBidPrice, snapshot.bestBidQuantity});
    if (snapshot.askDepth.empty() && snapshot.hasBestAsk)
        snapshot.askDepth.push_back({snapshot.bestAskPrice, snapshot.bestAskQuantity});
    const auto configuredMarket =
        data.marketId == config_.spoofMarketId || data.marketId == config_.executionMarketId;
    if (configuredMarket) {
        const auto previous = venueSnapshots_.find(data.marketId);
        if (previous == venueSnapshots_.end() || previous->second.timestamp < data.timestamp ||
            (previous->second.timestamp == data.timestamp && previous->second.sourceSequence <= data.sourceSequence)) {
            venueSnapshots_[data.marketId] = snapshot;
            cancelUnsafeSpoofs(snapshot);
        }
    } else {
        return;
    }
    bool newDecision = false;
    if (const auto request = pendingMarketDataRequests_.find(data.requestId);
        request != pendingMarketDataRequests_.end() && request->second == data.marketId) {
        pendingMarketDataRequests_.erase(request);
        newDecision = pendingMarketDataRequests_.empty();
    }
    evaluateOpportunity(newDecision);
}

void SpoofingAgent::onOrderEvent(const MarketId& marketId, const OrderEvent& event)
{
    if (const auto* rejected = std::get_if<OrderRejected>(&event); rejected && rejected->agentId == id()) {
        const auto desired = pendingDesiredOrderByRef_.find(rejected->userRef);
        if (desired != pendingDesiredOrderByRef_.end() && desired->second.cycle == tradingCycle_) {
            cancelActiveSpoofs();
        }
        pendingDesiredOrderByRef_.erase(rejected->userRef);
        if (const auto spoof = pendingSpoofByRef_.find(rejected->userRef);
            spoof != pendingSpoofByRef_.end() && spoof->second.marketId == marketId) {
            spoofQuoteLedger_.rejectSubmission(rejected->userRef);
        }
        pendingSpoofByRef_.erase(rejected->userRef);
        return;
    }
    if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted != nullptr && accepted->agentId == id()) {
        const OrderKey key{marketId, accepted->userRef};
        const auto spoof = pendingSpoofByRef_.find(accepted->userRef);
        if (spoof != pendingSpoofByRef_.end() && spoof->second.marketId == marketId) {
            spoofOrders_.insert(key);
            spoofQuoteLedger_.accept(accepted->userRef, accepted->timestamp);
            if (spoof->second.cancelOnAccept) {
                cancelOrder(marketId, accepted->userRef);
            } else {
                activeSpoofs_[key] = ActiveSpoof{
                    .orderId = accepted->orderId,
                    .side = spoof->second.side,
                    .price = spoof->second.price,
                    .quoteAnchor = spoof->second.quoteAnchor};
            }
            pendingSpoofByRef_.erase(spoof);
            if (const auto snapshot = venueSnapshots_.find(marketId); snapshot != venueSnapshots_.end()) {
                cancelUnsafeSpoofs(snapshot->second);
            }
            evaluateOpportunity();
        }
        const auto desired = pendingDesiredOrderByRef_.find(accepted->userRef);
        if (desired != pendingDesiredOrderByRef_.end() && desired->second.marketId == marketId) {
            ++acceptedDesiredOrders_;
            desiredOrders_.insert(key);
            if (desired->second.cycle == tradingCycle_) {
                activeDesiredOrders_.insert(key);
            }
            pendingDesiredOrderByRef_.erase(desired);
        }
    }
    if (const auto* canceled = std::get_if<OrderCanceled>(&event); canceled != nullptr && canceled->agentId == id()) {
        const OrderKey key{marketId, canceled->userRef};
        if (isSpoofOrder(marketId, canceled->userRef)) {
            spoofQuoteLedger_.reduce(canceled->userRef, canceled->canceledQuantity, canceled->timestamp);
        }
        if (!openOrder(marketId, canceled->userRef)) {
            activeDesiredOrders_.erase(key);
            activeSpoofs_.erase(key);
        }
    }
    if (const auto* executed = std::get_if<OrderExecuted>(&event); executed != nullptr && executed->agentId == id()) {
        const OrderKey key{marketId, executed->userRef};
        if (isDesiredOrder(marketId, executed->userRef)) {
            const auto currentInterest = activeDesiredOrders_.contains(key);
            executedDesiredOrders_.insert(key);
            ++stats_.desiredExecutions;
            if (!openOrder(marketId, executed->userRef)) {
                activeDesiredOrders_.erase(key);
            }
            if (currentInterest) {
                cancelActiveSpoofs();
            }
        }
        if (isSpoofOrder(marketId, executed->userRef)) {
            spoofQuoteLedger_.reduce(executed->userRef, executed->quantity, executed->timestamp);
            executedSpoofs_.insert(key);
            ++stats_.spoofExecutions;
            if (!openOrder(marketId, executed->userRef)) {
                activeSpoofs_.erase(key);
            }
        }
    }
}

const SpoofingAgentConfig& SpoofingAgent::config() const
{
    return config_;
}

const SpoofingAgentStats& SpoofingAgent::stats() const
{
    return stats_;
}

bool SpoofingAgent::isSpoofOrder(UserRef userRef) const
{
    return std::any_of(spoofOrders_.begin(), spoofOrders_.end(),
        [userRef](const OrderKey& key) { return key.userRef == userRef; });
}

bool SpoofingAgent::isDesiredOrder(UserRef userRef) const
{
    return std::any_of(desiredOrders_.begin(), desiredOrders_.end(),
        [userRef](const OrderKey& key) { return key.userRef == userRef; });
}

bool SpoofingAgent::spoofExecuted(UserRef userRef) const
{
    return std::any_of(executedSpoofs_.begin(), executedSpoofs_.end(),
        [userRef](const OrderKey& key) { return key.userRef == userRef; });
}

bool SpoofingAgent::isSpoofOrder(const MarketId& marketId, UserRef userRef) const
{
    return spoofOrders_.contains(OrderKey{marketId, userRef});
}

bool SpoofingAgent::isDesiredOrder(const MarketId& marketId, UserRef userRef) const
{
    return desiredOrders_.contains(OrderKey{marketId, userRef});
}

bool SpoofingAgent::spoofExecuted(const MarketId& marketId, UserRef userRef) const
{
    return executedSpoofs_.contains(OrderKey{marketId, userRef});
}

std::optional<Price> SpoofingAgent::surplusUnitValue(
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Price limitPrice,
    Timestamp timestamp) const
{
    (void)limitPrice;
    return economicSurplusUnitValue(symbol, side, quantity, timestamp);
}

void SpoofingAgent::cancelActiveSpoofs()
{
    for (auto& [_, pending] : pendingSpoofByRef_) {
        pending.cancelOnAccept = true;
    }
    std::vector<OrderKey> activeOrderIds;
    activeOrderIds.reserve(activeSpoofs_.size());
    for (const auto& [key, _] : activeSpoofs_) {
        activeOrderIds.push_back(key);
    }
    for (const auto& key : activeOrderIds) {
        const auto active = activeSpoofs_.find(key);
        if (active != activeSpoofs_.end()) {
            cancelOrder(key.marketId, key.userRef);
        }
        activeSpoofs_.erase(key);
    }
}

void SpoofingAgent::cancelUnsafeSpoofs(const Snapshot& snapshot)
{
    std::vector<OrderKey> unsafe;
    for (const auto& [key, active] : activeSpoofs_) {
        if (key.marketId != snapshot.marketId) {
            continue;
        }
        const auto isTouch = active.side == Side::Buy
            ? snapshot.hasBestBid && snapshot.bestBidOrderId == active.orderId
            : snapshot.hasBestAsk && snapshot.bestAskOrderId == active.orderId;
        const auto crossesOpposite = active.side == Side::Buy
            ? snapshot.hasBestAsk && active.price >= snapshot.bestAskPrice
            : snapshot.hasBestBid && active.price <= snapshot.bestBidPrice;
        if (isTouch || crossesOpposite) {
            unsafe.push_back(key);
        }
    }

    for (const auto& key : unsafe) {
        const auto active = activeSpoofs_.find(key);
        if (active != activeSpoofs_.end()) {
            cancelOrder(key.marketId, key.userRef);
        }
        activeSpoofs_.erase(key);
    }
}

void SpoofingAgent::requestOpportunityData()
{
    const auto request = [this](const MarketId& marketId) {
        const auto requestId = nextRequestId_++;
        if (requestMarketData(marketId, config_.symbol, requestId,
                marketId == config_.spoofMarketId ? 2 : 1)) {
            pendingMarketDataRequests_[requestId] = marketId;
        }
    };
    request(config_.executionMarketId);
    if (config_.spoofMarketId != config_.executionMarketId) {
        request(config_.spoofMarketId);
    }
}

void SpoofingAgent::evaluateOpportunity(bool newDecision)
{
    if (!desiredUnitValue_) return;
    if (newDecision) {
        if (const auto plan = desiredPlan()) maybePostDesiredOrder(*plan);
    }
    if (spoofingActive(currentTime())) {
        if (const auto plan = spoofPlan()) maybePlaceOrRefreshSpoof(*plan);
    }
}

void SpoofingAgent::observeCycleValues(Timestamp timestamp)
{
    desiredUnitValue_ = observeFundamentalValue(config_.symbol, timestamp);
}

std::optional<SpoofingAgent::DesiredPlan> SpoofingAgent::desiredPlan() const
{
    const auto execution = venueSnapshots_.find(config_.executionMarketId);
    if (execution == venueSnapshots_.end()) return std::nullopt;

    Price price = *desiredUnitValue_;
    if (config_.desiredSide == Side::Sell) {
        if (config_.minimumGenuinePriceOffset > std::numeric_limits<Price>::max() - price) {
            throw std::overflow_error("spoofer genuine price exceeds price range");
        }
        price += config_.minimumGenuinePriceOffset;
        if (execution->second.hasBestAsk) price = std::max(price, execution->second.bestAskPrice);
    } else {
        price = subtractBounded(price, config_.minimumGenuinePriceOffset);
        if (execution->second.hasBestBid) price = std::min(price, execution->second.bestBidPrice);
    }
    return DesiredPlan{.price = price, .unitValue = *desiredUnitValue_};
}

std::optional<SpoofingAgent::SpoofPlan> SpoofingAgent::spoofPlan() const
{
    const auto snapshot = venueSnapshots_.find(config_.spoofMarketId);
    if (snapshot == venueSnapshots_.end()) return std::nullopt;
    const auto side = opposite(config_.desiredSide);
    const auto anchor = spoofQuoteLedger_.externalAnchor(snapshot->second, side);
    if (!anchor) return std::nullopt;

    Price price;
    if (side == Side::Buy) {
        price = subtractBounded(*anchor, config_.spoofTickOffset);
    } else {
        if (config_.spoofTickOffset > std::numeric_limits<Price>::max() - *anchor) {
            throw std::overflow_error("spoofer spoof price exceeds price range");
        }
        price = *anchor + config_.spoofTickOffset;
    }
    return SpoofPlan{.side = side, .price = price, .quoteAnchor = *anchor};
}

void SpoofingAgent::maybePostDesiredOrder(const DesiredPlan& plan)
{
    if (hasLiveDesiredOrder()) {
        return;
    }
    if (config_.maxDesiredOrders != 0 &&
        acceptedDesiredOrders_ + pendingDesiredOrderByRef_.size() >= config_.maxDesiredOrders) {
        return;
    }
    const auto userRef = placeLimitOrder(config_.executionMarketId, config_.symbol, config_.desiredSide,
        config_.desiredOrderQuantity, plan.price, TimeInForce::Day, plan.unitValue,
        RoutingInstruction::DoNotRoute);
    if (userRef != 0) {
        pendingDesiredOrderByRef_[userRef] = PendingDesiredOrder{
            .marketId = config_.executionMarketId, .cycle = tradingCycle_};
        ++stats_.desiredOrderSubmissions;
    }
}

bool SpoofingAgent::hasActiveDesiredInterest() const
{
    if (std::any_of(pendingDesiredOrderByRef_.begin(), pendingDesiredOrderByRef_.end(),
        [this](const auto& entry) { return entry.second.cycle == tradingCycle_; })) {
        return true;
    }
    return std::any_of(activeDesiredOrders_.begin(), activeDesiredOrders_.end(), [&](const auto& key) {
        return !executedDesiredOrders_.contains(key);
    });
}

bool SpoofingAgent::hasLiveDesiredOrder() const
{
    return std::any_of(pendingDesiredOrderByRef_.begin(), pendingDesiredOrderByRef_.end(),
        [this](const auto& entry) { return entry.second.cycle == tradingCycle_; }) || !activeDesiredOrders_.empty();
}

void SpoofingAgent::maybePlaceOrRefreshSpoof(const SpoofPlan& plan)
{
    if (!hasActiveDesiredInterest()) {
        return;
    }
    const auto pendingInMarket = std::any_of(
        pendingSpoofByRef_.begin(),
        pendingSpoofByRef_.end(),
        [this](const auto& entry) {
            return entry.second.marketId == config_.spoofMarketId && !entry.second.cancelOnAccept;
        });
    if (pendingInMarket) {
        return;
    }

    bool hasActiveInMarket = false;
    bool quoteMoved = false;
    for (const auto& [key, active] : activeSpoofs_) {
        if (key.marketId != config_.spoofMarketId) {
            continue;
        }
        hasActiveInMarket = true;
        quoteMoved = quoteMoved || active.quoteAnchor != plan.quoteAnchor || active.price != plan.price;
    }

    if (hasActiveInMarket) {
        if (!quoteMoved) {
            return;
        }
        cancelActiveSpoofs();
    }
    const auto last = lastSpoofAnchorByMarket_.find(config_.spoofMarketId);
    const auto unchangedAnchor = last != lastSpoofAnchorByMarket_.end() && last->second == plan.quoteAnchor;

    if (unchangedAnchor) {
        return;
    }
    lastSpoofAnchorByMarket_[config_.spoofMarketId] = plan.quoteAnchor;
    const auto userRef = placeLimitOrder(config_.spoofMarketId, config_.symbol, plan.side,
        config_.spoofQuantity, plan.price, TimeInForce::Day, desiredUnitValue_,
        RoutingInstruction::DoNotRoute);
    if (userRef == 0) {
        return;
    }
    pendingSpoofByRef_[userRef] = PendingSpoof{
        .marketId = config_.spoofMarketId,
        .side = plan.side,
        .price = plan.price,
        .quoteAnchor = plan.quoteAnchor};
    spoofQuoteLedger_.submit(userRef, plan.price, config_.spoofQuantity, currentTime());
    ++stats_.spoofSubmissions;
}

bool SpoofingAgent::spoofingActive(Timestamp timestamp) const
{
    if (!config_.spoofingPeriod) {
        return false;
    }
    const auto& period = *config_.spoofingPeriod;
    return (!period.startTime || timestamp >= *period.startTime) &&
        (!period.endTime || timestamp < *period.endTime);
}

void SpoofingAgent::scheduleTradingWake(Timestamp timestamp, bool initial)
{
    nextTradingWake_ = initial ? scheduleInitialWake(timestamp, 1) : scheduleNextWake(timestamp, 1);
}

void SpoofingAgent::ensureConfiguredMarkets()
{
    if (!tradesOn(config_.spoofMarketId) || !tradesOn(config_.executionMarketId)) {
        throw std::invalid_argument("SpoofingAgent venue roles must both be present in tradingMarkets");
    }
}

std::size_t SpoofingAgent::OrderKeyHash::operator()(const OrderKey& key) const
{
    return std::hash<MarketId>{}(key.marketId) ^ (std::hash<UserRef>{}(key.userRef) << 1U);
}

}
