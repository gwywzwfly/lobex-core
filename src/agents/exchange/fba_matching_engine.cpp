#include "lobex/agents/exchange/fba_matching_engine.hpp"

#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/agents/exchange/market_data_publisher.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace lobex {
EngineType FbaMatchingEngine::engineType() const
{
    return EngineType::FrequentBatchAuction;
}

void FbaMatchingEngine::processOrder(Exchange& exchange, Order incoming)
{
    exchange.activeOrders_[incoming.id] = incoming.symbol;
    pending_[incoming.symbol].push_back(std::move(incoming));
}

bool FbaMatchingEngine::cancelPending(Exchange& exchange, OrderId orderId, AgentId agentId,
    UserRef userRef, Quantity remainingQuantity)
{
    const auto active = exchange.activeOrders_.find(orderId);
    if (active == exchange.activeOrders_.end()) {
        return false;
    }

    auto pending = pending_.find(active->second);
    if (pending == pending_.end()) {
        return false;
    }

    auto& orders = pending->second;
    const auto found = std::find_if(orders.begin(), orders.end(), [&](const Order& order) { return order.id == orderId; });
    if (found == orders.end() || found->agentId != agentId) {
        return false;
    }

    if (remainingQuantity != 0 && remainingQuantity >= found->quantity) {
        exchange.push(OrderRejected{
            .timestamp = exchange.now(),
            .agentId = agentId,
            .userRef = userRef,
            .orderId = orderId,
            .reason = RejectReason::OverCancel,
        });
        return true;
    }

    const auto canceled = found->quantity - remainingQuantity;
    const auto ownerAgentId = found->agentId;
    const auto originalUserRef = found->userRef;
    if (remainingQuantity == 0) {
        orders.erase(found);
        exchange.activeOrders_.erase(orderId);
    } else {
        found->quantity = remainingQuantity;
    }

    exchange.push(OrderCanceled{
        .timestamp = exchange.now(),
        .orderId = orderId,
        .agentId = ownerAgentId,
        .userRef = originalUserRef,
        .canceledQuantity = canceled,
        .reason = CancelReason::UserRequested,
    });
    return true;
}

std::optional<Order> FbaMatchingEngine::extractPendingForReplace(
    Exchange& exchange, OrderId orderId, AgentId agentId)
{
    const auto active = exchange.activeOrders_.find(orderId);
    if (active == exchange.activeOrders_.end()) {
        return std::nullopt;
    }

    auto pending = pending_.find(active->second);
    if (pending == pending_.end()) {
        return std::nullopt;
    }

    auto& orders = pending->second;
    const auto found = std::find_if(orders.begin(), orders.end(), [&](const Order& order) { return order.id == orderId; });
    if (found == orders.end() || found->agentId != agentId) {
        return std::nullopt;
    }

    auto old = *found;
    orders.erase(found);
    exchange.activeOrders_.erase(orderId);
    exchange.push(OrderCanceled{
        .timestamp = exchange.now(),
        .orderId = old.id,
        .agentId = old.agentId,
        .userRef = old.userRef,
        .canceledQuantity = old.quantity,
        .reason = CancelReason::UserRequested,
    });
    return old;
}

void FbaMatchingEngine::onOrderRemoved(OrderId orderId)
{
    cohorts_.erase(orderId);
}

void FbaMatchingEngine::onAdvance(Exchange& exchange)
{
    exchange.releaseStandaloneReports();
    runDueBatches(exchange);
    exchange.releaseStandaloneReports();
}

void FbaMatchingEngine::runUntilIdle(Exchange& exchange)
{
    if (exchange.closed_ || batchesExhausted_) {
        return;
    }
    exchange.advanceStandaloneBatchClock();
    onAdvance(exchange);
}

void FbaMatchingEngine::onClose(Exchange& exchange)
{
    for (const auto& [_, orders] : pending_) {
        for (const auto& order : orders) {
            exchange.activeOrders_.erase(order.id);
            exchange.push(OrderCanceled{
                .timestamp = exchange.now(), .orderId = order.id, .agentId = order.agentId,
                .userRef = order.userRef, .canceledQuantity = order.quantity, .reason = CancelReason::Closed});
        }
    }
    pending_.clear();
}

