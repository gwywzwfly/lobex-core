#include "lobex/agents/trading/strategies/hbl_order_history.hpp"

#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {

using namespace lobex;

std::uint64_t workingSetBytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) != 0) {
        return static_cast<std::uint64_t>(counters.WorkingSetSize);
    }
#endif
    return 0;
}

void mix(std::uint64_t& hash, std::uint64_t value)
{
    hash ^= value;
    hash *= 1099511628211ULL;
}

void mixEvidence(std::uint64_t& hash, const std::vector<HblOrderEvidence>& evidence)
{
    mix(hash, evidence.size());
    for (const auto& row : evidence) {
        mix(hash, static_cast<std::uint64_t>(static_cast<unsigned char>(row.side)));
        mix(hash, row.price);
        mix(hash, std::bit_cast<std::uint64_t>(row.offered));
        mix(hash, std::bit_cast<std::uint64_t>(row.filled));
        mix(hash, std::bit_cast<std::uint64_t>(row.rejected));
    }
}

}

int main(int argc, char** argv)
{
    using namespace lobex;
    const auto orderCount = argc > 1
        ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10))
        : std::size_t{250'000};
    constexpr std::size_t historyLength = 20;
    constexpr double gracePeriod = 100.0;

    const auto memoryBefore = workingSetBytes();
    const auto started = std::chrono::steady_clock::now();
    HblOrderHistory history(historyLength);
    std::uint64_t signature = 1469598103934665603ULL;
    std::uint64_t nextTradeId = 1;

    for (std::size_t index = 1; index <= orderCount; ++index) {
        const auto timestamp = static_cast<Timestamp>(index * 10);
        history.accept(OrderAccepted{
            .timestamp = timestamp,
            .orderId = static_cast<OrderId>(index),
            .symbol = "XYZ",
            .side = index % 2 == 0 ? Side::Buy : Side::Sell,
            .quantity = 10,
            .price = static_cast<Price>(9'900 + index % 201),
        });
        if (index % 4 == 0) {
            history.cancel(OrderCanceled{
                .timestamp = timestamp + 1,
                .orderId = static_cast<OrderId>(index),
                .canceledQuantity = 2,
            });
        }
        if (index % 1'000 == 0) {
            history.cancel(OrderCanceled{
                .timestamp = timestamp + 1,
                .orderId = static_cast<OrderId>(index),
                .canceledQuantity = 1,
            });
        }
        if (index % 10 == 0) {
            const Trade trade{
                .timestamp = timestamp + 2,
                .tradeId = nextTradeId++,
                .symbol = "XYZ",
                .buyOrderId = static_cast<OrderId>(index),
                .sellOrderId = static_cast<OrderId>(index - 1),
                .quantity = 1,
                .price = static_cast<Price>(9'900 + index % 201),
            };
            history.trade(trade);
            if (index % 50'000 == 0) history.trade(trade);
        }
        if (index % 5'000 == 0 && history.lowerBound()) {
            mixEvidence(signature,
                history.aggregatedEvidence(timestamp + 3, gracePeriod, HblBeliefWeighting::Quantity));
            mixEvidence(signature,
                history.aggregatedEvidence(timestamp + 3, gracePeriod, HblBeliefWeighting::OrderCount));
        }
    }

    if (orderCount >= 2) {
        const auto timestamp = static_cast<Timestamp>(orderCount * 10 + 10);
        history.trade(Trade{
            .timestamp = timestamp,
            .tradeId = nextTradeId,
            .symbol = "XYZ",
            .buyOrderId = 2,
            .sellOrderId = 1,
            .quantity = 1,
            .price = 10'000,
        });
        mixEvidence(signature,
            history.aggregatedEvidence(timestamp + 1, gracePeriod, HblBeliefWeighting::Quantity));
        mixEvidence(signature,
            history.aggregatedEvidence(timestamp + 1, gracePeriod, HblBeliefWeighting::OrderCount));
    }
    mix(signature, history.lowerBound().value_or(0));

    const auto finished = std::chrono::steady_clock::now();
    const auto memoryAfter = workingSetBytes();
    const auto stats = history.storageStats();
    std::cout << "orders=" << orderCount << '\n'
              << "signature=" << signature << '\n'
              << "elapsed_ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(finished - started).count() << '\n'
              << "working_set_before_bytes=" << memoryBefore << '\n'
              << "working_set_after_bytes=" << memoryAfter << '\n'
              << "working_set_delta_bytes="
              << (memoryAfter >= memoryBefore ? memoryAfter - memoryBefore : 0) << '\n'
              << "retained_orders=" << stats.orders << '\n'
              << "recent_trades=" << stats.recentTrades << '\n'
              << "cancellation_records=" << stats.cancellations << '\n';
}
