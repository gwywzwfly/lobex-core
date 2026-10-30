#include "lobex/agents/base_agent.hpp"
#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/agents/exchange/market_data_publisher.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/constant_oracle.hpp"

#include <cstdlib>
#include <iostream>
#include <random>
#include <array>
#include <algorithm>
#include <limits>
#include <string>

namespace {

using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

class MessageProbe final : public BaseAgent {
public:
    explicit MessageProbe(AgentId id)
        : BaseAgent(id, "message-probe", "MessageProbe")
    {
    }

    void wake(Timestamp) override {}

    void emit(AgentId recipient, MessagePayload payload)
    {
        sendMessage(recipient, std::move(payload), "probe_message");
    }
};

Quantity totalExecuted(const Exchange& exchange)
{
    Quantity total = 0;
    for (const auto& trade : exchange.trades()) {
        total += trade.quantity;
    }
    return total;
}

std::vector<Price> referencePrices(const LimitOrderBook& book)
{
    std::vector<Price> result;
    for (const auto side : {Side::Buy, Side::Sell}) {
        for (const auto& level : book.depth(side, std::numeric_limits<std::size_t>::max())) {
            result.push_back(level.price);
        }
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

Quantity referenceQuantityAtOrBetter(const LimitOrderBook& book, Side side, Price price)
{
    Quantity result{};
    for (const auto& level : book.depth(side, std::numeric_limits<std::size_t>::max())) {
        if ((side == Side::Buy && level.price >= price) ||
            (side == Side::Sell && level.price <= price)) {
            result += level.quantity;
        }
    }
    return result;
}

void requireNotCrossed(const Exchange& exchange, const Symbol& symbol, const std::string& message)
{
    const auto bid = exchange.book(symbol).bestOrder(Side::Buy);
    const auto ask = exchange.book(symbol).bestOrder(Side::Sell);
    require(!bid || !ask || *bid->price < *ask->price, message);
}

void fba_reassigns_self_conflicts_before_executing()
{
    for (Quantity size : {1U, 5U}) {
        Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});
        for (AgentId owner : {1U, 2U, 3U}) exchange.submit({.agentId = owner, .symbol = "XYZ",
            .side = Side::Buy, .quantity = size, .price = 100});
        for (AgentId owner : {2U, 1U, 3U}) exchange.submit({.agentId = owner, .symbol = "XYZ",
            .side = Side::Sell, .quantity = size, .price = 100});
        exchange.advanceTo(10);
        require(totalExecuted(exchange) == 3 * size && exchange.book("XYZ").orderIds().empty(),
            "reassigning previous pairs must recover all feasible non-self quantity");
        for (const auto& event : exchange.events()) {
            if (const auto* execution = std::get_if<OrderExecuted>(&event)) {
                require(execution->agentId != execution->contraAgentId,
                    "reassignment must never create self-executions");
            }
        }
    }
}

void fba_self_prevention_maximizes_volume_within_side_allocations()
{
    std::mt19937_64 rng(8123);
    for (unsigned trial = 0; trial < 1000; ++trial) {
        Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});
        std::array<Quantity, 6> ownerTotals{};
        Quantity total = 0;
        const auto owners = 1 + trial % ownerTotals.size();
        for (auto side : {Side::Buy, Side::Sell}) {
            for (unsigned index = 0; index < 20; ++index) {
                const auto owner = rng() % owners;
                const Quantity quantity = 1 + index % 5;
                ownerTotals[owner] += quantity;
                if (side == Side::Buy) total += quantity;
                exchange.submit({.agentId = owner + 1, .symbol = "XYZ", .side = side,
                    .quantity = quantity, .price = 100});
            }
        }

        const auto expected = std::min(total, 2 * total - *std::max_element(ownerTotals.begin(), ownerTotals.end()));
        exchange.advanceTo(10);
        require(totalExecuted(exchange) == expected, "self prevention must achieve feasible allocated volume");
        for (const auto& event : exchange.events()) {
            if (const auto* execution = std::get_if<OrderExecuted>(&event)) {
                require(execution->agentId != execution->contraAgentId, "random allocations must never self-match");
            }
        }
    }
}