FbaMatchingEngine::ClearingResult FbaMatchingEngine::computeClearingPrice(const LimitOrderBook& book) const
{
    ClearingResult best;
    const auto bids = book.depth(Side::Buy, std::numeric_limits<std::size_t>::max());
    const auto asks = book.depth(Side::Sell, std::numeric_limits<std::size_t>::max());
    Quantity demand = 0;
    Quantity supply = 0;
    for (const auto& bid : bids) demand += bid.quantity;
    auto bid = bids.rbegin();
    auto ask = asks.begin();

    while (bid != bids.rend() || ask != asks.end()) {
        const auto price = ask == asks.end() ? bid->price :
            bid == bids.rend() ? ask->price : std::min(bid->price, ask->price);
        if (ask != asks.end() && ask->price == price) supply += (ask++)->quantity;
        best.quantity = std::max(best.quantity, std::min(demand, supply));
        if (bid != bids.rend() && bid->price == price) demand -= (bid++)->quantity;
    }

    if (best.quantity == 0) {
        return best;
    }

    std::optional<Price> marginalAsk;
    Quantity supplied = 0;
    for (const auto& level : asks) {
        supplied += level.quantity;
        if (supplied >= best.quantity) {
            marginalAsk = level.price;
            break;
        }
    }

    std::optional<Price> marginalBid;
    Quantity demanded = 0;
    for (const auto& level : bids) {
        demanded += level.quantity;
        if (demanded >= best.quantity) {
            marginalBid = level.price;
            break;
        }
    }

    if (!marginalAsk || !marginalBid || *marginalAsk > *marginalBid) {
        return {};
    }

    if (supplied > best.quantity && demanded == best.quantity) {
        best.price = *marginalAsk;
    } else if (demanded > best.quantity && supplied == best.quantity) {
        best.price = *marginalBid;
    } else {


        best.price = *marginalAsk + (*marginalBid - *marginalAsk) / 2;
    }
    return best;
}

