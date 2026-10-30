#include "lobex/kernel/simulation_recorder.hpp"

#include "lobex/kernel/event_fields.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <ostream>
#include <string_view>
#include <type_traits>
#include <tuple>

namespace lobex {
namespace {

void writeOrderMetadata(std::ostream& output, const OrderEvent* event)
{
    const auto* accepted = event ? std::get_if<OrderAccepted>(event) : nullptr;
    if (accepted) {
        output << ',' << (accepted->type == OrderType::Market ? "market" : "limit") << ','
            << (accepted->tif == TimeInForce::ImmediateOrCancel ? "ioc" : "day");
    } else {
        output << ",,";
    }
}

void writeEventOrderFields(std::ostream& output, const OrderEvent& event)
{
    if (const auto* accepted = std::get_if<OrderAccepted>(&event)) {
        if (accepted->price) output << *accepted->price;
    } else {
        output << eventPrice(event);
    }
    writeOrderMetadata(output, &event);
    output << '\n';
}

void writeCsvText(std::ostream& output, std::string_view value)
{
    output << '"';
    for (const auto character : value) {
        if (character == '"') output << '"';
        output << character;
    }
    output << '"';
}

void writeCurve(std::ostream& output, const std::vector<AuctionCurvePoint>& curve)
{
    output << '"';
    for (std::size_t index = 0; index < curve.size(); ++index) {
        if (index != 0) output << '|';
        output << curve[index].price << ':' << curve[index].quantity;
    }
    output << '"';
}

void writeBatchAuction(
    std::ostream& output,
    Timestamp recordedTimestamp,
    const MarketId& marketId,
    const BatchAuctionReport& report)
{
    output << recordedTimestamp << ',' << marketId << ',' << report.timestamp << ','
        << report.reportTimestamp << ',' << report.symbol << ',' << (report.clearingPrice ? 1 : 0) << ',';
    if (report.clearingPrice) output << *report.clearingPrice;
    output << ',' << report.executedQuantity << ',' << (report.hasLastTrade ? 1 : 0) << ',';
    if (report.hasLastTrade) output << report.lastTradePrice;
    output << ',';
    writeCurve(output, report.demandCurve); output << ',';
    writeCurve(output, report.supplyCurve); output << ',';
    writeCurve(output, report.restingBids); output << ',';
    writeCurve(output, report.restingAsks); output << '\n';
}

std::string joinedMarkets(const std::vector<MarketId>& markets)
{
    std::string result;
    for (const auto& market : markets) {
        if (!result.empty()) result += '|';
        result += market;
    }
    return result;
}

void writeMarketValues(std::ostream& output, const TraderStateRecord* state, bool includeValue)
{
    if (state && state->marketMark) output << state->marketMark->price;
    output << ',';
    const bool available = state && (state->marketMark || state->pnl.inventory == 0);
    if (includeValue) {
        if (available) output << state->pnl.markedValue;
        output << ',';
    }
    if (available) output << state->pnl.markedPnl;
}

void writeFundamentalFields(std::ostream& output, const TraderStateRecord* state)
{
    const bool available = state && state->fundamentalMark && state->fundamentalPnl;
    output << ',' << (available ? 1 : 0) << ',';
    if (available) output << state->fundamentalMark->timestamp << ',' << state->fundamentalMark->value << ','
        << state->fundamentalPnl->markedValue << ',' << state->fundamentalPnl->markedPnl;
    else output << ",,,";
}

}

void SimulationRecorder::initialize(const RecordingConfig& config)
{
    config_ = config;
    if (!config_.enabled) return;
    std::filesystem::create_directories(config_.outputDirectory);
    if (config_.writeEvents) {
        events_.open(config_.outputDirectory / "events.csv");
        events_ << "recorded_timestamp,market_id,event_timestamp,event_type,agent_id,order_id,"
                   "symbol,side,quantity,price,order_type,tif\n";
    }
    if (config_.writeTrades) {
        trades_.open(config_.outputDirectory / "trades.csv");
        trades_ << "recorded_timestamp,market_id,trade_timestamp,trade_id,symbol,buy_order_id,"
                   "sell_order_id,quantity,price,has_fundamental_value,fundamental_value\n";
    }
    if (config_.writeBatchAuctions) {
        batchAuctions_.open(config_.outputDirectory / "batch_auctions.csv");
        batchAuctions_ << "recorded_timestamp,market_id,auction_timestamp,report_timestamp,symbol,"
                          "has_clearing_price,clearing_price,executed_quantity,has_last_trade,last_trade_price,"
                          "demand_curve,supply_curve,resting_bids,resting_asks\n";
    }
    if (config_.writeBookMutations) {
        bookMutations_.open(config_.outputDirectory / "book_mutations.csv");
        bookMutations_ << "recorded_timestamp,market_id,exchange_timestamp,channel,feed_sequence,"
                          "source_mutation_sequence,symbol,mutation_type,order_id,contra_order_id,new_order_id,"
                          "execution_id,owner_agent_id,side,price,quantity,remaining_quantity,"
                          "received_at,priority_sequence,trade_primary\n";
    }
    if (config_.writeBookSnapshots) {
        bookSnapshots_.open(config_.outputDirectory / "lob_snapshots.csv");
        bookSnapshots_ << "timestamp,market_id,symbol,side,level,price,quantity\n";
    }
    if (config_.writeAgentStates) {
        agentStates_.open(config_.outputDirectory / "agent_states.csv");
        agentStates_ << "timestamp,agent_id,name,type,symbol,portfolio_tracked,cash,holdings,open_orders,"
                        "market_mark_price,market_marked_value,market_marked_pnl,execution_surplus,"
                        "private_inventory_value,fundamental_economic_surplus,has_market_mark,market_mark_observed_timestamp,record_type,pending_orders,"
                        "market_mark_venue,has_fundamental_mark,fundamental_mark_timestamp,fundamental_mark_price,fundamental_marked_value,fundamental_marked_pnl\n";
    }
    if (config_.writeMessageTrace) {
        messageTrace_.open(config_.outputDirectory / "message_trace.csv");
        messageTrace_ << "record_type,scheduled_timestamp,delivery_timestamp,sequence,source,destination,label,queue_depth\n";
    }
    if (config_.writeDiagnostics) {
        diagnostics_.open(config_.outputDirectory / "diagnostics.csv");
        diagnostics_ << "timestamp,scheduled_callbacks,scheduled_messages,dispatched_callbacks,delivered_messages,"
                        "requeued_messages,max_queue_depth,current_queue_depth,monitor_samples\n";
    }
    if (config_.writeFundamentals) {
        fundamentals_.open(config_.outputDirectory / "fundamentals.csv");
        fundamentals_ << "timestamp,market_id,symbol,has_fundamental_value,fundamental_value\n";
    }
    if (config_.writeTerminalAgentMetrics) {
        agentMetrics_.open(config_.outputDirectory / "agent_metrics.csv");
        agentMetrics_ << "agent_id,name,type,market,symbol,trading_markets,subscribed_markets,portfolio_tracked,"
                         "starting_cash,terminal_cash,cash_change,inventory,has_market_mark,market_mark_price,"
                         "market_marked_pnl,execution_surplus,private_inventory_value,fundamental_economic_surplus,open_orders,market_mark_observed_timestamp,"
                         "market_mark_venue,has_fundamental_mark,fundamental_mark_timestamp,fundamental_mark_price,fundamental_marked_value,fundamental_marked_pnl\n";
    }
    if (config_.writeTerminalProfitGroups) {
        profitGroups_.open(config_.outputDirectory / "profit_groups.csv");
        profitGroups_ << "type,home_market,symbol,agent_count,cash_change,inventory,market_marked_pnl,"
                         "mean_market_marked_pnl,fundamental_marked_pnl,mean_fundamental_marked_pnl\n";
        profitGroups_.precision(17);
    }
    if (config_.writePrivateValues) {
        privateValues_.open(config_.outputDirectory / "private_values.csv");
        privateValues_ << "agent_id,type,market,trading_markets,enabled,schedule_radius,variance,lot_size,"
                          "minimum_position,maximum_position,value_index,transition_from_position,"
                          "marginal_private_value\n";
    }
    if (config_.writeAgentLogs) {
        std::filesystem::create_directories(config_.outputDirectory / "agent_logs");
    }
    if (config_.writeValuations) {
        valuations_.open(config_.outputDirectory / "valuations.csv");
        valuations_ << "timestamp,agent_id,symbol,has_observation,observation,valuation,has_estimate,posterior_timestamp,"
                       "posterior_mean,posterior_variance,forecast_timestamp,forecast_mean,forecast_variance\n";
        valuations_.precision(17);
    }
    const auto requireOpen = [this](bool requested, const std::ofstream& output, const char* name) {
        if (requested && !output.is_open()) {
            throw std::runtime_error("lobex cannot open recording output " +
                (config_.outputDirectory / name).string());
        }
    };
    requireOpen(config_.writeEvents, events_, "events.csv");
    requireOpen(config_.writeTrades, trades_, "trades.csv");
    requireOpen(config_.writeBatchAuctions, batchAuctions_, "batch_auctions.csv");
    requireOpen(config_.writeBookMutations, bookMutations_, "book_mutations.csv");
    requireOpen(config_.writeBookSnapshots, bookSnapshots_, "lob_snapshots.csv");
    requireOpen(config_.writeAgentStates, agentStates_, "agent_states.csv");
    requireOpen(config_.writeMessageTrace, messageTrace_, "message_trace.csv");
    requireOpen(config_.writeDiagnostics, diagnostics_, "diagnostics.csv");
    requireOpen(config_.writeFundamentals, fundamentals_, "fundamentals.csv");
    requireOpen(config_.writeTerminalAgentMetrics, agentMetrics_, "agent_metrics.csv");
    requireOpen(config_.writeTerminalProfitGroups, profitGroups_, "profit_groups.csv");
    requireOpen(config_.writePrivateValues, privateValues_, "private_values.csv");
    requireOpen(config_.writeValuations, valuations_, "valuations.csv");
}

void SimulationRecorder::recordDiagnostics(Timestamp timestamp, const SimulationDiagnostics& data, std::size_t queuedEvents)
{
    if (!diagnostics_) return;
    diagnostics_ << timestamp << ',' << data.scheduledCallbacks << ',' << data.scheduledMessages
                 << ',' << data.dispatchedCallbacks << ',' << data.deliveredMessages << ','
                 << data.requeuedMessages << ',' << data.maxQueueDepth << ',' << queuedEvents
                 << ',' << data.monitorSamples << '\n';
}

void SimulationRecorder::recordTerminal()
{
    if (!config_.enabled || terminalWritten_) return;
    terminalWritten_ = true;
    writeProfitGroups();
    flush();
}

void SimulationRecorder::writeProfitGroups()
{
    if (!profitGroups_.is_open()) return;
    struct Totals {
        std::size_t agents{};
        Cash cashChange{}, marketPnl{}, fundamentalPnl{};
        Position inventory{};
        bool hasMarketPnl{true}, hasFundamentalPnl{true};
    };
    std::map<std::tuple<std::string, MarketId, Symbol>, Totals> groups;
    for (const auto& [_, state] : states_) {
        if (state.reason != "final") continue;
        const auto home = state.tradingMarkets.size() == 1 ? state.tradingMarkets.front() : MarketId{};
        auto& group = groups[{state.type, home, state.pnl.symbol}];
        ++group.agents;
        group.cashChange += state.pnl.realizedCashPnl;
        group.inventory += state.pnl.inventory;
        group.marketPnl += state.pnl.markedPnl;
        group.hasMarketPnl &= state.marketMark.has_value() || state.pnl.inventory == 0;
        group.hasFundamentalPnl &= state.fundamentalPnl.has_value();
        if (state.fundamentalPnl) group.fundamentalPnl += state.fundamentalPnl->markedPnl;
    }
    for (const auto& [key, group] : groups) {
        const auto& [type, home, symbol] = key;
        writeCsvText(profitGroups_, type); profitGroups_ << ',';
        writeCsvText(profitGroups_, home); profitGroups_ << ',';
        writeCsvText(profitGroups_, symbol);
        profitGroups_ << ',' << group.agents << ',' << group.cashChange << ',' << group.inventory << ',';
        if (group.hasMarketPnl) profitGroups_ << group.marketPnl;
        profitGroups_ << ',';
        if (group.hasMarketPnl) profitGroups_ << double(group.marketPnl) / group.agents;
        profitGroups_ << ',';
        if (group.hasFundamentalPnl) profitGroups_ << group.fundamentalPnl;
        profitGroups_ << ',';
        if (group.hasFundamentalPnl) profitGroups_ << double(group.fundamentalPnl) / group.agents;
        profitGroups_ << '\n';
    }
}

void SimulationRecorder::recordMessage(
    const std::string& recordType,
    Timestamp scheduledTimestamp,
    Timestamp deliveryTimestamp,
    Sequence sequence,
    std::optional<AgentId> source,
    std::optional<AgentId> destination,
    const std::string& label,
    std::size_t queueDepth)
{
    if (!messageTrace_) return;
    messageTrace_ << recordType << ',' << scheduledTimestamp << ',' << deliveryTimestamp << ','
                  << sequence << ',';
    if (source) messageTrace_ << *source;
    messageTrace_ << ',';
    if (destination) messageTrace_ << *destination;
    messageTrace_ << ',' << label << ',' << queueDepth << '\n';
}

void SimulationRecorder::record(const SimulationRecord& record)
{
    if (!config_.enabled) return;
    if (const auto* snapshot = std::get_if<BookSnapshotRecord>(&record.payload)) {
        if (!bookSnapshots_) return;
        if (snapshot->levels.empty()) {
            bookSnapshots_ << record.recordedTimestamp << ',' << record.marketId << ',' << snapshot->symbol << ','
                << sideName(snapshot->side) << ",0,0,0\n";
        }
        for (std::size_t index = 0; index < snapshot->levels.size(); ++index) {
            bookSnapshots_ << record.recordedTimestamp << ',' << record.marketId << ',' << snapshot->symbol << ','
                << sideName(snapshot->side) << ',' << index + 1 << ',' << snapshot->levels[index].price << ','
                << snapshot->levels[index].quantity << '\n';
        }
        return;
    }
    if (const auto* fundamental = std::get_if<FundamentalRecord>(&record.payload)) {
        if (!fundamentals_) return;
        const auto previous = lastFundamentalTimestamps_.find(fundamental->symbol);
        if (previous != lastFundamentalTimestamps_.end() && (fundamental->timestamp <= previous->second ||
            fundamental->timestamp - previous->second < std::max<Timestamp>(1, config_.fundamentalFrequency))) return;
        fundamentals_ << fundamental->timestamp << ",," << fundamental->symbol << ",1," << fundamental->value << '\n';
        lastFundamentalTimestamps_.insert_or_assign(fundamental->symbol, fundamental->timestamp);
        return;
    }
    if (const auto* state = std::get_if<TraderStateRecord>(&record.payload)) {
        states_.insert_or_assign({state->agentId, state->pnl.symbol}, *state);
        const auto& pnl = state->pnl;
        if (agentStates_) {
            agentStates_ << record.recordedTimestamp << ',' << state->agentId << ',';
            writeCsvText(agentStates_, state->name);
            agentStates_ << ',';
            writeCsvText(agentStates_, state->type);
            agentStates_ << ',' << pnl.symbol << ",1," << pnl.cash << ',' << pnl.inventory << ',' << state->openOrders << ',';
            writeMarketValues(agentStates_, state, true);
            agentStates_ << ',' << pnl.executionSurplus << ',' << pnl.privateInventoryValue << ',';
            if (state->fundamentalPnl) agentStates_ << state->fundamentalPnl->economicSurplus;
            agentStates_ << ',' << (state->marketMark ? 1 : 0) << ',';
            if (state->marketMark) agentStates_ << state->marketMark->observedTimestamp;
            agentStates_ << ',' << state->reason << ',' << state->pendingOrders << ',';
            writeCsvText(agentStates_, state->marketMark ? state->marketMark->marketId : MarketId{});
            writeFundamentalFields(agentStates_, state);
            agentStates_ << '\n';
        }
        if (state->reason == "final" && agentMetrics_) {
            const auto markets = joinedMarkets(state->tradingMarkets);
            agentMetrics_ << state->agentId << ',';
            writeCsvText(agentMetrics_, state->name); agentMetrics_ << ',';
            writeCsvText(agentMetrics_, state->type); agentMetrics_ << ',';
            writeCsvText(agentMetrics_, markets); agentMetrics_ << ',';
            writeCsvText(agentMetrics_, pnl.symbol); agentMetrics_ << ',';
            writeCsvText(agentMetrics_, markets); agentMetrics_ << ',';
            writeCsvText(agentMetrics_, joinedMarkets(state->subscribedMarkets));
            agentMetrics_ << ",1," << pnl.startingCash << ',' << pnl.cash << ',' << pnl.realizedCashPnl << ','
                << pnl.inventory << ',' << (state->marketMark ? 1 : 0) << ',';
            writeMarketValues(agentMetrics_, state, false);
            agentMetrics_ << ',' << pnl.executionSurplus << ',' << pnl.privateInventoryValue << ',';
            if (state->fundamentalPnl) agentMetrics_ << state->fundamentalPnl->economicSurplus;
            agentMetrics_ << ',' << state->openOrders << ',';
            if (state->marketMark) agentMetrics_ << state->marketMark->observedTimestamp;
            agentMetrics_ << ',';
            writeCsvText(agentMetrics_, state->marketMark ? state->marketMark->marketId : MarketId{});
            writeFundamentalFields(agentMetrics_, state);
            agentMetrics_ << '\n';
        }
        return;
    }
    if (const auto* value = std::get_if<ValuationRecord>(&record.payload)) {
        if (!valuations_) return;
        valuations_ << record.recordedTimestamp << ',' << value->agentId << ',' << value->symbol << ','
            << (value->observation ? 1 : 0) << ',';
        if (value->observation) valuations_ << *value->observation;
        valuations_ << ',' << value->valuation << ',' << (value->hasEstimate ? 1 : 0) << ',';
        if (value->hasEstimate) valuations_ << value->posteriorTimestamp << ',' << value->posteriorMean << ','
            << value->posteriorVariance << ',' << value->forecastTimestamp << ',' << value->forecastMean << ',' << value->forecastVariance;
        else valuations_ << ",,,,,";
        valuations_ << '\n';
        return;
    }
    if (const auto* values = std::get_if<PrivateValuesRecord>(&record.payload)) {
        if (!privateValues_) return;
        const auto markets = joinedMarkets(values->tradingMarkets);
        for (std::size_t index = 0; index < values->values.size(); ++index) {
            privateValues_ << values->agentId << ',';
            writeCsvText(privateValues_, values->type); privateValues_ << ',';
            writeCsvText(privateValues_, markets); privateValues_ << ',';
            writeCsvText(privateValues_, markets);
            privateValues_ << ",1," << values->radius << ',' << values->variance << ',' << values->lotSize << ','
                << values->minimumPosition << ',' << values->maximumPosition << ',' << index << ','
                << static_cast<Position>(index) - values->radius << ',' << values->values[index] << '\n';
        }
        return;
    }
    if (const auto* event = std::get_if<OrderEvent>(&record.payload)) {
        if (!events_) return;
        const auto side = eventSide(*event);
        events_ << record.recordedTimestamp << ',' << record.marketId << ',' << eventTimestamp(*event) << ','
                << eventName(*event) << ',' << eventAgentId(*event) << ',' << eventOrderId(*event) << ','
                << eventSymbol(*event) << ',';
        if (side) events_ << sideName(*side);
        events_ << ',' << eventQuantity(*event) << ',';
        writeEventOrderFields(events_, *event);
        return;
    }
    if (const auto* tradeRecord = std::get_if<TradeRecord>(&record.payload)) {
        if (!trades_) return;
        const auto& trade = tradeRecord->trade;
        trades_ << record.recordedTimestamp << ',' << record.marketId << ',' << trade.timestamp << ','
                << trade.tradeId << ',' << trade.symbol << ',' << trade.buyOrderId << ','
                << trade.sellOrderId << ',' << trade.quantity << ',' << trade.price << ','
                << (tradeRecord->fundamentalValue ? 1 : 0) << ',';
        if (tradeRecord->fundamentalValue) trades_ << *tradeRecord->fundamentalValue;
        trades_ << '\n';
        return;
    }
    if (const auto* batch = std::get_if<BatchAuctionRecord>(&record.payload)) {
        if (batchAuctions_) writeBatchAuction(
            batchAuctions_, record.recordedTimestamp, record.marketId, batch->report);
        return;
    }
    if (const auto* trace = std::get_if<MessageTraceRecord>(&record.payload)) {
        recordMessage(trace->recordType, trace->scheduledTimestamp, trace->deliveryTimestamp,
            trace->messageSequence, trace->source, trace->destination, trace->label, trace->queueDepth);
        return;
    }
    const auto* mutation = std::get_if<BookMutationRecord>(&record.payload);
    if (mutation == nullptr || !bookMutations_) return;
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        const char* type = "unknown";
        OrderId orderId{};
        OrderId contraOrderId{};
        OrderId newOrderId{};
        std::uint64_t executionId{};
        AgentId ownerAgentId{};
        Side side{};
        Price price{};
        Quantity quantity{};
        Quantity remaining{};
        Timestamp receivedAt{};
        Sequence prioritySequence{};
        bool tradePrimary{};
        if constexpr (std::is_same_v<T, PublicOrderAdded>) {
            type = "add"; orderId = value.orderId; ownerAgentId = value.ownerAgentId;
            side = value.side; price = value.price;
            quantity = value.quantity; receivedAt = value.receivedAt;
            prioritySequence = value.prioritySequence;
        } else if constexpr (std::is_same_v<T, PublicOrderExecuted>) {
            type = "execute"; orderId = value.orderId; contraOrderId = value.contraOrderId;
            executionId = value.executionId; ownerAgentId = value.ownerAgentId; side = value.side;
            price = value.price; quantity = value.executedQuantity;
            remaining = value.remainingQuantity; tradePrimary = value.tradePrimary;
        } else if constexpr (std::is_same_v<T, PublicOrderCancelled>) {
            type = "cancel"; orderId = value.orderId; ownerAgentId = value.ownerAgentId;
            side = value.side; price = value.price;
            quantity = value.cancelledQuantity; remaining = value.remainingQuantity;
        } else if constexpr (std::is_same_v<T, PublicOrderDeleted>) {
            type = "delete"; orderId = value.orderId; ownerAgentId = value.ownerAgentId;
            side = value.side; price = value.price;
            quantity = value.removedQuantity;
        } else if constexpr (std::is_same_v<T, PublicOrderReplaced>) {
            type = "replace"; orderId = value.oldOrderId; newOrderId = value.newOrderId;
            side = value.side; price = value.price; quantity = value.quantity;
        } else if constexpr (std::is_same_v<T, PublicOrderRefreshed>) {
            type = "refresh"; orderId = value.orderId; side = value.side;
            price = value.price; quantity = value.displayedQuantity;
        }
        bookMutations_ << record.recordedTimestamp << ',' << mutation->header.marketId << ','
            << mutation->header.exchangeTimestamp << ',' << static_cast<unsigned>(mutation->header.channel) << ','
            << mutation->header.feedSequence << ',' << mutation->header.sourceMutationSequence << ','
            << mutation->header.symbol << ',' << type << ',' << orderId << ',' << contraOrderId << ','
            << newOrderId << ',' << executionId << ',' << ownerAgentId << ','
            << sideCode(side) << ',' << price << ',' << quantity << ',' << remaining << ','
            << receivedAt << ',' << prioritySequence << ',' << (tradePrimary ? 1 : 0) << '\n';
    }, mutation->mutation);
}

