#include "lobex/agents/trading/strategies/hbl_order_history.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

OrderAccepted accepted(OrderId id, Timestamp time, Side side, Price price, Quantity quantity = 10)
{
    return {.timestamp = time, .orderId = id, .symbol = "XYZ", .side = side,
        .quantity = quantity, .price = price};
}

Trade trade(std::uint64_t id, Timestamp time, OrderId buy, OrderId sell, Quantity quantity = 1)
{
    return {.timestamp = time, .tradeId = id, .symbol = "XYZ", .buyOrderId = buy,
        .sellOrderId = sell, .quantity = quantity, .price = 100};
}

void recent_trade_orders_define_the_window_and_new_offers_are_included()
{
    HblOrderHistory history(2);
    history.accept(accepted(1, 10, Side::Buy, 99));
    history.accept(accepted(2, 10, Side::Sell, 101));
    history.trade(trade(1, 20, 1, 2));
    require(!history.lowerBound(), "HBL must wait for L trades with known accepted orders");
    history.accept(accepted(3, 30, Side::Buy, 98));
    history.accept(accepted(4, 30, Side::Sell, 102));
    history.trade(trade(2, 40, 3, 4));
    require(history.lowerBound() == 10, "recent trades reach back to their orders' submission times");
    history.accept(accepted(5, 50, Side::Buy, 97));
    history.accept(accepted(6, 50, Side::Sell, 103));
    const auto before = history.aggregatedEvidence(50, 100, HblBeliefWeighting::Quantity);
    require(before.size() == 6 && std::any_of(before.begin(), before.end(),
        [](const auto& row) { return row.price == 97; }),
        "offers after the latest trade must immediately contribute to beliefs");
    history.trade(trade(3, 60, 5, 6));
    require(history.lowerBound() == 30, "the boundary follows the orders in the most recent L trades");
    const auto after = history.aggregatedEvidence(60, 100, HblBeliefWeighting::Quantity);
    require(after.size() == 4 && std::none_of(after.begin(), after.end(),
        [](const auto& row) { return row.price == 99 || row.price == 101; }),
        "orders below the current lower boundary must leave the active evidence");
    require(history.storageStats().orders == 6 && history.storageStats().recentTrades == 2,
        "older records stay available while only L trades define the active boundary");
}

void long_resting_fills_move_the_window_backwards()
{
    HblOrderHistory history(1);
    history.accept(accepted(1, 10, Side::Buy, 99));
    history.accept(accepted(2, 10, Side::Sell, 101));
    history.trade(trade(1, 20, 1, 2));
    history.accept(accepted(3, 30, Side::Buy, 98));
    history.accept(accepted(4, 30, Side::Sell, 102));
    history.trade(trade(2, 40, 3, 4));
    history.cancel({.timestamp = 45, .orderId = 1, .canceledQuantity = 2});
    require(history.lowerBound() == 30 && history.storageStats().orders == 4 &&
        history.storageStats().cancellations == 1,
        "old records and their cancellations survive outside the active window");
    history.trade(trade(3, 50, 1, 2));
    const auto evidence = history.aggregatedEvidence(50, 100, HblBeliefWeighting::Quantity);
    require(history.lowerBound() == 10 && evidence.size() == 4,
        "a long-resting fill must bring the old orders and intervening offers back into evidence");
    const auto buy = std::find_if(evidence.begin(), evidence.end(), [](const auto& row) { return row.price == 99; });
    require(buy != evidence.end() && buy->filled == 2 && std::abs(buy->rejected - 3.1) < 1e-12,
        "restored evidence preserves previous fills and the cancellation's original age");
}

void partial_fills_cancellation_age_and_weighting_are_preserved()
{
    HblOrderHistory history(1);
    const auto buy = accepted(1, 10, Side::Buy, 99);
    history.accept(buy);
    history.accept(buy);
    history.accept(accepted(2, 10, Side::Sell, 101));
    history.accept(accepted(3, 10, Side::Buy, 99));
    history.cancel({.timestamp = 20, .orderId = 3, .canceledQuantity = 4});
    const auto first = trade(1, 30, 1, 2, 2);
    history.trade(first);
    history.trade(first);
    const auto quantity = history.aggregatedEvidence(60, 100, HblBeliefWeighting::Quantity);
    require(quantity.size() == 2 && quantity[0].offered == 20 && quantity[0].filled == 2 &&
        std::abs(quantity[0].rejected - 7.4) < 1e-12 && quantity[1].offered == 10 &&
        quantity[1].filled == 2 && std::abs(quantity[1].rejected - 4.0) < 1e-12,
        "quantity beliefs must preserve partial fills and cancellation-age rejection weights");
    const auto count = history.aggregatedEvidence(60, 100, HblBeliefWeighting::OrderCount);
    require(count[0].offered == 2 && count[0].filled == 1 &&
        std::abs(count[0].rejected - 0.34) < 1e-12 && count[1].filled == 1 && count[1].rejected == 0,
        "order-count beliefs must count partially filled orders as successful");
    require(history.storageStats().orders == 3 && history.storageStats().recentTrades == 1,
        "duplicate acceptances and executions must not grow history or double-count fills");
}

void records_are_retained_for_backward_windows_and_zero_memory_disables_history()
{
    HblOrderHistory history(2);
    for (std::uint64_t i = 1; i <= 10000; ++i) {
        const auto t = i * 10;
        history.accept(accepted(2 * i, t, Side::Buy, 99));
        history.accept(accepted(2 * i + 1, t, Side::Sell, 101));
        history.cancel({.timestamp = t + 1, .orderId = 2 * i, .canceledQuantity = 1});
        history.trade(trade(i, t + 2, 2 * i, 2 * i + 1));
    }
    const auto stats = history.storageStats();
    require(stats.orders == 20000 && stats.cancellations == 10000 && stats.recentTrades == 2,
        "archived semantics retain past orders and cancellations, with only L boundary-defining trades");
    HblOrderHistory disabled(0);
    disabled.accept(accepted(1, 10, Side::Buy, 99));
    disabled.trade(trade(1, 20, 1, 2));
    require(!disabled.lowerBound() && disabled.storageStats().orders == 0 &&
        disabled.aggregatedEvidence(20, 100, HblBeliefWeighting::Quantity).empty(),
        "zero memory must preserve the ZI fallback without retaining observations");
}

void fills_before_acceptance_wait_for_the_actual_submission_time()
{
    HblOrderHistory history(1);
    history.trade(trade(1, 20, 1, 2, 2));
    require(!history.lowerBound(), "missing acceptances must not produce a guessed window");
    history.accept(accepted(1, 5, Side::Buy, 99));
    history.accept(accepted(2, 10, Side::Sell, 101));
    require(history.lowerBound() == 5, "late acceptances restore the actual submission boundary");
    const auto evidence = history.aggregatedEvidence(30, 100, HblBeliefWeighting::Quantity);
    require(evidence.size() == 2 && evidence[0].filled == 2 && evidence[1].filled == 2,
        "a fill delivered before its acceptance remains part of the accepted offer's history");
}
}

int main()
{
    recent_trade_orders_define_the_window_and_new_offers_are_included();
    long_resting_fills_move_the_window_backwards();
    partial_fills_cancellation_age_and_weighting_are_preserved();
    records_are_retained_for_backward_windows_and_zero_memory_disables_history();
    fills_before_acceptance_wait_for_the_actual_submission_time();
    std::cout << "HBL archived history tests passed\n";
}
