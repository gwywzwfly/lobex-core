#pragma once

#include "lobex/core/trade.hpp"
#include "lobex/messages/order_events.hpp"
#include "lobex/messages/market_data.hpp"

#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace lobex {

struct BookMutationRecord {
    MarketDataHeader header;
    BookMutation mutation;
};

struct BookSnapshotRecord {
    Symbol symbol;
    Side side{};
    std::vector<DepthLevel> levels;
};

struct TradeRecord {
    Trade trade;
    std::optional<Price> fundamentalValue;
};

struct BatchAuctionRecord {
    BatchAuctionReport report;
};

struct FundamentalRecord {
    Symbol symbol;
    Timestamp timestamp{};
    Price value{};
    bool operator==(const FundamentalRecord&) const = default;
};

struct TraderPnlSnapshot {
    Cash startingCash{};
    Cash cash{};
    Cash realizedCashPnl{};
    Symbol symbol;
    Position inventory{};
    Price markPrice{};
    Cash markedValue{};
    Cash markedPnl{};
    Cash executionSurplus{};
    Cash privateInventoryValue{};
    Cash economicSurplus{};
};


struct MarketMark {
    MarketId marketId;
    Timestamp observedTimestamp{};
    Price price{};
};

struct TraderStateRecord {
    AgentId agentId{};
    std::string name;
    std::string type;
    std::string reason;
    std::vector<MarketId> tradingMarkets;
    std::vector<MarketId> subscribedMarkets;
    std::size_t openOrders{};
    std::size_t pendingOrders{};
    std::optional<MarketMark> marketMark;
    TraderPnlSnapshot pnl;
    std::optional<FundamentalRecord> fundamentalMark;
    std::optional<TraderPnlSnapshot> fundamentalPnl;
};

struct ValuationRecord {
    AgentId agentId{};
    Symbol symbol;
    std::optional<Price> observation;
    Price valuation{};
    bool hasEstimate{};
    Timestamp posteriorTimestamp{};
    double posteriorMean{};
    double posteriorVariance{};
    Timestamp forecastTimestamp{};
    double forecastMean{};
    double forecastVariance{};
    bool operator==(const ValuationRecord&) const = default;
};

struct PrivateValuesRecord {
    AgentId agentId{};
    std::string type;
    std::vector<MarketId> tradingMarkets;
    Position radius{};
    double variance{};
    Quantity lotSize{};
    Position minimumPosition{};
    Position maximumPosition{};
    std::vector<Cash> values;
};

struct MessageTraceRecord {
    std::string recordType;
    Timestamp scheduledTimestamp{};
    Timestamp deliveryTimestamp{};
    Sequence messageSequence{};
    std::optional<AgentId> source;
    std::optional<AgentId> destination;
    std::string label;
    std::size_t queueDepth{};
};

using SimulationRecordPayload = std::variant<OrderEvent, TradeRecord, BatchAuctionRecord, BookMutationRecord, MessageTraceRecord,
    FundamentalRecord, TraderStateRecord, ValuationRecord, PrivateValuesRecord, BookSnapshotRecord>;

struct SimulationRecord {
    Sequence sessionSequence{};
    Timestamp recordedTimestamp{};
    MarketId marketId;
    SimulationRecordPayload payload;
};



class SimulationDataSink {
public:
    virtual ~SimulationDataSink() = default;
    virtual void record(const SimulationRecord& record) = 0;
    virtual void flush() {}
};

}