std::vector<FbaMatchingEngine::AllocatedOrder> FbaMatchingEngine::allocateSide(
    const LimitOrderBook& book, Side side, Price clearingPrice, Quantity clearingQuantity) const
{
    std::vector<Order> eligible;
    for (const auto orderId : book.orderIds()) {
        const auto order = book.getOrder(orderId);
        if (!order || order->side != side) {
            continue;
        }
        const auto marketable = side == Side::Buy ? order->price >= clearingPrice : order->price <= clearingPrice;
        if (marketable) {
            eligible.push_back(*order);
        }
    }

    const auto cohort = [&](OrderId orderId) {
        const auto found = cohorts_.find(orderId);
        return found == cohorts_.end() ? std::uint64_t{} : found->second;
    };
    std::sort(eligible.begin(), eligible.end(), [&](const Order& lhs, const Order& rhs) {
        if (lhs.price != rhs.price) {
            return side == Side::Buy ? lhs.price > rhs.price : lhs.price < rhs.price;
        }
        const auto lhsCohort = cohort(lhs.id);
        const auto rhsCohort = cohort(rhs.id);
        if (lhsCohort != rhsCohort) {
            return lhsCohort < rhsCohort;
        }
        return lhs.id < rhs.id;
    });

    std::vector<AllocatedOrder> result;
    Quantity remaining = clearingQuantity;
    for (std::size_t priceBegin = 0; priceBegin < eligible.size() && remaining > 0;) {
        auto priceEnd = priceBegin + 1;
        while (priceEnd < eligible.size() && eligible[priceEnd].price == eligible[priceBegin].price) {
            ++priceEnd;
        }

        for (auto cohortBegin = priceBegin; cohortBegin < priceEnd && remaining > 0;) {
            auto cohortEnd = cohortBegin + 1;
            const auto cohortNumber = cohort(eligible[cohortBegin].id);
            while (cohortEnd < priceEnd && cohort(eligible[cohortEnd].id) == cohortNumber) {
                ++cohortEnd;
            }

            Quantity cohortQuantity = 0;
            for (auto index = cohortBegin; index < cohortEnd; ++index) {
                cohortQuantity += eligible[index].quantity;
            }
            if (cohortQuantity <= remaining) {
                for (auto index = cohortBegin; index < cohortEnd; ++index) {
                    result.push_back({.order = eligible[index], .quantity = eligible[index].quantity});
                }
                remaining -= cohortQuantity;
                cohortBegin = cohortEnd;
                continue;
            }

            struct ProRataShare {
                std::size_t index{};
                Quantity quantity{};
                long double remainder{};
                std::uint64_t tieBreak{};
            };
            std::vector<ProRataShare> shares;
            shares.reserve(cohortEnd - cohortBegin);
            Quantity allocated = 0;
            for (auto index = cohortBegin; index < cohortEnd; ++index) {
                const auto exact = static_cast<long double>(remaining) * static_cast<long double>(eligible[index].quantity) /
                                   static_cast<long double>(cohortQuantity);
                const auto base = static_cast<Quantity>(std::floor(exact));
                auto tieBreak = eligible[index].id + 0x9e3779b97f4a7c15ULL;
                tieBreak = (tieBreak ^ (tieBreak >> 30U)) * 0xbf58476d1ce4e5b9ULL;
                tieBreak = (tieBreak ^ (tieBreak >> 27U)) * 0x94d049bb133111ebULL;
                tieBreak ^= tieBreak >> 31U;
                shares.push_back({.index = index, .quantity = base, .remainder = exact - base, .tieBreak = tieBreak});
                allocated += base;
            }
            std::sort(shares.begin(), shares.end(), [](const ProRataShare& lhs, const ProRataShare& rhs) {
                return std::tie(lhs.remainder, lhs.tieBreak) > std::tie(rhs.remainder, rhs.tieBreak);
            });
            for (std::size_t index = 0; allocated < remaining; ++index, ++allocated) {
                ++shares[index].quantity;
            }
            std::sort(shares.begin(), shares.end(), [](const ProRataShare& lhs, const ProRataShare& rhs) {
                return lhs.index < rhs.index;
            });
            for (const auto& share : shares) {
                if (share.quantity != 0) {
                    result.push_back({.order = eligible[share.index], .quantity = share.quantity});
                }
            }
            remaining = 0;
            break;
        }
        priceBegin = priceEnd;
    }
    return result;
}

std::vector<AuctionCurvePoint> FbaMatchingEngine::cumulativeCurve(const LimitOrderBook& book, Side side) const
{
    std::vector<AuctionCurvePoint> result;
    Quantity cumulative = 0;
    for (const auto& level : book.depth(side, std::numeric_limits<std::size_t>::max())) {
        cumulative += level.quantity;
        result.push_back({.price = level.price, .quantity = cumulative});
    }
    return result;
}

std::vector<AuctionCurvePoint> FbaMatchingEngine::restingDepth(const LimitOrderBook& book, Side side) const
{
    std::vector<AuctionCurvePoint> result;
    for (const auto& level : book.depth(side, std::numeric_limits<std::size_t>::max())) {
        result.push_back({.price = level.price, .quantity = level.quantity});
    }
    return result;
}

void FbaMatchingEngine::runDueBatches(Exchange& exchange)
{
    if (exchange.sessionState_ != ExchangeSessionState::Open) {
        return;
    }
    while (!exchange.closed_ && !batchesExhausted_ &&
           exchange.nextBatchTime_ <= exchange.now() && exchange.nextBatchTime_ <= exchange.config_.marketClose) {
        const auto cutoff = exchange.nextBatchTime_;
        for (const auto& symbol : exchange.knownSymbols_) {
            movePendingIntoBook(exchange, symbol, cutoff);
            clearBatch(exchange, symbol);
        }
        ++batchNumber_;
        const auto interval = exchange.sampleBatchInterval();
        if (interval > std::numeric_limits<Timestamp>::max() - exchange.nextBatchTime_) {
            batchesExhausted_ = true;
        } else {
            exchange.nextBatchTime_ += interval;
        }
    }
}

