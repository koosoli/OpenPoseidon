#pragma once
#include <Poseidon/Network/NetworkMissionTransfer.hpp>
namespace Poseidon
{
// A listen server's local client and server share one script registry. Fold both
// routes into one delivery, including repeated/mixed object and owner selectors.
template <class State, class PlayerId, class PlayerState, class Send, class Execute, class Owner>
void DispatchScriptEventTargets(const RemoteExecTargetSelector& selector, int count, int hostClient, PlayerId playerId,
                                PlayerState playerState, State ready, Send send, Execute execute, Owner owner)
{
    bool deliveredServer = false;
    auto serverOnce = [&]()
    {
        if (deliveredServer)
            return;
        deliveredServer = true;
        execute();
    };
    DispatchNetworkRemoteExecTargetSelector(
        selector, count, playerId, playerState, ready,
        [&](int id)
        {
            if (id == hostClient)
                serverOnce();
            else
                send(id);
        },
        serverOnce, owner);
}
} // namespace Poseidon
