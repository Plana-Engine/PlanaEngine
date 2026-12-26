#include "plana/gameplay/Multiplayer.h"

#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& HostGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HostGameRequest>("Lets others join the game that runs here, once the tick ends")
            .Field("Port", &HostGameRequest::Port)
            .Describe("UDP port the others connect to; 0 = any free one")
            .AtMost(65535.0)
            .Field("MaxPlayers", &HostGameRequest::MaxPlayers)
            .Describe("Everyone, the people at this machine included")
            .Range(1.0, 64.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& JoinGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<JoinGameRequest>("Joins the game another machine hosts, once the tick ends")
            .Field("Address", &JoinGameRequest::Address)
            .Describe("The host's IPv4 address, with a port when it is not 7777, e.g. 192.168.0.5:7777")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LeaveGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LeaveGameRequest>(
            "Ends the connection to the other machines once the tick ends; the scene goes on without them"
        )
            .Build();
    return Descriptor;
}

void RegisterMultiplayerTypes(world::World& TargetWorld) {
    TargetWorld.RegisterRequest<HostGameRequest>();
    TargetWorld.RegisterRequest<JoinGameRequest>();
    TargetWorld.RegisterRequest<LeaveGameRequest>();
}

}  // namespace plana::gameplay
