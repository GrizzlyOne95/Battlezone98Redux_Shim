#pragma once

namespace BZROpenShim
{
    namespace CoopProductionSharingPolicy
    {
        inline bool CanActivate(bool requested, bool networkSession, bool resourceRoutingVerified)
        {
            return requested && networkSession && resourceRoutingVerified;
        }
    }
}