std::ofstream& SimulationRecorder::agentLog(AgentId agentId)
{
    auto [found, inserted] = agentLogs_.try_emplace(agentId);
    if (inserted) {
        found->second.open(config_.outputDirectory / "agent_logs" /
            ("agent_" + std::to_string(agentId) + ".csv"));
        found->second << "timestamp,agent_id,name,type,record_type,market_id,event_type,order_id,symbol,side,"
                         "quantity,price,has_best_bid,best_bid_market_id,best_bid_order_id,best_bid_price,"
                         "best_bid_quantity,has_best_ask,best_ask_market_id,best_ask_order_id,best_ask_price,"
                         "best_ask_quantity,has_last_trade,last_trade_price,cash,holdings,open_orders,"
                         "market_mark_price,market_marked_value,market_marked_pnl,execution_surplus,private_inventory_value,fundamental_economic_surplus,order_type,tif,"
                         "has_market_mark,market_mark_observed_timestamp,market_mark_venue,has_fundamental_mark,fundamental_mark_timestamp,"
                         "fundamental_mark_price,fundamental_marked_value,fundamental_marked_pnl\n";
        if (!found->second) {
            throw std::runtime_error("lobex cannot open agent recording output for agent " +
                std::to_string(agentId));
        }
    }
    return found->second;
}

