#include "lobex/agents/trading/strategies/market_maker_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace lobex {

MarketMakerAgent::MarketMakerAgent(AgentId id, std::string name, Symbol symbol,
    MarketMakerAgentConfig config, Cash startingCash)
    : TradingAgent(id, std::move(name), "MarketMakerAgent", startingCash),
      symbol_(std::move(symbol)), config_(std::move(config))
{
    requireSymbol(symbol_);
    if (!config_.marketId.empty()) setTradingMarkets({config_.marketId});
    constexpr auto maximumQuantity = static_cast<Quantity>(std::numeric_limits<Cash>::max());
    constexpr Price maximumPrice = std::numeric_limits<Price>::max();
    const auto& wake = config_.wakeSchedule;
    if (config_.quantity == 0 || config_.quantity > maximumQuantity || config_.levels == 0 ||
        config_.levels > maximumQuantity / config_.quantity || config_.spacing <= 0 ||
        config_.spacing > maximumPrice / static_cast<Price>(config_.levels) || config_.spread <= 0 ||
        startingCash < 0 || !std::isfinite(wake.meanDelay) || wake.meanDelay < 0 ||
        wake.meanDelay >= static_cast<double>(maximumQuantity) ||
        (wake.model == WakeModelType::ExponentialDelay && wake.meanDelay == 0) ||
        (wake.maxDelay > 0 && wake.minDelay > wake.maxDelay) || wake.initialMinDelay > wake.initialMaxDelay ||
        (config_.quoteSource != MarketMakerQuoteSource::LocalBbo && config_.quoteSource != MarketMakerQuoteSource::SipNbbo) ||
        (config_.quoteSource == MarketMakerQuoteSource::SipNbbo && (!config_.sipAgentId || config_.nbboMarketId.empty()))) {
        throw std::invalid_argument("MarketMakerAgent requires positive bounded quantity/levels/spacing/spread and valid wakes/cash");
    }
    setWakeModel(makeWakeModel(config_.wakeSchedule));
}

void MarketMakerAgent::onSimulationStarting(Timestamp startTime)
{
    marketId_ = singleTradingMarket();
    if (!observes(marketId_)) {
        throw std::invalid_argument("MarketMakerAgent requires its execution venue in subscribedMarkets for observed trade data");
    }
    if (config_.quoteSource == MarketMakerQuoteSource::SipNbbo) {
        const auto venues = orchestrator().marketIds();
        if (std::find(venues.begin(), venues.end(), config_.nbboMarketId) != venues.end()) {
            throw std::invalid_argument("MarketMakerAgent SIP id/label must identify a distinct configured NBBO feed");
        }
    }
    TradingAgent::onSimulationStarting(startTime);
    if (config_.quoteSource == MarketMakerQuoteSource::LocalBbo) {
        if (!subscribeMarketDataFeed(marketId_, symbol_, MarketDataFeedType::VenueBbo, 1, true)) {
            throw std::runtime_error("MarketMakerAgent could not subscribe to local BBO");
        }
    } else if (!subscribeSipMarketData(*config_.sipAgentId, symbol_, 0, config_.nbboMarketId)) {
        throw std::invalid_argument("MarketMakerAgent SIP id/label must identify the configured NBBO feed");
    }
    if (!subscribeMarketDataFeed(marketId_, symbol_, MarketDataFeedType::Trades, 1,
        config_.quoteSource == MarketMakerQuoteSource::SipNbbo)) {
        throw std::runtime_error("MarketMakerAgent could not subscribe to execution-venue trades");
    }
    scheduleInitialWake(startTime, 1);
}

void MarketMakerAgent::wake(Timestamp timestamp)
{
    if (timestamp > orchestrator().stopTime() || (lastWakeTime_ && timestamp <= *lastWakeTime_)) return;
    lastWakeTime_ = timestamp;
    scheduleNextWake(timestamp, 1);
    cancelAllOrders();
    placeLadder();
}

