#include "lobex/agents/message_gateway.hpp"

#include "lobex/agents/base_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <utility>

namespace lobex {

MessageGateway::MessageGateway(BaseAgent& owner)
    : owner_(owner)
{
}

void MessageGateway::send(AgentId recipient, MessagePayload payload, std::string label)
{
    send(recipient, std::make_shared<const MessagePayload>(std::move(payload)), std::move(label));
}

void MessageGateway::send(AgentId recipient, std::shared_ptr<const MessagePayload> payload, std::string label)
{
    owner_.orchestrator().transmitMessage(
        owner_.id(), recipient, std::move(payload), std::move(label));
}

void MessageGateway::receive(Message message)
{
    if (message.destination != owner_.id()) {
        return;
    }
    owner_.onMessage(message);
}

}
