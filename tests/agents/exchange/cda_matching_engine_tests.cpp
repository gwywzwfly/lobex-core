#include "lobex/agents/exchange/exchange.hpp"

#include <cstdlib>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <variant>

namespace {

using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

Quantity totalExecuted(const Exchange& exchange)
{
    Quantity total = 0;
    for (const auto& trade : exchange.trades()) {
        total += trade.quantity;
    }
    return total;
}

std::optional<RejectReason> lastRejectReason(const Exchange& exchange)
{
    for (auto event = exchange.events().rbegin(); event != exchange.events().rend(); ++event) {
        if (const auto* rejected = std::get_if<OrderRejected>(&*event)) {
            return rejected->reason;
        }
    }
    return std::nullopt;
}

void requireNotCrossed(const Exchange& exchange, const Symbol& symbol, const std::string& message)
{
    const auto bid = exchange.book(symbol).bestOrder(Side::Buy);
    const auto ask = exchange.book(symbol).bestOrder(Side::Sell);
    require(!bid || !ask || *bid->price < *ask->price, message);
}

void cda_matches_immediately_at_resting_price()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto bid = exchange.submit({.agentId = 1, .userRef = 10, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    const auto ask = exchange.submit({.agentId = 2, .userRef = 11, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 90});

    require(bid != 0 && ask != 0, "CDA orders should be accepted");
    require(exchange.trades().size() == 1, "CDA should execute immediately");
    require(exchange.trades().front().price == 100, "CDA trade should execute at resting price");
    require(exchange.trades().front().quantity == 4, "CDA trade quantity should equal smaller order");
    unsigned executionReports{};
    for (const auto& event : exchange.events()) {
        if (const auto* execution = std::get_if<OrderExecuted>(&event)) {
            require(execution->tradeId == exchange.trades().front().tradeId,
                "both CDA execution reports must identify the core trade");
            ++executionReports;
        }
    }
    require(executionReports == 2, "a CDA trade must create one execution report per counterparty");

    const auto bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    require(bestBid && bestBid->id == bid && bestBid->quantity == 6, "CDA should leave the bid remainder resting");
}

void cda_book_entry_does_not_create_a_private_resting_event()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto orderId = exchange.submit({
        .agentId = 1,
        .userRef = 10,
        .symbol = "XYZ",
        .side = Side::Buy,
        .quantity = 5,
        .price = 100,
    });

    require(orderId != 0 && exchange.events().size() == 1 &&
            std::holds_alternative<OrderAccepted>(exchange.events().front()),
        "a resting book entry must produce only the private acceptance event");
    const auto bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    require(bestBid && bestBid->id == orderId && bestBid->quantity == 5,
        "removing the private resting event must not remove the order from the book");
}

void cda_sweeps_multiple_price_levels_fifo()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto ask1 = exchange.submit({.agentId = 2, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 99});
    const auto ask2 = exchange.submit({.agentId = 3, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 6, .price = 100});
    const auto ask3 = exchange.submit({.agentId = 4, .userRef = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 101});
    const auto bid = exchange.submit({.agentId = 1, .userRef = 4, .symbol = "XYZ", .side = Side::Buy, .quantity = 15, .price = 101});

    require(ask1 != 0 && ask2 != 0 && ask3 != 0 && bid != 0, "CDA sweep orders should be accepted");
    require(exchange.trades().size() == 3, "CDA sweep should create one trade per consumed price level");
    require(exchange.trades()[0].price == 99 && exchange.trades()[0].quantity == 4, "CDA should consume the best ask first");
    require(exchange.trades()[1].price == 100 && exchange.trades()[1].quantity == 6, "CDA should consume the next ask second");
    require(exchange.trades()[2].price == 101 && exchange.trades()[2].quantity == 5, "CDA should partially consume the third ask");

    const auto bestAsk = exchange.book("XYZ").bestOrder(Side::Sell);
    require(bestAsk && bestAsk->id == ask3 && bestAsk->quantity == 5, "CDA should leave the final ask remainder at the same level");
    require(!exchange.book("XYZ").bestOrder(Side::Buy), "CDA sweep should fully consume the incoming buy");
}

void cda_rejects_unknown_symbols_and_supports_cancel()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto rejected = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "BAD", .side = Side::Buy, .quantity = 1, .price = 1});
    require(rejected == 0, "unknown symbol should not receive an order id");

    const auto orderId = exchange.submit({.agentId = 1, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 7, .price = 99});
    exchange.cancel({.agentId = 1, .userRef = 2, .remainingQuantity = 3});
    auto bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    require(bestBid && bestBid->quantity == 3, "partial cancel should reduce resting quantity");

    exchange.cancel({.agentId = 1, .userRef = 2});
    bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    require(!bestBid, "full cancel should remove the order");
}

