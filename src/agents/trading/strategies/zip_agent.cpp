#include "lobex/agents/trading/strategies/zip_agent.hpp"

#include "price_utils.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/oracle.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <utility>

namespace lobex {

namespace {

[[nodiscard]] double uniformDouble(std::mt19937_64& rng, double low, double high)
{
    return std::uniform_real_distribution<double>(low, high)(rng);
}

[[nodiscard]] Price roundedPositivePrice(double value)
{
    return static_cast<Price>(std::max<long long>(1, std::llround(value)));
}

}

ZipAgent::ZipAgent(ZipAgentConfig config)
    : TradingAgent(config.id, config.name, "ZipAgent"),
      config_(std::move(config))
{
    requireSymbol(config_.symbol);
    setValuation(std::make_unique<AgentValuation>());
    valuation()->setPrivateValueConfig(config_.privateValueConfig);
    validateConfig();
    setWakeModel(makeWakeModel(config_.wakeSchedule));
    if (!config_.marketId.empty()) setTradingMarkets({config_.marketId});
}

const ZipAgentConfig& ZipAgent::config() const
{
    return config_;
}

void ZipAgent::onSimulationStarting(Timestamp startTime)
{
    (void)singleTradingMarket();
    TradingAgent::onSimulationStarting(startTime);
    for (const auto& market : subscribedMarkets()) {
        subscribeMarketDataFeed(market,
            config_.symbol,
            MarketDataFeedType::OrderMutations,
            1,
            false);
    }
    initializeStrategy();

    const auto& marketId = singleTradingMarket();
    subscribeMarketData(marketId, config_.symbol, config_.depthLevels, config_.marketDataFrequency);

    scheduleInitialWake(startTime);
}

void ZipAgent::wake(Timestamp timestamp)
{
    cancelAllOrders();
    chooseJob();
    refreshLimitValue();
    submitQuote();
    scheduleNextWake(timestamp);
}

void ZipAgent::onMarketDataMutationReceived(const MarketDataIncrementalMessage& message)
{
    if (!isRelevantMarket(message.header.marketId) || !isRelevantSymbol(message.header.symbol)) return;
    if (const auto* execution = std::get_if<PublicOrderExecuted>(&message.mutation);
        execution != nullptr && execution->tradePrimary) {
        pendingTradePrice_ = execution->price;
    }
}

void ZipAgent::onMarketDataReceived(const MarketData& data)
{
    if (!isRelevantMarket(data.marketId) || !isRelevantSymbol(data.symbol)) {
        return;
    }
    if (!pendingTradePrice_ && data.hasLastTrade) {
        pendingTradePrice_ = data.lastTradePrice;
    }
    respondToMarketData(data);
    pendingTradePrice_.reset();
}

std::optional<Price> ZipAgent::surplusUnitValue(
    const Symbol& symbol,
    Side side,
    Quantity quantity,
    Price limitPrice,
    Timestamp timestamp) const
{
    (void)limitPrice;
    return economicSurplusUnitValue(symbol, side, quantity, timestamp);
}

void ZipAgent::validateConfig()
{
    const auto validRange = [](double low, double high) {
        return std::isfinite(low) && std::isfinite(high) && low >= 0 && low <= high;
    };
    if (config_.tickSize <= 0 || config_.quantity == 0 || config_.depthLevels == 0 ||
        !validRange(config_.marginBuyMin, config_.marginBuyMax) ||
        !validRange(config_.marginSellMin, config_.marginSellMax) ||
        !validRange(config_.betaMin, config_.betaMax) || config_.betaMax > 1 ||
        !validRange(config_.momentumMin, config_.momentumMax) || config_.momentumMax > 1 ||
        !validRange(config_.absolutePerturbationMin, config_.absolutePerturbationMax) ||
        !validRange(config_.relativePerturbationMin, config_.relativePerturbationMax)) {
        throw std::invalid_argument("ZIP requires positive tick/quantity/depth, finite ordered nonnegative ranges, and beta/momentum in [0,1]");
    }
}

void ZipAgent::initializeStrategy()
{
    marginBuy_ = -uniformDouble(rng(), config_.marginBuyMin, config_.marginBuyMax);
    marginSell_ = uniformDouble(rng(), config_.marginSellMin, config_.marginSellMax);
    beta_ = uniformDouble(rng(), config_.betaMin, config_.betaMax);
    momentum_ = uniformDouble(rng(), config_.momentumMin, config_.momentumMax);
    absolutePerturbation_ = uniformDouble(rng(), config_.absolutePerturbationMin, config_.absolutePerturbationMax);
    relativePerturbation_ = uniformDouble(rng(), config_.relativePerturbationMin, config_.relativePerturbationMax);
    previousChange_ = 0.0;
}

void ZipAgent::chooseJob()
{
    if (holdings(config_.symbol) >= config_.inventoryLimit) {
        job_ = Side::Sell;
        return;
    }
    if (holdings(config_.symbol) <= -config_.inventoryLimit) {
        job_ = Side::Buy;
        return;
    }
    if (config_.side) {
        job_ = config_.side;
        return;
    }
    job_ = std::uniform_int_distribution<int>(0, 1)(rng()) == 0 ? Side::Buy : Side::Sell;
}

void ZipAgent::refreshLimitValue()
{
    limitValue_ = observedLimitValue();
    price_ = computedQuotePrice();
}

void ZipAgent::submitQuote()
{
    if (!job_ || !limitValue_ || !price_) {
        return;
    }
    const auto& marketId = singleTradingMarket();
    placeLimitOrder(
        marketId,
        config_.symbol,
        *job_,
        config_.quantity,
        *price_, TimeInForce::Day, limitValue_);
}

Price ZipAgent::observedLimitValue()
{
    if (job_) {
        return observedEconomicUnitValue(config_.symbol, *job_, config_.quantity, currentTime());
    }
    return std::max<Price>(1, config_.valuation);
}

Price ZipAgent::computedQuotePrice() const
{
    if (!job_ || !limitValue_) {
        return 1;
    }
    const auto margin = *job_ == Side::Buy ? marginBuy_ : marginSell_;
    return roundedPositivePrice(static_cast<double>(*limitValue_) * (1.0 + margin));
}

Price ZipAgent::targetUp(Price price)
{
    const auto relative = static_cast<double>(price) * (1.0 + relativePerturbation_ * uniformDouble(rng(), 0.0, 1.0));
    const auto absolute = absolutePerturbation_ * uniformDouble(rng(), 0.0, 1.0);
    const auto target = roundedPositivePrice(relative + absolute);
    return std::max<Price>(boundedPrice(price, config_.tickSize), target);
}

Price ZipAgent::targetDown(Price price)
{
    const auto relative = static_cast<double>(price) * (1.0 - relativePerturbation_ * uniformDouble(rng(), 0.0, 1.0));
    const auto absolute = absolutePerturbation_ * uniformDouble(rng(), 0.0, 1.0);
    const auto target = roundedPositivePrice(relative - absolute);
    return std::min<Price>(boundedPrice(price, -config_.tickSize), target);
}

bool ZipAgent::willingToTrade(Price price) const
{
    if (!job_ || !price_) {
        return false;
    }
    if (*job_ == Side::Buy) {
        return *price_ >= price;
    }
    return *price_ <= price;
}

void ZipAgent::profitAlter(Price targetPrice)
{
    if (!job_ || !limitValue_ || *limitValue_ == 0 || !price_) {
        return;
    }
    const auto difference = static_cast<double>(targetPrice) - static_cast<double>(*price_);
    const auto change = ((1.0 - momentum_) * (beta_ * difference)) + (momentum_ * previousChange_);
    previousChange_ = change;
    const auto newMargin = (static_cast<double>(*price_) + change) / static_cast<double>(*limitValue_) - 1.0;
    if (*job_ == Side::Buy) {
        marginBuy_ = std::clamp(newMargin, -1.0, 0.0);
    } else {
        marginSell_ = std::max(0.0, newMargin);
    }
    price_ = computedQuotePrice();
}

void ZipAgent::respondToMarketData(const MarketData& data)
{
    const auto bestBidPrice = data.hasBestBid ? std::optional<Price>{data.bestBidPrice} : std::nullopt;
    const auto bestBidQuantity = data.hasBestBid ? std::optional<Quantity>{data.bestBidQuantity} : std::nullopt;
    const auto bestAskPrice = data.hasBestAsk ? std::optional<Price>{data.bestAskPrice} : std::nullopt;
    const auto bestAskQuantity = data.hasBestAsk ? std::optional<Quantity>{data.bestAskQuantity} : std::nullopt;

    auto bidImproved = false;
    auto bidHit = false;
    if (bestBidPrice) {
        if (previousBestBidPrice_ && *previousBestBidPrice_ < *bestBidPrice) {
            bidImproved = true;
        } else if (pendingTradePrice_ && previousBestBidPrice_) {
            const auto priceDecreased = *previousBestBidPrice_ > *bestBidPrice;
            const auto samePriceSmallerQuantity =
                *previousBestBidPrice_ == *bestBidPrice && previousBestBidQuantity_ && bestBidQuantity &&
                *previousBestBidQuantity_ > *bestBidQuantity;
            bidHit = priceDecreased || samePriceSmallerQuantity;
        }
    } else if (pendingTradePrice_ && previousBestBidPrice_) {
        bidHit = true;
    }

    auto askImproved = false;
    auto askLifted = false;
    if (bestAskPrice) {
        if (previousBestAskPrice_ && *previousBestAskPrice_ > *bestAskPrice) {
            askImproved = true;
        } else if (pendingTradePrice_ && previousBestAskPrice_) {
            const auto priceIncreased = *previousBestAskPrice_ < *bestAskPrice;
            const auto samePriceSmallerQuantity =
                *previousBestAskPrice_ == *bestAskPrice && previousBestAskQuantity_ && bestAskQuantity &&
                *previousBestAskQuantity_ > *bestAskQuantity;
            askLifted = priceIncreased || samePriceSmallerQuantity;
        }
    } else if (pendingTradePrice_ && previousBestAskPrice_) {
        askLifted = true;
    }

    const auto deal = bidHit || askLifted;
    if (job_ && price_) {
        if (*job_ == Side::Sell) {
            if (deal && pendingTradePrice_) {
                if (*price_ <= *pendingTradePrice_) {
                    profitAlter(targetUp(*pendingTradePrice_));
                } else if (askLifted && !willingToTrade(*pendingTradePrice_)) {
                    profitAlter(targetDown(*pendingTradePrice_));
                }
            } else if (askImproved && bestBidPrice && *price_ > *bestBidPrice) {
                profitAlter(targetUp(*bestBidPrice));
            }
        } else {
            if (deal && pendingTradePrice_) {
                if (*price_ >= *pendingTradePrice_) {
                    profitAlter(targetDown(*pendingTradePrice_));
                } else if (bidHit && !willingToTrade(*pendingTradePrice_)) {
                    profitAlter(targetUp(*pendingTradePrice_));
                }
            } else if (bidImproved && bestAskPrice && *price_ < *bestAskPrice) {
                profitAlter(targetDown(*bestAskPrice));
            }
        }
    }

    previousBestBidPrice_ = bestBidPrice;
    previousBestBidQuantity_ = bestBidQuantity;
    previousBestAskPrice_ = bestAskPrice;
    previousBestAskQuantity_ = bestAskQuantity;
}

bool ZipAgent::isRelevantMarket(const MarketId& marketId) const
{
    return marketId == singleTradingMarket();
}

bool ZipAgent::isRelevantSymbol(const Symbol& symbol) const
{
    return symbol == config_.symbol;
}

}