void cumulative_clearing_matches_exhaustive_prices()
{
    std::mt19937_64 rng(20260904);
    for (unsigned trial = 0; trial < 1000; ++trial) {
        Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"},
            .batchInterval = 10, .selfMatchPrevention = false});
        LimitOrderBook reference;
        for (unsigned index = 0; index < 80; ++index) {
            const auto side = rng() % 2 ? Side::Buy : Side::Sell;
            const auto price = 1 + rng() % 100;
            const auto quantity = 1 + rng() % 15;
            const auto id = exchange.submit({.agentId = index + 1, .symbol = "XYZ",
                .side = side, .quantity = quantity, .price = price});
            reference.addOrder({.id = id, .side = side, .price = price, .quantity = quantity});
        }
        Quantity volume = 0;
        for (const auto price : referencePrices(reference)) {
            volume = std::max(volume, std::min(referenceQuantityAtOrBetter(reference, Side::Buy, price),
                                              referenceQuantityAtOrBetter(reference, Side::Sell, price)));
        }
        std::optional<Price> price;
        if (volume != 0) {
            Quantity demand = 0, supply = 0;
            Price marginalBid = 0, marginalAsk = 0;
            for (const auto& level : reference.depth(Side::Buy, 100)) {
                demand += level.quantity;
                if (demand >= volume) { marginalBid = level.price; break; }
            }
            for (const auto& level : reference.depth(Side::Sell, 100)) {
                supply += level.quantity;
                if (supply >= volume) { marginalAsk = level.price; break; }
            }
            price = supply > volume && demand == volume ? marginalAsk :
                demand > volume && supply == volume ? marginalBid :
                marginalAsk + (marginalBid - marginalAsk) / 2;
        }
        exchange.advanceTo(10);
        require(totalExecuted(exchange) == volume, "cumulative search must preserve exhaustive maximum volume");
        for (const auto& trade : exchange.trades()) {
            require(price && trade.price == *price, "cumulative search must preserve the clearing-price rule");
        }
    }
}

void fba_waits_until_batch_boundary()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});

    exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 90});
    require(exchange.trades().empty(), "FBA should not trade before the batch clears");

    exchange.advanceTo(9);
    require(exchange.trades().empty(), "FBA should still wait before the configured boundary");

    exchange.advanceTo(10);
    require(exchange.trades().size() == 1, "FBA should trade at the batch boundary");
    require(exchange.trades().front().quantity == 5, "FBA should execute feasible batch quantity");
    unsigned executionReports{};
    for (const auto& event : exchange.events()) {
        if (const auto* execution = std::get_if<OrderExecuted>(&event)) {
            require(execution->tradeId == exchange.trades().front().tradeId,
                "both FBA execution reports must identify the core trade");
            ++executionReports;
        }
    }
    require(executionReports == 2, "an FBA trade must create one execution report per counterparty");
}

void fba_first_batch_is_anchored_to_market_open()
{
    Exchange exchange({
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 10,
        .marketOpen = 20,
        .marketClose = 50,
    });

    require(exchange.sessionState() == ExchangeSessionState::PreOpen,
        "an FBA constructed before marketOpen starts pre-open");
    require(exchange.nextBatchTime() == 30,
        "the first FBA boundary is marketOpen plus one full interval");

    exchange.advanceTo(20);
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 90});
    exchange.advanceTo(29);
    require(exchange.trades().empty(), "the opening batch receives a full submission interval");
    exchange.advanceTo(30);
    require(exchange.trades().size() == 1 && exchange.trades().front().timestamp == 30,
        "the opening batch clears at marketOpen plus batchInterval");
}

void fba_halt_pauses_and_resume_restarts_batch_clock()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 90});

    exchange.advanceTo(5);
    exchange.halt();
    exchange.advanceTo(25);
    require(exchange.trades().empty(), "an FBA does not clear due batches while halted");

    exchange.resume();
    require(exchange.nextBatchTime() == 35, "resuming starts a fresh full batch interval");
    exchange.advanceTo(34);
    require(exchange.trades().empty(), "retained halt orders wait for the post-resume boundary");
    exchange.advanceTo(35);
    require(exchange.trades().size() == 1 && exchange.trades().front().timestamp == 35,
        "retained halt orders participate in the first post-resume batch");
}

