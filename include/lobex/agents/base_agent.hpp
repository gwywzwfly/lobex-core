#pragma once

#include "lobex/agents/message_gateway.hpp"

#include <cstdint>
#include <random>
#include <string>

namespace lobex {

class MarketOrchestrator;

class BaseAgent {
public:
    BaseAgent(AgentId id, std::string name, std::string type);
    virtual ~BaseAgent() = default;

    [[nodiscard]] AgentId id() const;
    [[nodiscard]] const std::string& name() const;
    [[nodiscard]] const std::string& type() const;
    [[nodiscard]] MessageGateway& gateway();
    [[nodiscard]] const MessageGateway& gateway() const;


    void setRandomStreamIdentity(std::string identity);

    virtual void onSimulationInitializing(MarketOrchestrator& orchestrator);
    virtual void onSimulationStarting(Timestamp startTime);
    virtual void onSimulationStopping();
    virtual void onSimulationTerminating();
    virtual void wake(Timestamp timestamp) = 0;
    virtual void onMarketEvent(const MarketId& marketId, const OrderEvent& event);
    virtual void onMarketData(const MarketData& data);
    virtual void onMarketDataMutation(const MarketDataIncrementalMessage& message);
    virtual void onOrderHistory(const OrderHistoryMessage& message);
    virtual void onDepthUpdate(const DepthUpdateMessage& message);
    virtual void onTradePrint(const TradePrintMessage& message);
    virtual void onVenueBbo(const VenueBboUpdateMessage& message);
    virtual void onMarketStatus(const MarketStatusMessage& message);
    virtual void onBatchAuction(const BatchAuctionMessage& message);
    virtual Timestamp computationDelay() const;
protected:

    void setRandomStreamNamespace(std::string streamNamespace);
    virtual void onMessage(const Message& message);
    [[nodiscard]] bool hasOrchestrator() const;
    [[nodiscard]] MarketOrchestrator& orchestrator();
    [[nodiscard]] const MarketOrchestrator& orchestrator() const;
    [[nodiscard]] Timestamp currentTime() const;
    [[nodiscard]] std::uint64_t randomStreamId() const;
    [[nodiscard]] std::mt19937_64& rng();
    void scheduleWake(Timestamp timestamp);
    void sendMessage(AgentId recipient, MessagePayload payload, std::string label = "message");

private:
    friend class MarketOrchestrator;
    friend class MessageGateway;

    void initializeRandomStream(std::uint64_t sessionSeed);

    AgentId id_{};
    std::string name_;
    std::string type_;
    MessageGateway gateway_;
    std::string randomStreamNamespace_;
    std::string randomStreamIdentity_;
    std::uint64_t randomStreamId_{};
    std::mt19937_64 rng_;
    bool randomStreamInitialized_{};
    MarketOrchestrator* orchestrator_{};
};

}