std::vector<FbaMatchingEngine::PlannedMatch> FbaMatchingEngine::planMatches(
    std::vector<AllocatedOrder>& bids, std::vector<AllocatedOrder>& asks, bool preventSelfMatch) const
{
    std::vector<PlannedMatch> matches;
    std::size_t firstAsk = 0;
    for (std::size_t bid = 0; bid < bids.size(); ++bid) {
        while (bids[bid].quantity != 0) {
            while (firstAsk < asks.size() && asks[firstAsk].quantity == 0) ++firstAsk;
            if (firstAsk == asks.size()) return matches;
            auto ask = firstAsk;
            const auto owner = bids[bid].order.agentId;
            while (ask < asks.size() && (asks[ask].quantity == 0 ||
                   (preventSelfMatch && asks[ask].order.agentId == owner))) ++ask;
            if (ask < asks.size()) {
                const auto quantity = std::min(bids[bid].quantity, asks[ask].quantity);
                matches.push_back({bid, ask, quantity});
                bids[bid].quantity -= quantity;
                asks[ask].quantity -= quantity;
                continue;
            }


            const auto previous = std::find_if(matches.begin(), matches.end(), [&](const PlannedMatch& match) {
                return match.quantity != 0 && bids[match.bid].order.agentId != owner &&
                    asks[match.ask].order.agentId != owner;
            });
            if (previous == matches.end()) break;
            const auto quantity = std::min({bids[bid].quantity, asks[firstAsk].quantity, previous->quantity});
            const auto oldBid = previous->bid;
            const auto oldAsk = previous->ask;
            previous->quantity -= quantity;
            matches.push_back({oldBid, firstAsk, quantity});
            matches.push_back({bid, oldAsk, quantity});
            bids[bid].quantity -= quantity;
            asks[firstAsk].quantity -= quantity;
        }
    }
    return matches;
}