MarketSimulationConfig attachedFbaConfig(Timestamp stopTime)
{
    MarketSimulationConfig config;
    config.kernel.stopTime = stopTime;
    config.markets.push_back({
        .id = "FBA",
        .exchangeId = 100,
        .exchange = {
            .engine = EngineType::FrequentBatchAuction,
            .symbols = {"XYZ"},
            .batchInterval = 10,
            .marketOpen = 0,
            .marketClose = stopTime,
            .selfMatchPrevention = false,
        },
    });
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    return config;
}

void attached_fba_assigns_boundary_orders_to_next_batch()
{
    MarketOrchestrator simulation(attachedFbaConfig(20));
    simulation.schedule(10, [&] {
        auto& exchange = simulation.exchange("FBA");
        exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
        exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 90});
    });

    simulation.runUntil(10);
    require(simulation.exchange("FBA").trades().empty(),
        "orders received exactly at a cutoff do not enter the closing batch");
    simulation.runUntil(20);
    const auto& trades = simulation.exchange("FBA").trades();
    require(trades.size() == 1 && trades.front().timestamp == 20,
        "cutoff-time orders execute in the following batch");
}

void attached_fba_cutoff_does_not_wait_for_message_processing()
{
    auto config = attachedFbaConfig(20);
    config.markets.front().exchange.computationDelay = 100;
    MarketOrchestrator simulation(config);
    auto sender = std::make_unique<MessageProbe>(1);
    auto* senderPtr = sender.get();
    simulation.addAgent(std::move(sender));
    simulation.runUntil(0);
    simulation.schedule(1, [&] {
        auto& exchange = simulation.exchange("FBA");
        exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
        exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 90});
        senderPtr->emit(exchange.id(), MarketDataMessage{});
    });
    simulation.runUntil(10);
    require(simulation.agentAvailableTime(simulation.exchange("FBA").id()) > 10 &&
            simulation.exchange("FBA").trades().size() == 1 &&
            simulation.exchange("FBA").trades().front().timestamp == 10,
        "an auction boundary must not wait behind the exchange processing clock");
}

void attached_fba_invalidates_halted_timer_and_reschedules_on_resume()
{
    MarketOrchestrator simulation(attachedFbaConfig(30));
    simulation.schedule(1, [&] {
        auto& exchange = simulation.exchange("FBA");
        exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
        exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 90});
    });
    simulation.schedule(5, [&] { simulation.exchange("FBA").halt(); });
    simulation.schedule(15, [&] { simulation.exchange("FBA").resume(); });

    simulation.runUntil(24);
    require(simulation.exchange("FBA").trades().empty(),
        "a stale pre-halt clearing timer cannot clear after the halt");
    simulation.runUntil(25);
    const auto& trades = simulation.exchange("FBA").trades();
    require(trades.size() == 1 && trades.front().timestamp == 25,
        "an attached FBA resumes after one complete new interval");
}

void fba_chooses_volume_maximizing_uniform_price()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});

    exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 95});
    exchange.submit({.agentId = 3, .userRef = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 90});
    exchange.submit({.agentId = 4, .userRef = 4, .symbol = "XYZ", .side = Side::Sell, .quantity = 20, .price = 96});
    exchange.advanceTo(10);

    require(!exchange.trades().empty(), "FBA should produce trades for overlapping demand and supply");
    Quantity executed = 0;
    for (const auto& trade : exchange.trades()) {
        require(trade.price == 96, "FBA should clear at the rationed marginal ask price");
        executed += trade.quantity;
    }
    require(executed == 10, "FBA should execute maximum feasible quantity at the clearing price");
}

