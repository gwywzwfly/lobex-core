#pragma once

#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"

#include <optional>
#include <string>

namespace lobex {

struct ZipAgentConfig {
    AgentId id{};
    std::string name{"zip"};
    MarketId marketId;
    Symbol symbol;
    Price valuation{};
    Quantity quantity{1};
    Position inventoryLimit{100};
    PrivateValueConfig privateValueConfig{.enabled = true};
    Price tickSize{1};
    std::size_t depthLevels{1};
    Timestamp marketDataFrequency{0};
    std::optional<Side> side;
    double marginBuyMin{0.05};
    double marginBuyMax{0.35};
    double marginSellMin{0.05};
    double marginSellMax{0.35};
    double betaMin{0.1};
    double betaMax{0.5};
    double momentumMin{0.0};
    double momentumMax{0.1};
    double absolutePerturbationMin{0.01};
    double absolutePerturbationMax{0.05};
    double relativePerturbationMin{0.01};
    double relativePerturbationMax{0.05};
    WakeScheduleConfig wakeSchedule;
};

class ZipAgent : public TradingAgent {
public:
    explicit ZipAgent(ZipAgentConfig config);

    [[nodiscard]] const ZipAgentConfig& config() const;

    void onSimulationStarting(Timestamp startTime) override;
    void wake(Timestamp timestamp) override;
    void onMarketDataReceived(const MarketData& data) override;
    void onMarketDataMutationReceived(const MarketDataIncrementalMessage& message) override;

protected:
    [[nodiscard]] std::optional<Price> surplusUnitValue(
        const Symbol& symbol,
        Side side,
        Quantity quantity,
        Price limitPrice,
        Timestamp timestamp) const override;

private:
    void validateConfig();
    void initializeStrategy();
    void chooseJob();
    void refreshLimitValue();
    void submitQuote();
    [[nodiscard]] Price observedLimitValue();
    [[nodiscard]] Price computedQuotePrice() const;
    [[nodiscard]] Price targetUp(Price price);
    [[nodiscard]] Price targetDown(Price price);
    [[nodiscard]] bool willingToTrade(Price price) const;
    void profitAlter(Price targetPrice);
    void respondToMarketData(const MarketData& data);
    [[nodiscard]] bool isRelevantMarket(const MarketId& marketId) const;
    [[nodiscard]] bool isRelevantSymbol(const Symbol& symbol) const;

    ZipAgentConfig config_;
    double marginBuy_{};
    double marginSell_{};
    double beta_{};
    double momentum_{};
    double absolutePerturbation_{};
    double relativePerturbation_{};
    double previousChange_{};
    std::optional<Side> job_;
    std::optional<Price> limitValue_;
    std::optional<Price> price_;
    std::optional<Price> previousBestBidPrice_;
    std::optional<Quantity> previousBestBidQuantity_;
    std::optional<Price> previousBestAskPrice_;
    std::optional<Quantity> previousBestAskQuantity_;
    std::optional<Price> pendingTradePrice_;
};

}