void cda_replaces_resting_order_with_new_priority()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto oldOrder = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 100});
    const auto replacement = exchange.replace({.agentId = 1, .originalUserRef = 1,
        .replacementUserRef = 2, .quantity = 7, .price = 101});

    require(oldOrder != 0 && replacement != 0, "replacement should receive a new order id");
    require(replacement != oldOrder, "replace should use cancel-plus-new-order semantics");
    require(!exchange.book("XYZ").getOrder(oldOrder), "old order should be removed after replace");
    const auto bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    require(bestBid && bestBid->id == replacement && bestBid->quantity == 7 && *bestBid->price == 101, "replacement should rest with new price and quantity");
}

void cda_replace_can_cross_and_execute()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto bid = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 99});
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 101});
    const auto replacement = exchange.replace({.agentId = 1, .originalUserRef = 1,
        .replacementUserRef = 3, .quantity = 5, .price = 101});

    require(replacement != 0, "crossing replace should be accepted");
    require(exchange.trades().size() == 1, "crossing replace should execute against resting liquidity");
    require(exchange.trades().front().price == 101, "crossing replace should execute at resting price");
    require(exchange.book("XYZ").orderIds().empty(), "fully crossing replace should leave no resting orders");
}

void cda_rejects_invalid_order_inputs()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto zeroQuantity = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 0, .price = 100});
    const auto zeroPrice = exchange.submit({.agentId = 1, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 0});
    const auto negativePrice = exchange.submit({.agentId = 1, .userRef = 3, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = -1});

    require(zeroQuantity == 0, "zero quantity should be rejected");
    require(zeroPrice == 0, "zero price should be rejected");
    require(negativePrice == 0 && lastRejectReason(exchange) == RejectReason::InvalidPrice,
        "negative price should be rejected as invalid");
    require(exchange.book("XYZ").orderIds().empty(), "rejected orders should not rest on the book");

    const auto resting = exchange.submit({.agentId = 1, .userRef = 4, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    const auto replacement = exchange.replace({.agentId = 1, .originalUserRef = 4,
        .replacementUserRef = 5, .quantity = 1, .price = -1});
    require(resting != 0 && replacement == 0 && lastRejectReason(exchange) == RejectReason::InvalidPrice,
        "negative replacement price should be rejected as invalid");
    require(exchange.book("XYZ").getOrder(resting).has_value(),
        "invalid replacement should leave the original order resting");
}

void cda_ioc_executes_partial_and_cancels_remainder()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    exchange.submit({.agentId = 2, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 100});
    const auto ioc = exchange.submit({.agentId = 1, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100, .tif = TimeInForce::ImmediateOrCancel});

    require(ioc != 0, "IOC order should be accepted before processing");
    require(exchange.trades().size() == 1, "IOC should execute available liquidity");
    require(exchange.trades().front().quantity == 4, "IOC should execute only available quantity");
    require(!exchange.book("XYZ").bestOrder(Side::Buy), "IOC remainder should not rest on the bid book");
}

void cda_self_match_prevention_cancels_incoming()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto ask = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 100});
    const auto bid = exchange.submit({.agentId = 1, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 100});

    require(ask != 0 && bid != 0, "self-match orders should be accepted before prevention applies");
    require(exchange.trades().empty(), "self-match prevention should block the trade");
    const auto bestAsk = exchange.book("XYZ").bestOrder(Side::Sell);
    require(bestAsk && bestAsk->id == ask, "self-match prevention should leave the resting order intact");
    require(!exchange.book("XYZ").bestOrder(Side::Buy), "self-match prevention should cancel the incoming order");
}

void cda_close_cancels_resting_orders_and_rejects_new_orders()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});

    const auto resting = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 100});
    exchange.close();
    const auto rejected = exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 100});

    require(resting != 0, "resting order should be accepted before close");
    require(rejected == 0, "new orders after close should be rejected");
    require(exchange.book("XYZ").orderIds().empty(), "close should remove resting DAY orders");
}