void fba_clears_multiple_fifo_levels_at_one_price()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});

    exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 8, .price = 105});
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 102});
    exchange.submit({.agentId = 3, .userRef = 3, .symbol = "XYZ", .side = Side::Buy, .quantity = 7, .price = 100});
    exchange.submit({.agentId = 4, .userRef = 4, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 96});
    exchange.submit({.agentId = 5, .userRef = 5, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 99});
    exchange.submit({.agentId = 6, .userRef = 6, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 103});

    exchange.advanceTo(10);

    require(exchange.trades().size() == 4, "FBA should split the batch across FIFO price-level queues");
    require(totalExecuted(exchange) == 14, "FBA should execute the maximum batch volume");
    for (const auto& trade : exchange.trades()) {
        require(trade.price == 100, "all FBA executions should use the rationed marginal bid price");
    }

    const auto bestBid = exchange.book("XYZ").bestOrder(Side::Buy);
    const auto bestAsk = exchange.book("XYZ").bestOrder(Side::Sell);
    require(bestBid && *bestBid->price == 100 && bestBid->quantity == 6, "FBA should preserve unmatched bid remainder");
    require(bestAsk && *bestAsk->price == 103 && bestAsk->quantity == 10, "FBA should preserve non-marketable ask remainder");
}

void fba_can_cancel_pending_orders()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});

    const auto bid = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 90});
    exchange.cancel({.agentId = 1, .userRef = 1});
    exchange.advanceTo(10);

    require(exchange.trades().empty(), "cancelled pending FBA order should not trade");
}

void fba_can_replace_pending_orders()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});

    const auto oldBid = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    const auto replacement = exchange.replace({.agentId = 1, .originalUserRef = 1,
        .replacementUserRef = 2, .quantity = 6, .price = 105});
    exchange.submit({.agentId = 2, .userRef = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 6, .price = 101});

    exchange.advanceTo(10);

    require(oldBid != 0 && replacement != 0 && replacement != oldBid, "FBA pending replace should assign a new order id");
    require(exchange.trades().size() == 1, "replacement pending FBA order should participate in the batch");
    require(exchange.trades().front().quantity == 6, "FBA should trade the replacement quantity, not the old quantity");
    require(exchange.trades().front().price == 103, "FBA should still apply midpoint interval pricing after replace");
}

void fba_uses_midpoint_of_clearing_interval()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 105});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 100});
    exchange.advanceTo(10);

    require(exchange.trades().size() == 1, "crossed FBA orders should trade");
    require(exchange.trades().front().price == 102, "half-tick interval midpoint should round to the lower integer tick");
}

void fba_allocates_marginal_cohort_pro_rata()
{
    Exchange exchange({
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 10,
        .selfMatchPrevention = false,
    });
    const auto large = exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 6, .price = 100});
    const auto small = exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 90});
    exchange.advanceTo(10);

    Quantity largeFill = 0;
    Quantity smallFill = 0;
    for (const auto& trade : exchange.trades()) {
        if (trade.buyOrderId == large) largeFill += trade.quantity;
        if (trade.buyOrderId == small) smallFill += trade.quantity;
    }
    require(largeFill == 3 && smallFill == 1, "same-batch marginal orders should receive proportional fills");
}

void fba_prioritizes_older_batch_cohorts()
{
    Exchange exchange({
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 10,
        .selfMatchPrevention = false,
    });
    const auto oldBid = exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 3, .price = 100});
    exchange.advanceTo(10);
    const auto newBid = exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 3, .price = 100});
    exchange.submit({.agentId = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 90});
    exchange.advanceTo(20);

    Quantity oldFill = 0;
    Quantity newFill = 0;
    for (const auto& trade : exchange.trades()) {
        if (trade.buyOrderId == oldBid) oldFill += trade.quantity;
        if (trade.buyOrderId == newBid) newFill += trade.quantity;
    }
    require(oldFill == 3 && newFill == 0, "an earlier batch cohort should fill before the current cohort at one price");
}

void fba_reports_frozen_aggregate_curves()
{
    Exchange exchange({
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 10,
        .fbaComputationDelay = 4,
    });
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 3, .price = 105});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 3, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 95});
    exchange.advanceTo(10);

    require(exchange.batchAuctionReports().size() == 1, "FBA should create one aggregate batch report");
    const auto* report = &exchange.batchAuctionReports().front();
    require(report->timestamp == 10 && report->reportTimestamp == 14, "report should retain clear and release timestamps");
    require(report->demandCurve.size() == 2 && report->demandCurve[0].price == 105 && report->demandCurve[0].quantity == 3 &&
            report->demandCurve[1].price == 100 && report->demandCurve[1].quantity == 5,
        "report should freeze the cumulative demand curve");
    require(report->supplyCurve.size() == 1 && report->supplyCurve[0].price == 95 && report->supplyCurve[0].quantity == 4,
        "report should freeze the cumulative supply curve");
}

