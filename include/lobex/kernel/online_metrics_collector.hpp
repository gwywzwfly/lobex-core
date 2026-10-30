#pragma once

#include "lobex/kernel/simulation_data_sink.hpp"

#include <map>

namespace lobex {

struct OnlineMarketMetrics {
    std::uint64_t events{};
    std::uint64_t trades{};
    Quantity tradedVolume{};
    std::uint64_t batchAuctions{};
    std::uint64_t bookMutations{};
    std::uint64_t messageRecords{};
};



class OnlineMetricsCollector final : public SimulationDataSink {
public:
    void record(const SimulationRecord& record) override;

    [[nodiscard]] const OnlineMarketMetrics& metrics(const MarketId& marketId) const;
    [[nodiscard]] const std::map<MarketId, OnlineMarketMetrics>& allMetrics() const;

private:
    std::map<MarketId, OnlineMarketMetrics> metrics_;
    OnlineMarketMetrics empty_;
};

}