void cda_rejects_orders_before_configured_open()
{
    Exchange exchange({
        .engine = EngineType::ContinuousDoubleAuction,
        .symbols = {"XYZ"},
        .marketOpen = 10,
        .marketClose = 20,
        .initialSession = ExchangeSessionState::PreOpen,
    });

    const auto beforeOpen = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    require(beforeOpen == 0, "pre-open exchange should reject new orders");
    require(lastRejectReason(exchange) == RejectReason::NotOpen, "pre-open rejection should use NotOpen reason");

    exchange.advanceTo(10);
    const auto openOrder = exchange.submit({.agentId = 1, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    require(openOrder != 0, "exchange should accept orders after configured open");
    require(exchange.sessionState() == ExchangeSessionState::Open, "exchange should transition to open after market open");
}

void cda_halt_blocks_new_orders_but_allows_cancel()
{
    Exchange exchange({.engine = EngineType::ContinuousDoubleAuction, .symbols = {"XYZ"}});
    const auto orderId = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 100});

    exchange.halt();
    const auto haltedOrder = exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 99});
    require(haltedOrder == 0, "halted exchange should reject new orders");
    require(lastRejectReason(exchange) == RejectReason::Halted, "halted rejection should use Halted reason");

    exchange.cancel({.agentId = 1, .userRef = 1});
    require(exchange.book("XYZ").orderIds().empty(), "halted exchange should still allow resting order cancellation");

    exchange.resume();
    const auto resumedOrder = exchange.submit({.agentId = 2, .userRef = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 101});
    require(resumedOrder != 0, "resumed exchange should accept new orders");
}

void cda_auto_close_cancels_resting_orders()
{
    Exchange exchange({
        .engine = EngineType::ContinuousDoubleAuction,
        .symbols = {"XYZ"},
        .marketOpen = 0,
        .marketClose = 5,
    });

    const auto orderId = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 100});
    require(orderId != 0, "order should be accepted before close");

    exchange.advanceTo(6);
    require(exchange.sessionState() == ExchangeSessionState::Closed, "exchange should auto-close after configured close time");
    require(exchange.book("XYZ").orderIds().empty(), "auto-close should cancel resting orders");
}

void cda_seeded_order_flow_keeps_book_uncrossed()
{
    Exchange exchange({
        .engine = EngineType::ContinuousDoubleAuction,
        .symbols = {"XYZ"},
        .selfMatchPrevention = false,
    });
    std::mt19937_64 rng(7);
    std::uniform_int_distribution<int> sideDist(0, 1);
    std::uniform_int_distribution<Price> priceDist(95, 105);
    std::uniform_int_distribution<Quantity> quantityDist(1, 20);
    std::uniform_int_distribution<AgentId> agentDist(1, 20);

    for (std::size_t i = 0; i < 300; ++i) {
        exchange.submit({
            .agentId = agentDist(rng),
            .userRef = i + 1,
            .symbol = "XYZ",
            .side = sideDist(rng) == 0 ? Side::Buy : Side::Sell,
            .quantity = quantityDist(rng),
            .price = priceDist(rng),
        });
        requireNotCrossed(exchange, "XYZ", "CDA should never leave a crossed book after processing an order");
    }

    require(exchange.trades().size() > 25, "seeded CDA flow should generate substantial trade activity");
    require(totalExecuted(exchange) > 250, "seeded CDA flow should execute substantial volume");
}

void cda_rejects_changes_by_non_owner()
{
    Exchange exchange({.symbols = {"XYZ"}});
    const auto order = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    exchange.cancel({.agentId = 2, .userRef = 1, .remainingQuantity = 5});
    require(lastRejectReason(exchange) == RejectReason::UnknownOrder, "non-owner cancel must be rejected");
    require(exchange.book("XYZ").getOrder(order)->quantity == 10, "non-owner cancel must preserve the order");
    require(exchange.replace({.agentId = 2, .originalUserRef = 1, .replacementUserRef = 2,
        .quantity = 2, .price = 101}) == 0,
        "non-owner replacement must be rejected");
    require(exchange.book("XYZ").getOrder(order)->price == 100, "non-owner replacement must preserve the price");
    exchange.cancel({.agentId = 1, .userRef = 1, .remainingQuantity = 4});
    require(exchange.book("XYZ").getOrder(order)->quantity == 4, "owner can still reduce the order");
}