void standalone_fba_market_data_waits_for_report_release()
{
    Exchange exchange({
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 10,
        .fbaComputationDelay = 4,
    });
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.advanceTo(10);
    require(!exchange.marketDataPublisher().snapshot(exchange, "XYZ", 1, 1).hasBestBid,
        "standalone FBA data should remain sealed while its report is computed");
    exchange.advanceTo(14);
    const auto released = exchange.marketDataPublisher().snapshot(exchange, "XYZ", 2, 1);
    require(released.hasBestBid && released.bestBidPrice == 100 && released.bestBidQuantity == 2 && released.timestamp == 14,
        "standalone FBA data should publish its frozen state at report release");
}

void fba_run_until_idle_explicitly_advances_standalone_batch()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 5});

    exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 90});
    exchange.submit({.agentId = 3, .userRef = 3, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 101});
    exchange.submit({.agentId = 4, .userRef = 4, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 91});
    exchange.submit({.agentId = 5, .userRef = 5, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 102});
    exchange.submit({.agentId = 6, .userRef = 6, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 92});

    require(exchange.now() == 0 && exchange.trades().empty(), "submissions must not advance the batch clock");
    exchange.runUntilIdle();
    require(exchange.now() == 5, "standalone runUntilIdle explicitly advances to the next batch");
    for (const auto& trade : exchange.trades()) {
        require(trade.timestamp == 5, "standalone trades use the batch processing time");
    }

    require(!exchange.trades().empty(), "runUntilIdle should clear batches already due at the current time");
    requireNotCrossed(exchange, "XYZ", "overdue FBA batch clearing should leave an uncrossed book");
}

void fba_supports_seeded_random_batch_intervals()
{
    ExchangeConfig config{
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 10,
        .batchIntervalMode = BatchIntervalMode::UniformRandom,
        .minBatchInterval = 3,
        .maxBatchInterval = 7,
        .batchIntervalSeed = 42,
    };
    Exchange first(config);
    Exchange second(config);

    first.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    first.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 90});
    second.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    second.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 10, .price = 90});

    Timestamp firstClear = 0;
    Timestamp secondClear = 0;
    for (Timestamp timestamp = 1; timestamp <= 20; ++timestamp) {
        first.advanceTo(timestamp);
        second.advanceTo(timestamp);
        if (firstClear == 0 && !first.trades().empty()) {
            firstClear = timestamp;
        }
        if (secondClear == 0 && !second.trades().empty()) {
            secondClear = timestamp;
        }
    }

    require(firstClear >= 3 && firstClear <= 7, "first random FBA batch should respect configured interval bounds");
    require(firstClear == secondClear, "same random batch seed should reproduce the same first clear time");
    require(first.trades().size() == 1 && second.trades().size() == 1, "seeded random FBA batches should clear crossed orders");
}

void fba_seeded_order_flow_clears_repeated_batches()
{
    Exchange exchange({
        .engine = EngineType::FrequentBatchAuction,
        .symbols = {"XYZ"},
        .batchInterval = 25,
        .selfMatchPrevention = false,
    });
    std::mt19937_64 rng(11);
    std::uniform_int_distribution<int> sideDist(0, 1);
    std::uniform_int_distribution<Price> priceDist(95, 105);
    std::uniform_int_distribution<Quantity> quantityDist(1, 15);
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
        if ((i + 1) % 50 == 0) {
            exchange.runUntilIdle();
            requireNotCrossed(exchange, "XYZ", "FBA should leave the book uncrossed after each batch");
        }
    }
    exchange.runUntilIdle();
    requireNotCrossed(exchange, "XYZ", "FBA should leave the book uncrossed after the final batch");

    require(exchange.trades().size() > 25, "seeded FBA flow should generate substantial trade activity");
    require(totalExecuted(exchange) > 250, "seeded FBA flow should execute substantial volume");
}

