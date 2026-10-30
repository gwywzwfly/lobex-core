#include "lobex/kernel/online_metrics_collector.hpp"

namespace lobex {

void OnlineMetricsCollector::record(const SimulationRecord& record)
{
    if (!std::holds_alternative<OrderEvent>(record.payload) && !std::holds_alternative<TradeRecord>(record.payload) &&
        !std::holds_alternative<BatchAuctionRecord>(record.payload) &&
        !std::holds_alternative<BookMutationRecord>(record.payload) && !std::holds_alternative<MessageTraceRecord>(record.payload)) return;
    auto& metrics = metrics_[record.marketId];
    if (std::holds_alternative<OrderEvent>(record.payload)) {
        ++metrics.events;
    } else if (const auto* trade = std::get_if<TradeRecord>(&record.payload)) {
        ++metrics.trades;
        metrics.tradedVolume += trade->trade.quantity;
    } else if (std::holds_alternative<BatchAuctionRecord>(record.payload)) {
        ++metrics.batchAuctions;
    } else if (std::holds_alternative<BookMutationRecord>(record.payload)) {
        ++metrics.bookMutations;
    } else if (std::holds_alternative<MessageTraceRecord>(record.payload)) {
        ++metrics.messageRecords;
    }
}

const OnlineMarketMetrics& OnlineMetricsCollector::metrics(const MarketId& marketId) const
{
    const auto found = metrics_.find(marketId);
    return found == metrics_.end() ? empty_ : found->second;
}

const std::map<MarketId, OnlineMarketMetrics>& OnlineMetricsCollector::allMetrics() const
{
    return metrics_;
}

}