void cda_operations_share_explicit_time_and_preserve_fifo()
{
    Exchange exchange({.symbols = {"XYZ"}, .marketClose = 50});
    exchange.advanceTo(50);
    const auto first = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 100});
    const auto second = exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 100});
    require(first && second, "multiple orders can arrive at the closing tick");
    const auto a = exchange.book("XYZ").getOrder(first);
    const auto b = exchange.book("XYZ").getOrder(second);
    require(a->receivedAt == 50 && b->receivedAt == 50 && a->sequence < b->sequence,
        "sequence, not a fabricated timestamp, distinguishes simultaneous orders");
    exchange.submit({.agentId = 3, .userRef = 3, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    require(exchange.trades().front().sellOrderId == first, "same-tick orders retain FIFO priority");
    const auto replacement = exchange.replace({.agentId = 1, .originalUserRef = 1,
        .replacementUserRef = 4, .quantity = 1, .price = 100});
    require(replacement && exchange.bestAsk("XYZ")->firstOrderId == second, "replacement loses priority without advancing time");
    exchange.cancel({.agentId = 2, .userRef = 2});
    exchange.submit({.agentId = 3, .userRef = 5, .symbol = "XYZ", .side = Side::Buy, .quantity = 0, .price = 100});
    exchange.close();
    for (const auto& event : exchange.events()) {
        require(std::visit([](const auto& value) { return value.timestamp == 50; }, event),
            "submit, fill, replace, cancel, reject and close all use explicit exchange time");
    }
    require(exchange.now() == 50, "order activity does not advance standalone time");
}

}

void native_market_orders_sweep_live_liquidity()
{
    using namespace lobex;
    Exchange exchange({.symbols = {"XYZ"}});
    const auto first = exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 101});
    const auto second = exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 101});
    const auto third = exchange.submit({.agentId = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 105});
    const auto market = exchange.submit({.agentId = 4, .userRef = 77, .symbol = "XYZ", .side = Side::Buy,
        .quantity = 7, .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market});
    require(market != 0 && exchange.trades().size() == 3, "native buy must sweep multiple prices under one identity");
    require(exchange.trades()[0].sellOrderId == first && exchange.trades()[1].sellOrderId == second &&
        exchange.trades()[2].sellOrderId == third, "native market order must preserve price-time priority");
    require(exchange.trades()[0].price == 101 && exchange.trades()[2].price == 105 &&
        exchange.trades()[2].quantity == 2, "native market fills must use live resting prices and exact remaining size");
    for (const auto& trade : exchange.trades()) require(trade.buyOrderId == market, "one market request must have one order id");
    require(!exchange.bestBid("XYZ") && exchange.bestAsk("XYZ")->quantity == 2,
        "filled market order must not rest and must leave unused opposite liquidity");
    exchange.submit({.agentId = 5, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 6, .symbol = "XYZ", .side = Side::Buy, .quantity = 3, .price = 95});
    const auto sell = exchange.submit({.agentId = 7, .symbol = "XYZ", .side = Side::Sell, .quantity = 8,
        .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market});
    require(exchange.trades().size() == 5 && exchange.trades()[3].price == 100 && exchange.trades()[4].price == 95,
        "native sell must consume bids from highest to lowest");
    const auto* canceled = std::get_if<OrderCanceled>(&exchange.events().back());
    require(canceled && canceled->orderId == sell && canceled->canceledQuantity == 3 &&
        canceled->reason == CancelReason::ImmediateOrCancel, "insufficient market liquidity must cancel exact remainder");
    const auto empty = exchange.submit({.agentId = 8, .symbol = "XYZ", .side = Side::Sell, .quantity = 1,
        .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market});
    canceled = std::get_if<OrderCanceled>(&exchange.events().back());
    require(empty && canceled && canceled->orderId == empty && canceled->canceledQuantity == 1,
        "empty opposite book must accept then cancel the market order");
    require(exchange.replace({.agentId = 8, .originalUserRef = 88, .replacementUserRef = 89,
        .quantity = 1, .price = 100}) == 0,
        "completed market order cannot be replaced");
}

void native_order_validation_and_self_match()
{
    using namespace lobex;
    Exchange exchange({.symbols = {"XYZ"}});
    require(exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1}) == 0,
        "limit orders require a price");
    require(exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1,
        .type = OrderType::Market}) == 0 && lastRejectReason(exchange) == RejectReason::InvalidTimeInForce,
        "market Day must be rejected");
    require(exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100,
        .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market}) == 0 &&
        lastRejectReason(exchange) == RejectReason::InvalidPrice, "market orders must not carry a limit price");
    require(exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100,
        .type = static_cast<OrderType>(99)}) == 0 && lastRejectReason(exchange) == RejectReason::InvalidOrderType,
        "invalid order type must be rejected");
    require(exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100,
        .tif = static_cast<TimeInForce>(99)}) == 0 && lastRejectReason(exchange) == RejectReason::InvalidTimeInForce,
        "invalid TIF must be rejected");
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 100});
    const auto market = exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 3,
        .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market});
    const auto* canceled = std::get_if<OrderCanceled>(&exchange.events().back());
    require(canceled && canceled->orderId == market && canceled->reason == CancelReason::SelfMatchPrevention &&
        exchange.trades().empty() && exchange.bestAsk("XYZ")->quantity == 2,
        "market self-match prevention must preserve resting liquidity and cancel incoming quantity");
    for (const auto& event : exchange.events()) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->orderId == market) {
            require(accepted->type == OrderType::Market && !accepted->price &&
                accepted->tif == TimeInForce::ImmediateOrCancel, "acceptance must preserve native type, absent price and TIF");
        }
    }
    Exchange fba({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}});
    require(fba.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1,
        .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market}) == 0 &&
        lastRejectReason(fba) == RejectReason::UnsupportedOrderType, "FBA must explicitly reject market orders");
}

