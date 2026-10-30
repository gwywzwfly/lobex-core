#pragma once

#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"

#include <optional>
#include <string>

namespace lobex {

enum class MarketMakerQuoteSource { LocalBbo, SipNbbo };

struct MarketMakerAgentConfig {
    MarketId marketId;
    Quantity quantity{1};
    std::size_t levels{8};
    Price spacing{10};


    Price spread{16};
    WakeScheduleConfig wakeSchedule{.model = WakeModelType::ExponentialDelay, .meanDelay = 1.0 / 0.035};
    MarketMakerQuoteSource quoteSource{MarketMakerQuoteSource::LocalBbo};
    std::optional<AgentId> sipAgentId;
    MarketId nbboMarketId{"NBBO"};
};

class MarketMakerAgent : public TradingAgent {
public:
    MarketMakerAgent(AgentId id, std::string name, Symbol symbol, MarketMakerAgentConfig config = {},
        Cash startingCash = 10000000);
    [[nodiscard]] const MarketMakerAgentConfig& config() const { return config_; }
    [[nodiscard]] std::optional<Price> lastMidpoint() const { return lastMidpoint_; }
    [[nodiscard]] std::optional<Price> cachedBestBid() const { return quote_.bid; }
    [[nodiscard]] std::optional<Price> cachedBestAsk() const { return quote_.ask; }
    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onTradeReceived(const TradePrintMessage& message) override;

private:
    struct Quote {
        std::optional<Price> bid;
        std::optional<Price> ask;
    };
    void placeLadder();
    void cacheTrade(Price price, Timestamp timestamp, Sequence sourceSequence);

    Symbol symbol_;
    MarketMakerAgentConfig config_;
    MarketId marketId_;
    Quote quote_;
    std::optional<Timestamp> quoteTime_;
    Sequence quoteSequence_{};
    std::optional<Price> observedLastTrade_;
    Timestamp tradeTime_{};
    Sequence tradeSourceSequence_{};
    std::optional<Timestamp> lastWakeTime_;
    std::optional<Price> lastMidpoint_;
};

}
