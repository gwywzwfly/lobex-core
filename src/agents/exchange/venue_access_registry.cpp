#include "lobex/agents/exchange/venue_access_registry.hpp"

namespace lobex {

void VenueAccessRegistry::admit(AgentId participant, VenuePermissions permissions)
{
    auto& current = participants_[participant];
    current.trading = current.trading || permissions.trading;
    current.marketData = current.marketData || permissions.marketData;
}

void VenueAccessRegistry::remove(AgentId participant)
{
    participants_.erase(participant);
}

bool VenueAccessRegistry::isAdmitted(AgentId participant) const
{
    return participants_.contains(participant);
}

bool VenueAccessRegistry::canTrade(AgentId participant) const
{
    const auto found = participants_.find(participant);
    return found != participants_.end() && found->second.trading;
}

bool VenueAccessRegistry::canReceiveMarketData(AgentId participant) const
{
    const auto found = participants_.find(participant);
    return found != participants_.end() && found->second.marketData;
}

}