void cda_keeps_client_refs_distinct_from_exchange_order_ids()
{
    using namespace lobex;
    Exchange exchange({.symbols = {"XYZ"}});
    const auto orderId = exchange.submit({.agentId = 7, .userRef = 41, .symbol = "XYZ",
        .side = Side::Buy, .quantity = 3, .price = 100});
    require(orderId != 0 && orderId != 41, "exchange order ids are independent of client references");

    require(exchange.submit({.agentId = 7, .userRef = 41, .symbol = "XYZ",
        .side = Side::Buy, .quantity = 1, .price = 99}) == 0 &&
        lastRejectReason(exchange) == RejectReason::DuplicateUserRef,
        "a client reference cannot be rebound to a second exchange order");
    require(exchange.replace({.agentId = 7, .originalUserRef = 41, .replacementUserRef = 41,
        .quantity = 2, .price = 101}) == 0 && exchange.book("XYZ").getOrder(orderId),
        "a duplicate replacement reference is rejected before the original order is removed");

    exchange.cancel({.agentId = 7, .userRef = 41});
    require(exchange.book("XYZ").orderIds().empty(), "the original client reference resolves cancellation internally");
}

void routing_and_intermarket_sweep_eligibility_are_independent()
{
    using namespace lobex;
    static_assert(sizeof(RoutingInstruction) == sizeof(std::uint8_t));
    static_assert(sizeof(IntermarketSweepEligibility) == sizeof(std::uint8_t));

    const NewOrderRequest defaults;
    require(defaults.routing == RoutingInstruction::DoNotRoute &&
            defaults.intermarketSweepEligibility == IntermarketSweepEligibility::NotEligible,
        "routing and ISO eligibility must have independent defaults");

    Exchange exchange({.symbols = {"XYZ"}});
    const auto orderId = exchange.submit({
        .agentId = 7,
        .userRef = 51,
        .symbol = "XYZ",
        .side = Side::Buy,
        .quantity = 3,
        .price = 100,
        .routing = RoutingInstruction::DoNotRoute,
        .intermarketSweepEligibility = IntermarketSweepEligibility::Eligible,
    });
    const auto bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    require(orderId != 0 && bestBid &&
            bestBid->intermarketSweepEligibility == IntermarketSweepEligibility::Eligible,
        "an ISO-eligible order must remain non-routable and retain its independent eligibility");

    const auto replacementId = exchange.replace({
        .agentId = 7,
        .originalUserRef = 51,
        .replacementUserRef = 52,
        .quantity = 2,
        .price = 101,
    });
    const auto replacement = exchange.book("XYZ").bestOrder(Side::Buy);
    require(replacementId != 0 && replacement &&
            replacement->intermarketSweepEligibility == IntermarketSweepEligibility::Eligible,
        "replacement must preserve the original order's ISO eligibility");
}

int main()
{
    routing_and_intermarket_sweep_eligibility_are_independent();
    cda_keeps_client_refs_distinct_from_exchange_order_ids();
    cda_book_entry_does_not_create_a_private_resting_event();
    native_market_orders_sweep_live_liquidity();
    native_order_validation_and_self_match();
    cda_operations_share_explicit_time_and_preserve_fifo();
    cda_rejects_changes_by_non_owner();
    cda_matches_immediately_at_resting_price();
    cda_sweeps_multiple_price_levels_fifo();
    cda_rejects_unknown_symbols_and_supports_cancel();
    cda_replaces_resting_order_with_new_priority();
    cda_replace_can_cross_and_execute();
    cda_rejects_invalid_order_inputs();
    cda_ioc_executes_partial_and_cancels_remainder();
    cda_self_match_prevention_cancels_incoming();
    cda_close_cancels_resting_orders_and_rejects_new_orders();
    cda_rejects_orders_before_configured_open();
    cda_halt_blocks_new_orders_but_allows_cancel();
    cda_auto_close_cancels_resting_orders();
    cda_seeded_order_flow_keeps_book_uncrossed();

    std::cout << "lobex CDA matching engine tests passed\n";
    return 0;
}
