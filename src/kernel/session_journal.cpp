#include "lobex/kernel/session_journal.hpp"

#include "lobex/kernel/event_fields.hpp"

#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <type_traits>

namespace lobex {
namespace {

std::string hexEncode(const std::string& value)
{
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto character : value) {
        output << std::setw(2) << static_cast<unsigned>(static_cast<unsigned char>(character));
    }
    return output.str();
}

template<class Values>
void writeCurve(std::ostream& output, const Values& values)
{
    output << values.size();
    for (const auto& value : values) output << '\t' << value.price << '\t' << value.quantity;
}

void writeEvent(std::ostream& output, const OrderEvent& event)
{
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, OrderAccepted>) {
            output << "EVT\taccepted\t" << value.timestamp << '\t' << value.orderId << '\t'
                << value.agentId << '\t' << value.userRef << '\t' << hexEncode(value.symbol) << '\t'
                << sideCode(value.side) << '\t' << value.quantity << '\t'
                << value.price.value_or(0) << '\t' << static_cast<unsigned>(value.tif)
                << '\t' << static_cast<unsigned>(value.type) << '\t' << (value.price ? 1 : 0);
        } else if constexpr (std::is_same_v<T, OrderRejected>) {
            output << "EVT\trejected\t" << value.timestamp << '\t' << value.agentId << '\t'
                << value.userRef << '\t' << (value.orderId ? 1 : 0) << '\t'
                << value.orderId.value_or(0) << '\t' << static_cast<unsigned>(value.reason);
        } else if constexpr (std::is_same_v<T, OrderExecuted>) {
            output << "EVT\texecuted\t" << value.timestamp << '\t' << value.tradeId << '\t'
                << value.orderId << '\t'
                << value.agentId << '\t' << value.userRef << '\t' << value.contraOrderId << '\t'
                << value.contraAgentId << '\t' << value.quantity << '\t' << value.price << '\t'
                << static_cast<unsigned>(value.liquidityFlag);
        } else if constexpr (std::is_same_v<T, OrderCanceled>) {
            output << "EVT\tcanceled\t" << value.timestamp << '\t' << value.orderId << '\t'
                << value.agentId << '\t' << value.userRef << '\t' << value.canceledQuantity << '\t'
                << static_cast<unsigned>(value.reason);
        }
    }, event);
}

void writeBatchAuction(std::ostream& output, const BatchAuctionReport& value)
{
    output << "BAT\t" << value.timestamp << '\t' << value.reportTimestamp << '\t'
        << hexEncode(value.symbol) << '\t' << (value.clearingPrice ? 1 : 0) << '\t'
        << value.clearingPrice.value_or(0) << '\t' << value.executedQuantity << '\t'
        << (value.hasLastTrade ? 1 : 0) << '\t' << value.lastTradePrice << '\t';
    writeCurve(output, value.demandCurve); output << '\t';
    writeCurve(output, value.supplyCurve); output << '\t';
    writeCurve(output, value.restingBids); output << '\t';
    writeCurve(output, value.restingAsks);
}

