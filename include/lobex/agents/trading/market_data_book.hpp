#pragma once

#include "lobex/messages/agent_messages.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace lobex {




class MarketDataBook {
public:
    void reset(MarketData snapshot)
    {
        data_ = std::move(snapshot);
        initialized_ = true;
    }

    [[nodiscard]] bool apply(const DepthUpdateMessage& update)
    {
        if (initialized_ && (data_.marketId != update.header.marketId ||
            data_.symbol != update.header.symbol ||
            update.header.sourceMutationSequence <= data_.sourceSequence)) {
            return false;
        }
        if (!initialized_) {
            data_.marketId = update.header.marketId;
            data_.symbol = update.header.symbol;
            initialized_ = true;
        }
        auto& levels = update.level.side == Side::Buy ? data_.bidDepth : data_.askDepth;
        const auto found = std::find_if(levels.begin(), levels.end(), [&](const DepthLevel& level) {
            return level.price == update.level.price;
        });
        if (update.level.totalQuantity == 0) {
            if (found != levels.end()) levels.erase(found);
        } else if (found == levels.end()) {
            levels.push_back({.price = update.level.price, .quantity = update.level.totalQuantity});
        } else {
            found->quantity = update.level.totalQuantity;
        }
        std::sort(data_.bidDepth.begin(), data_.bidDepth.end(),
            [](const DepthLevel& lhs, const DepthLevel& rhs) { return lhs.price > rhs.price; });
        std::sort(data_.askDepth.begin(), data_.askDepth.end(),
            [](const DepthLevel& lhs, const DepthLevel& rhs) { return lhs.price < rhs.price; });

        data_.timestamp = update.header.exchangeTimestamp;
        data_.sourceSequence = update.header.sourceMutationSequence;
        data_.hasBestBid = update.bbo.hasBestBid;
        data_.bestBidMarketId = update.bbo.bestBidMarketId;
        data_.bestBidOrderId = update.bbo.bestBidOrderId;
        data_.bestBidPrice = update.bbo.bestBidPrice;
        data_.bestBidQuantity = update.bbo.bestBidQuantity;
        data_.hasBestAsk = update.bbo.hasBestAsk;
        data_.bestAskMarketId = update.bbo.bestAskMarketId;
        data_.bestAskOrderId = update.bbo.bestAskOrderId;
        data_.bestAskPrice = update.bbo.bestAskPrice;
        data_.bestAskQuantity = update.bbo.bestAskQuantity;
        return true;
    }

    void apply(const TradePrintMessage& update)
    {
        if (!initialized_) {
            data_.marketId = update.header.marketId;
            data_.symbol = update.header.symbol;
            initialized_ = true;
        }
        data_.hasLastTrade = true;
        data_.lastTradePrice = update.trade.price;
        data_.timestamp = std::max(data_.timestamp, update.header.exchangeTimestamp);
    }

    [[nodiscard]] MarketData view(std::size_t depthLevels) const
    {
        auto result = data_;
        const auto levels = std::max<std::size_t>(1, depthLevels);
        if (result.bidDepth.size() > levels) result.bidDepth.resize(levels);
        if (result.askDepth.size() > levels) result.askDepth.resize(levels);
        return result;
    }

    [[nodiscard]] const MarketData& fullView() const { return data_; }
    [[nodiscard]] bool initialized() const { return initialized_; }

private:
    MarketData data_;
    bool initialized_{};
};

}
