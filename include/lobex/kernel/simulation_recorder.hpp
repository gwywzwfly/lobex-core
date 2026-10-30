#pragma once

#include "lobex/core/types.hpp"
#include "lobex/messages/order_events.hpp"
#include "lobex/messages/market_data.hpp"
#include "lobex/kernel/simulation_data_sink.hpp"

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>
#include <map>

namespace lobex {

struct SimulationDiagnostics;

struct RecordingConfig {
    bool enabled{};
    std::filesystem::path outputDirectory{"lobex_output"};
    bool writeBookSnapshots{true};
    bool writeAgentStates{true};
    bool writeEvents{true};
    bool writeTrades{true};
    bool writeBatchAuctions{true};
    bool writeBookMutations{true};
    bool writeAgentLogs{true};
    bool writeMessageTrace{true};
    bool writeDiagnostics{true};
    bool writeFundamentals{true};
    bool writeTerminalAgentMetrics{true};
    // One terminal row per type, sole trading market (empty for multi-market agents), and symbol.
    bool writeTerminalProfitGroups{};
    bool writePrivateValues{true};
    bool writeValuations{true};
    std::size_t depthLevels{5};
    Timestamp fundamentalFrequency{1};
};

class SimulationRecorder final : public SimulationDataSink {
public:
    void initialize(const RecordingConfig& config);
    void recordDiagnostics(Timestamp timestamp, const SimulationDiagnostics& data, std::size_t queuedEvents);
    void recordTerminal();
    void recordMessage(
        const std::string& recordType,
        Timestamp scheduledTimestamp,
        Timestamp deliveryTimestamp,
        Sequence sequence,
        std::optional<AgentId> source,
        std::optional<AgentId> destination,
        const std::string& label,
        std::size_t queueDepth);
    void recordAgent(
        Timestamp timestamp,
        AgentId agentId,
        const std::string& name,
        const std::string& type,
        const std::string& recordType,
        const MarketId& marketId,
        const OrderEvent* event,
        const MarketData* data,
        const Symbol& stateSymbol);
    void record(const SimulationRecord& record) override;
    void flush() override;

private:
    [[nodiscard]] std::ofstream& agentLog(AgentId agentId);
    void writeProfitGroups();

    RecordingConfig config_;
    std::unordered_map<AgentId, std::ofstream> agentLogs_;
    std::ofstream events_;
    std::ofstream trades_;
    std::ofstream batchAuctions_;
    std::ofstream bookMutations_;
    std::ofstream bookSnapshots_;
    std::ofstream agentStates_;
    std::ofstream messageTrace_;
    std::ofstream diagnostics_;
    std::ofstream fundamentals_;
    std::ofstream agentMetrics_;
    std::ofstream profitGroups_;
    std::ofstream privateValues_;
    std::ofstream valuations_;
    std::map<std::pair<AgentId, Symbol>, TraderStateRecord> states_;
    std::unordered_map<Symbol, Timestamp> lastFundamentalTimestamps_;
    bool terminalWritten_{};
};

}
