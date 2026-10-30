#include "lobex/agents/trading/strategies/noise_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>

namespace lobex {

NoiseAgent::NoiseAgent(AgentId id, std::string name, Symbol symbol, NoiseAgentConfig config, Cash startingCash)
    : TradingAgent(id, std::move(name), "NoiseAgent", startingCash),
      symbol_(std::move(symbol)), config_(std::move(config))
{
    requireSymbol(symbol_);
    if (config_.minQuantity == 0 || config_.maxQuantity < config_.minQuantity ||
        config_.maxQuantity > static_cast<Quantity>(std::numeric_limits<Cash>::max()) || startingCash < 0 ||
        (config_.quoteSource != NoiseQuoteSource::LocalBbo && config_.quoteSource != NoiseQuoteSource::SipNbbo) ||
        (config_.quoteSource == NoiseQuoteSource::SipNbbo && (!config_.sipAgentId || config_.nbboMarketId.empty()))) {
        throw std::invalid_argument("NoiseAgent requires positive ordered quantities, nonnegative cash, and a valid quote source/SIP");
    }
    setWakeModel(std::make_unique<WakeModel>(std::make_unique<UQuadraticWakeDelay>()));
}

void NoiseAgent::onSimulationStarting(Timestamp startTime)
{
    const auto& market = singleTradingMarket();
    const auto stop = orchestrator().stopTime();
    if (startTime > stop || (config_.activationTime &&
        (*config_.activationTime < startTime || *config_.activationTime > stop)) ||
        (config_.quoteSource == NoiseQuoteSource::SipNbbo && config_.nbboMarketId == market)) {
        throw std::invalid_argument("NoiseAgent activation must be within the session and its SIP label must differ from the local venue");
    }
    if (wakeModel() && wakeModel()->hasRecurringDelay()) {
        throw std::invalid_argument("NoiseAgent is one-shot and does not support recurring wakes");
    }
    TradingAgent::onSimulationStarting(startTime);
    quantity_ = std::uniform_int_distribution<Quantity>(config_.minQuantity, config_.maxQuantity)(rng());
    if (config_.activationTime) {
        activationTime_ = *config_.activationTime;
    } else {
        const auto delay = wakeModel() ? wakeModel()->initialDelay(wakeContext(startTime), rng()) : std::nullopt;
        activationTime_ = delay ? wakeTimeAfter(startTime, *delay, stop) : std::nullopt;
    }
    if (!activationTime_) return;
    if (config_.quoteSource == NoiseQuoteSource::SipNbbo &&
        !subscribeSipMarketData(*config_.sipAgentId, symbol_)) {
        throw std::invalid_argument("NoiseAgent SIP source must identify an existing SipAgent");
    }
    scheduleWake(*activationTime_);
}

void NoiseAgent::wake(Timestamp timestamp)
{
    if (!activationTime_ || timestamp < *activationTime_ || timestamp > orchestrator().stopTime() ||
        orchestrator().phase() != SimulationPhase::Trading || state_ != State::Waiting) return;
    activated_ = true;
    if (config_.quoteSource == NoiseQuoteSource::LocalBbo) {
        state_ = State::AwaitingSpread;
        requestTime_ = currentTime();
        if (!requestMarketData(singleTradingMarket(), symbol_, 1, 1)) state_ = State::Done;
    } else {
        state_ = State::Done;
        submitAtQuote(nbbo_ ? &*nbbo_ : nullptr);
        nbbo_.reset();
        (void)unsubscribeSipMarketData(*config_.sipAgentId, symbol_);
    }
}

void NoiseAgent::onMarketDataReceived(const MarketData& data)
{
    if (data.symbol != symbol_ || data.timestamp > currentTime()) return;
    if (config_.quoteSource == NoiseQuoteSource::SipNbbo) {
        if (state_ == State::Waiting && data.marketId == config_.nbboMarketId && data.requestId == 0 &&
            (!nbbo_ || data.timestamp > nbbo_->timestamp ||
             (data.timestamp == nbbo_->timestamp && data.sourceSequence >= nbbo_->sourceSequence))) nbbo_ = data;
        return;
    }
    if (state_ != State::AwaitingSpread || data.marketId != singleTradingMarket() ||
        data.requestId != 1 || data.timestamp < requestTime_) return;
    state_ = State::Done;
    if (orchestrator().phase() == SimulationPhase::Trading && currentTime() <= orchestrator().stopTime()) submitAtQuote(&data);
}

void NoiseAgent::submitAtQuote(const MarketData* data)
{
    side_ = std::bernoulli_distribution(0.5)(rng()) ? Side::Buy : Side::Sell;
    if (!data) return;
    const auto buy = *side_ == Side::Buy;
    const auto present = buy ? data->hasBestAsk : data->hasBestBid;
    const auto price = buy ? data->bestAskPrice : data->bestBidPrice;
    if (!present || price <= 0) return;
    placeMarketOrder(singleTradingMarket(), symbol_, *side_, quantity_);
}

}
