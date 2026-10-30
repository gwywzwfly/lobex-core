#include "lobex/agents/exchange/exchange_history_store.hpp"

namespace lobex {

ExchangeHistoryStore::ExchangeHistoryStore(ExchangeHistoryConfig config)
    : config_(config)
{
}

void ExchangeHistoryStore::append(const OrderEvent& event)
{
    ++totalEvents_;
    if (config_.mode == HistoryRetentionMode::Full) events_.push_back(event);
}

void ExchangeHistoryStore::append(const Trade& trade)
{
    ++totalTrades_;
    if (config_.mode == HistoryRetentionMode::Full) trades_.push_back(trade);
}

void ExchangeHistoryStore::append(const BatchAuctionReport& report)
{
    if (config_.mode == HistoryRetentionMode::Full) batchAuctionReports_.push_back(report);
}

const std::vector<OrderEvent>& ExchangeHistoryStore::events() const
{
    return events_;
}

const std::vector<Trade>& ExchangeHistoryStore::trades() const
{
    return trades_;
}

const std::vector<BatchAuctionReport>& ExchangeHistoryStore::batchAuctionReports() const
{
    return batchAuctionReports_;
}

std::uint64_t ExchangeHistoryStore::totalEvents() const
{
    return totalEvents_;
}

std::uint64_t ExchangeHistoryStore::totalTrades() const
{
    return totalTrades_;
}

}