void writeMutation(std::ostream& output, const BookMutationRecord& record)
{
    const auto& header = record.header;
    output << "MUT\t" << header.exchangeTimestamp << '\t' << static_cast<unsigned>(header.channel)
        << '\t' << header.feedSequence << '\t' << header.sourceMutationSequence << '\t'
        << hexEncode(header.symbol) << '\t';
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, PublicOrderAdded>) {
            output << "add\t" << value.orderId << '\t' << value.ownerAgentId << '\t'
                << sideCode(value.side) << '\t' << value.quantity << '\t'
                << value.price << '\t' << value.receivedAt << '\t'
                << value.prioritySequence;
        } else if constexpr (std::is_same_v<T, PublicOrderExecuted>) {
            output << "execute\t" << value.executionId << '\t' << value.orderId << '\t'
                << value.contraOrderId << '\t' << value.ownerAgentId << '\t'
                << sideCode(value.side) << '\t' << value.executedQuantity << '\t'
                << value.remainingQuantity << '\t' << value.price << '\t' << (value.tradePrimary ? 1 : 0);
        } else if constexpr (std::is_same_v<T, PublicOrderCancelled>) {
            output << "cancel\t" << value.orderId << '\t' << value.ownerAgentId << '\t'
                << sideCode(value.side) << '\t' << value.cancelledQuantity
                << '\t' << value.remainingQuantity << '\t' << value.price;
        } else if constexpr (std::is_same_v<T, PublicOrderDeleted>) {
            output << "delete\t" << value.orderId << '\t' << value.ownerAgentId << '\t'
                << sideCode(value.side) << '\t' << value.removedQuantity << '\t' << value.price;
        } else if constexpr (std::is_same_v<T, PublicOrderReplaced>) {
            output << "replace\t" << value.oldOrderId << '\t' << value.newOrderId << '\t'
                << sideCode(value.side) << '\t' << value.quantity << '\t' << value.price;
        } else if constexpr (std::is_same_v<T, PublicOrderRefreshed>) {
            output << "refresh\t" << value.orderId << '\t' << sideCode(value.side)
                << '\t' << value.displayedQuantity << '\t' << value.price;
        }
    }, record.mutation);
}

}

SessionJournal::SessionJournal(SessionJournalConfig config)
    : config_(std::move(config))
{
    if (!config_.enabled) return;
    if (config_.path.has_parent_path()) std::filesystem::create_directories(config_.path.parent_path());
    output_.open(config_.path, std::ios::out | std::ios::trunc);
    if (!output_) throw std::runtime_error("lobex cannot open session journal: " + config_.path.string());
    output_ << "LOBEX_SESSION_JOURNAL\t4\n";
}