void FbaMatchingEngine::clearBatch(Exchange& exchange, const Symbol& symbol)
{
    auto& book = exchange.mutableBook(symbol);
    const auto clearing = computeClearingPrice(book);
    const auto demandCurve = cumulativeCurve(book, Side::Buy);
    const auto supplyCurve = cumulativeCurve(book, Side::Sell);
    Quantity executed = 0;

    if (clearing.price) {
        auto bids = allocateSide(book, Side::Buy, *clearing.price, clearing.quantity);
        auto asks = allocateSide(book, Side::Sell, *clearing.price, clearing.quantity);
        const auto matches = planMatches(bids, asks, exchange.config_.selfMatchPrevention);
        for (const auto& match : matches) {
            const auto bidIndex = match.bid;
            const auto askIndex = match.ask;
            const auto quantity = match.quantity;
            if (quantity == 0) continue;
            const auto bidFill = book.fillOrder(bids[bidIndex].order.id, quantity);
            const auto askFill = book.fillOrder(asks[askIndex].order.id, quantity);
            if (!bidFill || !askFill) {
                break;
            }
            if (bidFill->fullyFilled) {
                exchange.activeOrders_.erase(bids[bidIndex].order.id);
                cohorts_.erase(bids[bidIndex].order.id);
            }
            if (askFill->fullyFilled) {
                exchange.activeOrders_.erase(asks[askIndex].order.id);
                cohorts_.erase(asks[askIndex].order.id);
            }

            const Trade trade{
                .timestamp = exchange.now(),
                .tradeId = exchange.nextTradeId_++,
                .symbol = symbol,
                .buyOrderId = bids[bidIndex].order.id,
                .sellOrderId = asks[askIndex].order.id,
                .quantity = quantity,
                .price = *clearing.price,
            };
            exchange.recordBookMutation(symbol, PublicOrderExecuted{
                .executionId = trade.tradeId,
                .orderId = bids[bidIndex].order.id,
                .contraOrderId = asks[askIndex].order.id,
                .ownerAgentId = bids[bidIndex].order.agentId,
                .side = Side::Buy,
                .executedQuantity = quantity,
                .remainingQuantity = bidFill->remaining,
                .price = *clearing.price,
                .tradePrimary = true,
            });
            exchange.recordBookMutation(symbol, PublicOrderExecuted{
                .executionId = trade.tradeId,
                .orderId = asks[askIndex].order.id,
                .contraOrderId = bids[bidIndex].order.id,
                .ownerAgentId = asks[askIndex].order.agentId,
                .side = Side::Sell,
                .executedQuantity = quantity,
                .remainingQuantity = askFill->remaining,
                .price = *clearing.price,
                .tradePrimary = false,
            });
            exchange.marketDataPublisher().recordTrade(exchange, trade, std::nullopt);
            exchange.push(OrderExecuted{
                .timestamp = exchange.now(),
                .orderId = bids[bidIndex].order.id,
                .agentId = bids[bidIndex].order.agentId,
                .userRef = bids[bidIndex].order.userRef,
                .tradeId = trade.tradeId,
                .contraOrderId = asks[askIndex].order.id,
                .contraAgentId = asks[askIndex].order.agentId,
                .quantity = quantity,
                .price = *clearing.price,
                .liquidityFlag = LiquidityFlag::Batch,
            });
            exchange.push(OrderExecuted{
                .timestamp = exchange.now(),
                .orderId = asks[askIndex].order.id,
                .agentId = asks[askIndex].order.agentId,
                .userRef = asks[askIndex].order.userRef,
                .tradeId = trade.tradeId,
                .contraOrderId = bids[bidIndex].order.id,
                .contraAgentId = bids[bidIndex].order.agentId,
                .quantity = quantity,
                .price = *clearing.price,
                .liquidityFlag = LiquidityFlag::Batch,
            });
            exchange.recordTrade(trade);
            executed += quantity;
        }
    }

    exchange.cancelIocRemainders(symbol);
    const auto reportTimestamp = exchange.config_.fbaComputationDelay > std::numeric_limits<Timestamp>::max() - exchange.now()
                                     ? std::numeric_limits<Timestamp>::max()
                                     : exchange.now() + exchange.config_.fbaComputationDelay;
    const auto lastTrade = exchange.lastTradePrice(symbol);
    BatchAuctionReport report{
        .timestamp = exchange.now(),
        .reportTimestamp = reportTimestamp,
        .symbol = symbol,
        .clearingPrice = clearing.price,
        .executedQuantity = executed,
        .demandCurve = demandCurve,
        .supplyCurve = supplyCurve,
        .restingBids = restingDepth(book, Side::Buy),
        .restingAsks = restingDepth(book, Side::Sell),
        .hasLastTrade = lastTrade.has_value(),
        .lastTradePrice = lastTrade.value_or(0),
    };
    exchange.recordBatchAuction(std::move(report));
}

void FbaMatchingEngine::movePendingIntoBook(Exchange& exchange, const Symbol& symbol, Timestamp cutoff)
{
    auto& pending = pending_[symbol];
    if (pending.empty()) {
        return;
    }

    auto& book = exchange.mutableBook(symbol);
    std::vector<Order> nextBatch;
    nextBatch.reserve(pending.size());
    for (auto& order : pending) {

        if (order.receivedAt >= cutoff) {
            nextBatch.push_back(std::move(order));
            continue;
        }
        const auto rested = order;
        cohorts_[order.id] = batchNumber_;
        book.addOrder(std::move(order));
        exchange.recordBookMutation(symbol, PublicOrderAdded{
            .orderId = rested.id,
            .ownerAgentId = rested.agentId,
            .side = rested.side,
            .quantity = rested.quantity,
            .price = *rested.price,
            .receivedAt = rested.receivedAt,
            .prioritySequence = rested.sequence,
        });
    }
    pending = std::move(nextBatch);
}

}