void SimulationRecorder::recordAgent(
    Timestamp timestamp,
    AgentId agentId,
    const std::string& name,
    const std::string& type,
    const std::string& recordType,
    const MarketId& marketId,
    const OrderEvent* event,
    const MarketData* data,
    const Symbol& stateSymbol)
{
    if (!config_.enabled || !config_.writeAgentLogs) return;
    const auto& symbol = stateSymbol;
    TraderPnlSnapshot pnl;
    const auto found = states_.find({agentId, symbol});
    const auto* state = found == states_.end() ? nullptr : &found->second;
    if (state) pnl = state->pnl;

    const auto side = event ? eventSide(*event) : std::optional<Side>{};
    auto& output = agentLog(agentId);
    output << timestamp << ',' << agentId << ',';
    writeCsvText(output, name); output << ',';
    writeCsvText(output, type);
    output << ',' << recordType << ',' << marketId << ',' << (event ? eventName(*event) : std::string{}) << ','
           << (event ? eventOrderId(*event) : 0) << ',' << symbol << ',';
    if (side) output << sideName(*side);
    output << ',' << (event ? eventQuantity(*event) : 0) << ',';
    if (const auto* accepted = event ? std::get_if<OrderAccepted>(event) : nullptr) {
        if (accepted->price) output << *accepted->price;
    } else {
        output << (event ? eventPrice(*event) : 0);
    }
    output << ',' << (data && data->hasBestBid ? 1 : 0) << ','
           << (data ? data->bestBidMarketId : MarketId{}) << ','
           << (data ? data->bestBidOrderId : 0) << ',' << (data ? data->bestBidPrice : 0) << ','
           << (data ? data->bestBidQuantity : 0) << ',' << (data && data->hasBestAsk ? 1 : 0) << ','
           << (data ? data->bestAskMarketId : MarketId{}) << ','
           << (data ? data->bestAskOrderId : 0) << ',' << (data ? data->bestAskPrice : 0) << ','
           << (data ? data->bestAskQuantity : 0) << ',' << (data && data->hasLastTrade ? 1 : 0) << ','
           << (data ? data->lastTradePrice : 0) << ',' << pnl.cash << ',' << pnl.inventory << ','
           << (state ? state->openOrders : 0) << ',';
    writeMarketValues(output, state, true);
    output << ',' << pnl.executionSurplus << ',' << pnl.privateInventoryValue << ',';
    if (state && state->fundamentalPnl) output << state->fundamentalPnl->economicSurplus;
    writeOrderMetadata(output, event);
    output << ',' << (state && state->marketMark ? 1 : 0) << ',';
    if (state && state->marketMark) output << state->marketMark->observedTimestamp;
    output << ',';
    writeCsvText(output, state && state->marketMark ? state->marketMark->marketId : MarketId{});
    writeFundamentalFields(output, state);
    output << '\n';
}

void SimulationRecorder::flush()
{
    const auto flushChecked = [](std::ofstream& output, const char* name) {
        if (!output.is_open()) return;
        output.flush();
        if (!output) throw std::runtime_error(std::string{"lobex failed flushing recording output "} + name);
    };
    flushChecked(events_, "events.csv");
    flushChecked(trades_, "trades.csv");
    flushChecked(batchAuctions_, "batch_auctions.csv");
    flushChecked(bookMutations_, "book_mutations.csv");
    flushChecked(fundamentals_, "fundamentals.csv");
    flushChecked(agentMetrics_, "agent_metrics.csv");
    flushChecked(profitGroups_, "profit_groups.csv");
    flushChecked(privateValues_, "private_values.csv");
    flushChecked(valuations_, "valuations.csv");
    flushChecked(bookSnapshots_, "lob_snapshots.csv");
    flushChecked(agentStates_, "agent_states.csv");
    flushChecked(messageTrace_, "message_trace.csv");
    flushChecked(diagnostics_, "diagnostics.csv");
    for (auto& [agentId, output] : agentLogs_) {
        output.flush();
        if (!output) throw std::runtime_error("lobex failed flushing agent log for agent " +
            std::to_string(agentId));
    }
}

}