void fba_rejects_changes_by_non_owner()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 100});
    const auto order = exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 10, .price = 100});
    exchange.cancel({.agentId = 2, .userRef = 1});
    require(std::holds_alternative<OrderRejected>(exchange.events().back()), "non-owner pending cancel must be rejected");
    require(exchange.replace({.agentId = 2, .originalUserRef = 1, .replacementUserRef = 2,
        .quantity = 2, .price = 101}) == 0,
        "non-owner pending replacement must be rejected");
    exchange.runUntilIdle();
    const auto resting = exchange.book("XYZ").getOrder(order);
    require(resting && resting->quantity == 10 && resting->price == 100, "pending order must survive unauthorized changes");
    exchange.cancel({.agentId = 2, .userRef = 1});
    require(exchange.replace({.agentId = 2, .originalUserRef = 1, .replacementUserRef = 3,
        .quantity = 2, .price = 101}) == 0,
        "non-owner resting replacement must be rejected");
    require(exchange.book("XYZ").getOrder(order)->quantity == 10, "resting order must survive unauthorized changes");
    exchange.cancel({.agentId = 1, .userRef = 1});
    require(exchange.book("XYZ").orderIds().empty(), "owner can still cancel the order");
}

void fba_close_cancels_pending_without_a_future_auction()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 90});
    exchange.advanceTo(4);
    exchange.close();
    exchange.runUntilIdle();
    require(exchange.now() == 4 && exchange.trades().empty(), "closing must not execute a future batch");
    unsigned canceled = 0;
    for (const auto& event : exchange.events()) {
        if (const auto* cancellation = std::get_if<OrderCanceled>(&event)) {
            require(cancellation->timestamp == 4 && cancellation->reason == CancelReason::Closed,
                "pending FBA orders receive close-time cancellations");
            ++canceled;
        }
    }
    require(canceled == 2, "closing cancels all pending orders");
}

void fba_late_clear_uses_actual_processing_time_consistently()
{
    Exchange exchange({.engine = EngineType::FrequentBatchAuction, .symbols = {"XYZ"}, .batchInterval = 10});
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 90});
    const auto before = exchange.events().size();
    const auto reportsBefore = exchange.batchAuctionReports().size();
    exchange.advanceTo(25);
    require(exchange.trades().size() == 1 && exchange.now() == 25, "late explicit advance clears due batches");
    for (auto i = before; i < exchange.events().size(); ++i) {
        require(std::visit([](const auto& value) { return value.timestamp == 25; }, exchange.events()[i]),
            "resting events and fills share their actual processing timestamp");
    }
    require(exchange.batchAuctionReports().size() > reportsBefore,
        "late batch processing creates batch reports");
    for (auto i = reportsBefore; i < exchange.batchAuctionReports().size(); ++i) {
        require(exchange.batchAuctionReports()[i].timestamp == 25,
            "batch reports use the actual processing timestamp");
    }
}

}

int main()
{
    fba_reassigns_self_conflicts_before_executing();
    fba_self_prevention_maximizes_volume_within_side_allocations();
    attached_fba_cutoff_does_not_wait_for_message_processing();
    cumulative_clearing_matches_exhaustive_prices();
    attached_fba_invalidates_halted_timer_and_reschedules_on_resume();
    attached_fba_assigns_boundary_orders_to_next_batch();
    fba_close_cancels_pending_without_a_future_auction();
    fba_halt_pauses_and_resume_restarts_batch_clock();
    fba_first_batch_is_anchored_to_market_open();
    fba_late_clear_uses_actual_processing_time_consistently();
    fba_rejects_changes_by_non_owner();
    fba_waits_until_batch_boundary();
    fba_chooses_volume_maximizing_uniform_price();
    fba_clears_multiple_fifo_levels_at_one_price();
    fba_can_cancel_pending_orders();
    fba_can_replace_pending_orders();
    fba_uses_midpoint_of_clearing_interval();
    fba_allocates_marginal_cohort_pro_rata();
    fba_prioritizes_older_batch_cohorts();
    fba_reports_frozen_aggregate_curves();
    standalone_fba_market_data_waits_for_report_release();
    fba_run_until_idle_explicitly_advances_standalone_batch();
    fba_supports_seeded_random_batch_intervals();
    fba_seeded_order_flow_clears_repeated_batches();

    std::cout << "lobex FBA matching engine tests passed\n";
    return 0;
}
