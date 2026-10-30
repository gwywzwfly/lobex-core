#pragma once

#include "lobex/agents/base_agent.hpp"
#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/kernel/latency_model.hpp"
#include "lobex/kernel/simulation_recorder.hpp"
#include "lobex/kernel/session_journal.hpp"
#include "lobex/messages/agent_messages.hpp"

#include <functional>
#include <deque>
#include <memory>
#include <limits>
#include <optional>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

namespace lobex {

class Oracle;

struct KernelConfig {
    Timestamp startTime{0};
    Timestamp stopTime{std::numeric_limits<Timestamp>::max()};
    Timestamp defaultComputationDelay{0};
    NetworkLatency defaultNetworkLatency;
    std::uint64_t networkLatencySeed{1};
    std::shared_ptr<LatencyModel> latencyModel;
};

struct SimulationDiagnostics {
    std::size_t scheduledCallbacks{};
    std::size_t scheduledMessages{};
    std::size_t dispatchedCallbacks{};
    std::size_t deliveredMessages{};
    std::size_t requeuedMessages{};
    std::size_t maxQueueDepth{};
    std::size_t monitorSamples{};
};

struct MarketSimulationConfig {
    std::vector<MarketVenueConfig> markets;
    KernelConfig kernel;
    std::uint64_t randomSeed{1};
    RecordingConfig recording;
    SessionJournalConfig journal;
    std::shared_ptr<Oracle> oracle;
};

enum class SimulationPhase {
    Trading,

    Settlement,
    Finished,
};

class MarketOrchestrator final {
public:
    using Callback = std::function<void()>;

    explicit MarketOrchestrator(MarketSimulationConfig config, AgentId id = 0);
    ~MarketOrchestrator();

    [[nodiscard]] AgentId id() const;
    [[nodiscard]] const std::string& name() const;
    [[nodiscard]] const std::string& type() const;
    [[nodiscard]] Timestamp now() const;
    [[nodiscard]] Timestamp stopTime() const;
    [[nodiscard]] Timestamp defaultComputationDelay() const;
    [[nodiscard]] NetworkLatency defaultNetworkLatency() const;
    [[nodiscard]] NetworkLatency networkLatency(AgentId source, AgentId destination) const;
    [[nodiscard]] bool empty() const;
    [[nodiscard]] std::size_t queuedEvents() const;
    [[nodiscard]] Oracle& oracle() const;
    [[nodiscard]] std::optional<FundamentalRecord> terminalFundamental(const Symbol& symbol) const;
    [[nodiscard]] Exchange& exchange(const MarketId& marketId);
    [[nodiscard]] const Exchange& exchange(const MarketId& marketId) const;
    [[nodiscard]] std::vector<MarketId> marketIds() const;
    [[nodiscard]] bool hasParticipant(AgentId participantId) const;
    [[nodiscard]] Timestamp agentAvailableTime(AgentId agentId) const;
    [[nodiscard]] const SimulationDiagnostics& diagnostics() const;
    [[nodiscard]] SimulationPhase phase() const;
    void addAgent(std::unique_ptr<BaseAgent> agent);
    SimulationDataSink& addDataSink(std::unique_ptr<SimulationDataSink> sink);

    void recordSimulationData(
        const MarketId& marketId, Timestamp recordedTimestamp, SimulationRecordPayload payload);
    void setDefaultComputationDelay(Timestamp delay);
    void setDefaultNetworkLatency(NetworkLatency latency);
    void setNetworkLatency(AgentId source, AgentId destination, NetworkLatency latency);
    void schedule(Timestamp timestamp, Callback callback);
    void scheduleAfter(Timestamp delay, Callback callback);

    void scheduleDeferredOutput(
        Timestamp timestamp,
        Callback callback,
        std::string label,
        bool settlementEligible = true);
    void scheduleWake(AgentId agentId, Timestamp timestamp);

    void scheduleAgentTimer(AgentId agentId, Timestamp timestamp, Callback callback);
    bool submitOrder(const MarketId& marketId, NewOrderRequest request);
    bool cancelOrder(const MarketId& marketId, CancelRequest request);
    bool replaceOrder(const MarketId& marketId, ReplaceOrderRequest request);
    bool requestMarketData(const MarketId& marketId, AgentId requester, const Symbol& symbol, std::uint64_t requestId, std::size_t depthLevels = 1);
    bool subscribeMarketData(const MarketId& marketId, AgentId agentId, const Symbol& symbol, std::size_t depthLevels = 1, Timestamp frequency = 0);
    bool unsubscribeMarketData(const MarketId& marketId, AgentId agentId, const Symbol& symbol);
    bool subscribeMarketDataFeed(const MarketId& marketId, AgentId agentId, const Symbol& symbol,
        MarketDataFeedType feedType, std::size_t depthLevels = 1,
        bool sendInitialSnapshot = true, Timestamp frequency = 0);
    bool unsubscribeMarketDataFeed(const MarketId& marketId, AgentId agentId, const Symbol& symbol,
        MarketDataFeedType feedType);
    bool subscribeSipMarketData(AgentId sipAgentId, AgentId subscriberId, const Symbol& symbol,
        Timestamp frequency = 0, const MarketId& expectedNbboMarketId = {});
    bool unsubscribeSipMarketData(AgentId sipAgentId, AgentId subscriberId, const Symbol& symbol);
    void scheduleBatchClear(const MarketId& marketId, Timestamp timestamp);
    void deliverExchangeEvents();
    void run();
    void runUntil(Timestamp timestamp);

private:
    friend class Exchange;
    friend class MessageGateway;
    friend class SimulationRecorder;