void MarketMakerAgent::onMarketDataReceived(const MarketData& data)
{
    if (data.requestId != 0 || data.symbol != symbol_ || data.timestamp > currentTime()) return;
    if (config_.quoteSource == MarketMakerQuoteSource::SipNbbo && data.marketId == marketId_) {
        if (data.hasLastTrade) cacheTrade(data.lastTradePrice, data.timestamp, data.sourceSequence);
        return;
    }
    const auto& source = config_.quoteSource == MarketMakerQuoteSource::LocalBbo ? marketId_ : config_.nbboMarketId;
    if (data.marketId != source || (quoteTime_ && data.timestamp < *quoteTime_) ||
        (quoteSequence_ != 0 && (data.sourceSequence == 0 || data.sourceSequence <= quoteSequence_))) return;
    quote_ = {data.hasBestBid ? std::optional<Price>(data.bestBidPrice) : std::nullopt,
        data.hasBestAsk ? std::optional<Price>(data.bestAskPrice) : std::nullopt};
    quoteTime_ = data.timestamp;
    quoteSequence_ = data.sourceSequence;
    if (!observedLastTrade_ && config_.quoteSource == MarketMakerQuoteSource::LocalBbo && data.hasLastTrade)
        cacheTrade(data.lastTradePrice, data.timestamp, 0);
}

void MarketMakerAgent::cacheTrade(Price price, Timestamp timestamp, Sequence sourceSequence)
{
    if (observedLastTrade_ && (timestamp < tradeTime_ ||
        (tradeSourceSequence_ != 0 && (sourceSequence == 0 || sourceSequence <= tradeSourceSequence_)))) return;
    observedLastTrade_ = price;
    tradeTime_ = timestamp;
    tradeSourceSequence_ = sourceSequence;
}

void MarketMakerAgent::onTradeReceived(const TradePrintMessage& message)
{
    if (message.header.marketId != marketId_ || message.header.symbol != symbol_ ||
        message.header.channel != MarketDataFeedType::Trades || message.header.exchangeTimestamp > currentTime()) return;
    cacheTrade(message.trade.price, message.header.exchangeTimestamp, message.header.sourceMutationSequence);
}

void MarketMakerAgent::placeLadder()
{
    const auto& [bid, ask] = quote_;
    if ((bid && *bid <= 0) || (ask && *ask <= 0) || (bid && ask && *bid > *ask)) return;



    Price value{};
    if (bid && ask) {
        value = *bid + (*ask - *bid) / 2;
    } else if (observedLastTrade_ && *observedLastTrade_ > 0) {
        value = *observedLastTrade_;
    } else {
        return;
    }
    lastMidpoint_ = value;
    const Price maximumPrice = std::numeric_limits<Price>::max() / static_cast<Price>(config_.quantity);
    if (value > maximumPrice) return;



    const Price halfSpread = bid && ask ? (*ask - *bid) / 2
        : config_.spread / 2 + config_.spread % 2;
    const Price bidAnchor = value > halfSpread ? value - halfSpread : 0;
    const bool validAsk = halfSpread <= maximumPrice - value;
    const Price askAnchor = validAsk ? value + halfSpread : 0;

    for (std::size_t level = 0; level < config_.levels; ++level) {
        const Price distance = static_cast<Price>(level) * config_.spacing;
        if (bidAnchor > distance) {
            const Price price = bidAnchor - distance;
            if (!ask || price < *ask) {
                placeLimitOrder(marketId_, symbol_, Side::Buy, config_.quantity, price, TimeInForce::Day, value);
            }
        }
        if (validAsk && distance <= maximumPrice - askAnchor) {
            const Price price = askAnchor + distance;
            if (!bid || price > *bid) {
                placeLimitOrder(marketId_, symbol_, Side::Sell, config_.quantity, price, TimeInForce::Day, value);
            }
        }
    }
}

}
