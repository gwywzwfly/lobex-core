#include "lobex/agents/trading/strategies/hbl_order_history.hpp"

namespace lobex {

std::vector<HblOrderEvidence> HblOrderHistory::aggregatedEvidence(
        Timestamp now, double gracePeriod, HblBeliefWeighting weighting)
{
    if (!lowerBound()) return {};
    if (now < latestEventTimestamp_ || (aggregateInitialized_ && now < aggregateTime_)) {
        throw std::invalid_argument("HBL evidence queries must use monotonically increasing event time");
    }
    const auto normalizedGrace = std::max(1.0, gracePeriod);
    if (!aggregateInitialized_ || aggregateGracePeriod_ != normalizedGrace) {
        rebuildAggregate(now, normalizedGrace);
    } else {
        advanceAggregateTo(now);
        syncAggregateWindow();
    }

    std::vector<HblOrderEvidence> result;
    result.reserve(levels_.size());
    for (const auto& [key, level] : levels_) {
        const auto ageQuantity = level.matureLiveQuantity +
            std::max(0.0L, (static_cast<long double>(now) * level.immatureLiveQuantity -
                level.immatureLiveSubmissionTime) / aggregateGracePeriod_);
        const auto ageOrders = level.matureLiveOrders +
            std::max(0.0L, (static_cast<long double>(now) * level.immatureLiveOrders -
                level.immatureLiveOrderSubmissionTime) / aggregateGracePeriod_);
        const auto byQuantity = weighting == HblBeliefWeighting::Quantity;
        const auto offered = byQuantity ? level.offeredQuantity : level.offeredOrders;
        const auto filled = byQuantity ? level.filledQuantity : level.filledOrders;
        const auto rejected = std::clamp(
            (byQuantity ? level.fixedRejectedQuantity : level.fixedRejectedOrders) +
                (byQuantity ? ageQuantity : ageOrders),
            0.0L, std::max(0.0L, offered - filled));
        result.push_back({0, key.side, key.price,
            static_cast<double>(offered), static_cast<double>(filled), static_cast<double>(rejected)});
    }
    return result;
}

HblOrderHistory::Contribution HblOrderHistory::contribution(const Observation& state, Timestamp now) const
{
    const auto& order = *state.acceptance;
    const auto offered = static_cast<long double>(order.quantity);
    const auto filled = std::min(offered, state.filled);
    auto remaining = offered - filled;
    long double frozenRejected = 0;
    const auto ageWeight = [&](Timestamp end) {
        const auto age = end > order.timestamp ? end - order.timestamp : 0;
        return std::min(1.0L, static_cast<long double>(age) / aggregateGracePeriod_);
    };
    for (const auto& [time, quantity] : state.cancellations) {
        if (time > now) continue;
        const auto units = std::min(remaining, static_cast<long double>(quantity));
        frozenRejected += units * ageWeight(time);
        remaining -= units;
    }
    const auto unfilledOrder = filled == 0 && offered > 0;
    return {
        offered,
        filled,
        frozenRejected,
        remaining,
        filled > 0 ? 1.0L : 0.0L,
        unfilledOrder ? frozenRejected / offered : 0.0L,
        unfilledOrder ? remaining / offered : 0.0L,
        order.timestamp,
    };
}

bool HblOrderHistory::mature(Timestamp submissionTime, Timestamp now) const
{
    const auto age = now > submissionTime ? now - submissionTime : 0;
    return static_cast<long double>(age) >= aggregateGracePeriod_;
}

Timestamp HblOrderHistory::maturityTime(Timestamp submissionTime) const
{
    if (!std::isfinite(aggregateGracePeriod_) ||
        aggregateGracePeriod_ >= static_cast<long double>(std::numeric_limits<Timestamp>::max())) {
        return std::numeric_limits<Timestamp>::max();
    }
    const auto delay = static_cast<Timestamp>(std::ceil(aggregateGracePeriod_));
    return submissionTime > std::numeric_limits<Timestamp>::max() - delay
        ? std::numeric_limits<Timestamp>::max()
        : submissionTime + delay;
}

bool HblOrderHistory::eligible(const Observation& state) const
{
    return aggregateInitialized_ && aggregateLowerBound_ && state.acceptance &&
        state.acceptance->timestamp >= *aggregateLowerBound_ &&
        state.acceptance->timestamp <= aggregateTime_;
}

void HblOrderHistory::addIfEligible(Observation& state)
{
    if (!state.inAggregate && eligible(state)) addAggregateContribution(state);
}

void HblOrderHistory::addAggregateContribution(Observation& state)
{
    const auto data = contribution(state, aggregateTime_);
    const auto& order = *state.acceptance;
    auto& level = levels_[{order.side, *order.price}];
    ++level.records;
    level.offeredQuantity += data.offeredQuantity;
    level.filledQuantity += data.filledQuantity;
    level.fixedRejectedQuantity += data.fixedRejectedQuantity;
    level.offeredOrders += 1;
    level.filledOrders += data.filledOrders;
    level.fixedRejectedOrders += data.fixedRejectedOrders;
    if (mature(data.submissionTime, aggregateTime_)) {
        level.matureLiveQuantity += data.liveQuantity;
        level.matureLiveOrders += data.liveOrders;
    } else {
        level.immatureLiveQuantity += data.liveQuantity;
        level.immatureLiveSubmissionTime += data.liveQuantity * data.submissionTime;
        level.immatureLiveOrders += data.liveOrders;
        level.immatureLiveOrderSubmissionTime += data.liveOrders * data.submissionTime;
        if (data.liveQuantity > 0 || data.liveOrders > 0) {
            maturityQueue_.push({maturityTime(data.submissionTime), order.orderId,
                state.aggregateVersion + 1});
        }
    }
    state.inAggregate = true;
    ++state.aggregateVersion;
}

void HblOrderHistory::removeAggregateContribution(Observation& state)
{
    if (!state.inAggregate || !state.acceptance) return;
    const auto data = contribution(state, aggregateTime_);
    const auto key = LevelKey{state.acceptance->side, *state.acceptance->price};
    auto found = levels_.find(key);
    if (found == levels_.end()) return;
    auto& level = found->second;
    --level.records;
    level.offeredQuantity -= data.offeredQuantity;
    level.filledQuantity -= data.filledQuantity;
    level.fixedRejectedQuantity -= data.fixedRejectedQuantity;
    level.offeredOrders -= 1;
    level.filledOrders -= data.filledOrders;
    level.fixedRejectedOrders -= data.fixedRejectedOrders;
    if (mature(data.submissionTime, aggregateTime_)) {
        level.matureLiveQuantity -= data.liveQuantity;
        level.matureLiveOrders -= data.liveOrders;
    } else {
        level.immatureLiveQuantity -= data.liveQuantity;
        level.immatureLiveSubmissionTime -= data.liveQuantity * data.submissionTime;
        level.immatureLiveOrders -= data.liveOrders;
        level.immatureLiveOrderSubmissionTime -= data.liveOrders * data.submissionTime;
    }
    state.inAggregate = false;
    ++state.aggregateVersion;
    if (level.records == 0) levels_.erase(found);
}

void HblOrderHistory::advanceAggregateTo(Timestamp now)
{
    if (!aggregateInitialized_ || now <= aggregateTime_) return;
    while (!maturityQueue_.empty() && maturityQueue_.top().timestamp <= now) {
        const auto entry = maturityQueue_.top();
        maturityQueue_.pop();
        const auto foundOrder = orders_.find(entry.orderId);
        if (foundOrder == orders_.end()) continue;
        auto& state = foundOrder->second;
        if (!state.inAggregate || state.aggregateVersion != entry.version || !state.acceptance) continue;
        const auto data = contribution(state, aggregateTime_);
        auto foundLevel = levels_.find({state.acceptance->side, *state.acceptance->price});
        if (foundLevel == levels_.end()) continue;
        auto& level = foundLevel->second;
        level.immatureLiveQuantity -= data.liveQuantity;
        level.immatureLiveSubmissionTime -= data.liveQuantity * data.submissionTime;
        level.immatureLiveOrders -= data.liveOrders;
        level.immatureLiveOrderSubmissionTime -= data.liveOrders * data.submissionTime;
        level.matureLiveQuantity += data.liveQuantity;
        level.matureLiveOrders += data.liveOrders;
    }
    aggregateTime_ = now;
}

void HblOrderHistory::prepareAggregateFor(Timestamp eventTime)
{
    if (aggregateInitialized_ && eventTime > aggregateTime_) advanceAggregateTo(eventTime);
}

void HblOrderHistory::syncAggregateWindow()
{
    if (!aggregateInitialized_) return;
    const auto lower = lowerBound();
    if (!lower) return;
    if (!aggregateLowerBound_) {
        aggregateLowerBound_ = lower;
        for (auto it = bySubmission_.lower_bound({*lower, 0});
             it != bySubmission_.end() && it->first.first <= aggregateTime_; ++it) {
            addIfEligible(orders_.at(it->second));
        }
        return;
    }
    const auto previous = *aggregateLowerBound_;
    if (*lower == previous) return;
    aggregateLowerBound_ = lower;
    if (*lower > previous) {
        for (auto it = bySubmission_.lower_bound({previous, 0});
             it != bySubmission_.end() && it->first.first < *lower; ++it) {
            removeAggregateContribution(orders_.at(it->second));
        }
    } else {
        for (auto it = bySubmission_.lower_bound({*lower, 0});
             it != bySubmission_.end() && it->first.first < previous; ++it) {
            if (it->first.first <= aggregateTime_) addIfEligible(orders_.at(it->second));
        }
    }
}

void HblOrderHistory::rebuildAggregate(Timestamp now, double gracePeriod)
{
    for (auto& [_, state] : orders_) {
        state.inAggregate = false;
        ++state.aggregateVersion;
    }
    levels_.clear();
    maturityQueue_ = {};
    aggregateInitialized_ = true;
    aggregateTime_ = now;
    aggregateGracePeriod_ = gracePeriod;
    aggregateLowerBound_ = lowerBound();
    if (!aggregateLowerBound_) return;
    for (auto it = bySubmission_.lower_bound({*aggregateLowerBound_, 0});
         it != bySubmission_.end() && it->first.first <= now; ++it) {
        addAggregateContribution(orders_.at(it->second));
    }
}

}  // namespace lobex