    struct ScheduledEvent {
        Timestamp timestamp{};
        Sequence sequence{};
        std::optional<AgentId> source;
        std::optional<AgentId> recipient;
        std::string label;
        bool settlementEligible{};
        Callback callback;
    };

    struct LaterFirst {
        bool operator()(const ScheduledEvent& lhs, const ScheduledEvent& rhs) const;
    };

    struct MessageRoute {
        AgentId source{};
        AgentId destination{};

        bool operator==(const MessageRoute& other) const;
    };

    struct MessageRouteHash {
        std::size_t operator()(const MessageRoute& route) const;
    };

    [[nodiscard]] BaseAgent* findAgent(AgentId agentId);
    [[nodiscard]] const BaseAgent* findAgent(AgentId agentId) const;
    [[nodiscard]] BaseAgent* findMarketEntity(AgentId agentId);
    [[nodiscard]] const BaseAgent* findMarketEntity(AgentId agentId) const;
    [[nodiscard]] Timestamp participantComputationDelay(AgentId agentId) const;

    void reserveParticipantId(AgentId agentId, const std::string& owner);
    void initializeMonitoredSymbols();
    void monitor();
    void recordTerminal();
    void flushDataSinks();
    void logMessageTrace(
        const std::string& recordType,
        const ScheduledEvent& event,
        Timestamp deliveryTimestamp,
        std::size_t queueDepth);
    void logAgentRecord(AgentId agentId, const std::string& recordType, const MarketId& marketId, const OrderEvent* event, const MarketData* data, const Symbol& stateSymbol);
    void logAgentLifecycle(BaseAgent& agent, const std::string& recordType);
    void logAgentWake(BaseAgent& agent);
    void logAgentEvent(AgentId agentId, const MarketId& marketId, const OrderEvent& event, const std::string& recordType);
    void logAgentMarketData(AgentId agentId, const MarketData& data);
    void transmitMessage(AgentId source, AgentId destination,
        std::shared_ptr<const MessagePayload> payload, std::string label);
    void sendMessageWithLabel(AgentId source, AgentId destination, Callback callback, std::string label,
        bool settlementEligible = false);
    void scheduleMessage(Timestamp timestamp, std::optional<AgentId> source, AgentId recipient, Callback callback,
        std::string label, bool settlementEligible = false);
    void enqueue(ScheduledEvent event);
    void recordQueueDepth();
    void dispatchScheduledEvent(ScheduledEvent event);
    void runEventsUntil(Timestamp timestamp);
    void runSettlementEvents();
    [[nodiscard]] Timestamp networkDeliveryTime(AgentId source, AgentId destination);
    [[nodiscard]] Timestamp messageDeliveryTime(AgentId source, AgentId destination);
    void prepareVenuesThrough(Timestamp horizon);
    void initializeAgents();
    void finalizeSettlement();
    void stopAgents();

    AgentId id_{};
    std::string name_;
    std::string type_;
    MarketSimulationConfig config_;
    Timestamp now_{};
    Sequence nextSequence_{1};
    std::unique_ptr<LatencyModel> latencyModel_;
    std::priority_queue<ScheduledEvent, std::deque<ScheduledEvent>, LaterFirst> events_;
    std::unordered_map<MarketId, std::unique_ptr<Exchange>> venues_;
    std::vector<std::unique_ptr<BaseAgent>> agents_;
    std::unordered_map<AgentId, BaseAgent*> agentsById_;
    std::unordered_map<AgentId, BaseAgent*> participantsById_;
    std::unordered_map<AgentId, Timestamp> participantAvailableTimes_;
    std::unordered_map<MessageRoute, Timestamp, MessageRouteHash> lastMessageDeliveryByRoute_;
    std::vector<Symbol> monitoredSymbols_;
    std::unordered_map<Symbol, FundamentalRecord> terminalFundamentals_;
    SimulationRecorder recorder_;
    std::unique_ptr<SessionJournal> journal_;
    std::vector<SimulationDataSink*> dataSinks_;
    bool terminalStateReported_{};
    std::optional<Timestamp> lastBookSnapshotTimestamp_;
    std::vector<std::unique_ptr<SimulationDataSink>> ownedDataSinks_;
    Sequence nextSimulationRecordSequence_{1};
    SimulationDiagnostics diagnostics_;
    SimulationPhase phase_{SimulationPhase::Trading};
    bool dispatchingDeferredOutput_{};
    bool initialized_{};
    bool stopped_{};
};

}