void SessionJournal::record(const SimulationRecord& record)
{
    if (!config_.enabled) return;
    output_ << record.sessionSequence << '\t' << record.recordedTimestamp << '\t'
        << hexEncode(record.marketId) << '\t';
    if (const auto* event = std::get_if<OrderEvent>(&record.payload)) {
        writeEvent(output_, *event);
    } else if (const auto* trade = std::get_if<TradeRecord>(&record.payload)) {
        const auto& value = trade->trade;
        output_ << "TRA\t" << value.timestamp << '\t' << value.tradeId << '\t'
            << hexEncode(value.symbol) << '\t' << value.buyOrderId << '\t' << value.sellOrderId << '\t'
            << value.quantity << '\t' << value.price << '\t' << (trade->fundamentalValue ? 1 : 0)
            << '\t' << trade->fundamentalValue.value_or(0);
    } else if (const auto* batch = std::get_if<BatchAuctionRecord>(&record.payload)) {
        writeBatchAuction(output_, batch->report);
    } else if (const auto* mutation = std::get_if<BookMutationRecord>(&record.payload)) {
        writeMutation(output_, *mutation);
    } else if (const auto* snapshot = std::get_if<BookSnapshotRecord>(&record.payload)) {
        output_ << "BKS\t" << hexEncode(snapshot->symbol) << '\t' << sideCode(snapshot->side)
            << '\t' << snapshot->levels.size();
        for (const auto& level : snapshot->levels) output_ << '\t' << level.price << '\t' << level.quantity;
    } else if (const auto* fundamental = std::get_if<FundamentalRecord>(&record.payload)) {
        output_ << "FUN\t" << hexEncode(fundamental->symbol) << '\t' << fundamental->timestamp << '\t' << fundamental->value;
    } else if (const auto* state = std::get_if<TraderStateRecord>(&record.payload)) {
        const auto& pnl = state->pnl;
        output_ << "STA2\t" << state->agentId << '\t' << hexEncode(state->name) << '\t' << hexEncode(state->type)
            << '\t' << hexEncode(state->reason) << '\t' << hexEncode(pnl.symbol) << '\t' << state->openOrders
            << '\t' << state->pendingOrders << '\t' << (state->marketMark ? 1 : 0) << '\t'
            << (state->marketMark ? state->marketMark->observedTimestamp : 0) << '\t' << pnl.startingCash << '\t' << pnl.cash
            << '\t' << pnl.realizedCashPnl << '\t' << pnl.inventory << '\t' << pnl.markPrice << '\t'
            << pnl.markedValue << '\t' << pnl.markedPnl << '\t' << pnl.executionSurplus << '\t'
            << pnl.privateInventoryValue << '\t' << hexEncode(state->marketMark ? state->marketMark->marketId : MarketId{})
            << '\t' << (state->fundamentalMark && state->fundamentalPnl ? 1 : 0);
        if (state->fundamentalMark && state->fundamentalPnl) {
            output_ << '\t' << state->fundamentalMark->timestamp << '\t' << state->fundamentalMark->value
                << '\t' << state->fundamentalPnl->markedValue << '\t' << state->fundamentalPnl->markedPnl
                << '\t' << state->fundamentalPnl->economicSurplus;
        }
        output_ << '\t' << state->tradingMarkets.size();
        for (const auto& market : state->tradingMarkets) output_ << '\t' << hexEncode(market);
        output_ << '\t' << state->subscribedMarkets.size();
        for (const auto& market : state->subscribedMarkets) output_ << '\t' << hexEncode(market);
    } else if (const auto* value = std::get_if<ValuationRecord>(&record.payload)) {
        output_.precision(17);
        output_ << "VAL\t" << value->agentId << '\t' << hexEncode(value->symbol) << '\t'
            << (value->observation ? 1 : 0) << '\t' << value->observation.value_or(0) << '\t'
            << value->valuation << '\t' << (value->hasEstimate ? 1 : 0) << '\t' << value->posteriorTimestamp
            << '\t' << value->posteriorMean << '\t' << value->posteriorVariance << '\t'
            << value->forecastTimestamp << '\t' << value->forecastMean << '\t' << value->forecastVariance;
    } else if (const auto* values = std::get_if<PrivateValuesRecord>(&record.payload)) {
        output_.precision(17);
        output_ << "PVT\t" << values->agentId << '\t' << hexEncode(values->type) << '\t' << values->radius
            << '\t' << values->variance << '\t' << values->lotSize << '\t' << values->minimumPosition
            << '\t' << values->maximumPosition << '\t' << values->values.size();
        for (const auto value : values->values) output_ << '\t' << value;
        output_ << '\t' << values->tradingMarkets.size();
        for (const auto& market : values->tradingMarkets) output_ << '\t' << hexEncode(market);
    } else if (const auto* trace = std::get_if<MessageTraceRecord>(&record.payload)) {
        output_ << "MSG\t" << hexEncode(trace->recordType) << '\t' << trace->scheduledTimestamp << '\t'
            << trace->deliveryTimestamp << '\t' << trace->messageSequence << '\t'
            << (trace->source ? 1 : 0) << '\t' << trace->source.value_or(0) << '\t'
            << (trace->destination ? 1 : 0) << '\t' << trace->destination.value_or(0) << '\t'
            << hexEncode(trace->label) << '\t' << trace->queueDepth;
    }
    output_ << '\n';
    if (!output_) throw std::runtime_error("lobex failed writing session journal: " + config_.path.string());
    ++recordsWritten_;
    ++recordsSinceFlush_;
    if (config_.flushEveryRecords != 0 && recordsSinceFlush_ >= config_.flushEveryRecords) flush();
}

void SessionJournal::flush()
{
    if (!config_.enabled) return;
    output_.flush();
    if (!output_) throw std::runtime_error("lobex failed flushing session journal: " + config_.path.string());
    recordsSinceFlush_ = 0;
}

const std::filesystem::path& SessionJournal::path() const
{
    return config_.path;
}

std::uint64_t SessionJournal::recordsWritten() const
{
    return recordsWritten_;
}

}
