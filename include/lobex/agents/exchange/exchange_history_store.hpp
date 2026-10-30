#pragma once

#include "lobex/core/trade.hpp"
#include "lobex/messages/market_data.hpp"
#include "lobex/messages/order_events.hpp"

#include <cstddef>
#include <vector>

namespace lobex {

enum class HistoryRetentionMode {
    Full,
    Streamed,
};

struct ExchangeHistoryConfig {
    HistoryRetentionMode mode{HistoryRetentionMode::Full};
};



class ExchangeHistoryStore {
public:
    explicit ExchangeHistoryStore(ExchangeHistoryConfig config = {});

    void append(const OrderEvent& event);
    void append(const Trade& trade);
    void append(const BatchAuctionReport& report);

    [[nodiscard]] const std::vector<OrderEvent>& events() const;
    [[nodiscard]] const std::vector<Trade>& trades() const;
    [[nodiscard]] const std::vector<BatchAuctionReport>& batchAuctionReports() const;
    [[nodiscard]] std::uint64_t totalEvents() const;
    [[nodiscard]] std::uint64_t totalTrades() const;

private:
    ExchangeHistoryConfig config_;
    std::vector<OrderEvent> events_;
    std::vector<Trade> trades_;
    std::vector<BatchAuctionReport> batchAuctionReports_;
    std::uint64_t totalEvents_{};
    std::uint64_t totalTrades_{};
};

}
