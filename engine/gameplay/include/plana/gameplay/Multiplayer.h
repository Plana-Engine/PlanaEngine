#pragma once

#include <string>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

inline constexpr u16 DefaultMultiplayerPort = 7777;

// Lets others join the game that runs here. The scene and everything in it goes on.
struct HostGameRequest {
    u32 Port = DefaultMultiplayerPort;
    u32 MaxPlayers = 4;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Leaves the game that runs here for the one at Address and loads its scene.
struct JoinGameRequest {
    std::string Address;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Ends the connection. What is in the World stays and goes on as a game of this machine alone, so a game that wants
// its title screen sends a SceneLoadRequest too.
struct LeaveGameRequest {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class MultiplayerState : u8 {
    Offline,
    Hosting,
    Connecting,
    // Let in; the host's scene is not loaded here yet.
    Loading,
    Joined,
};

struct MultiplayerResource {
    static constexpr std::string_view ResourceName = "Multiplayer";
    using WriteKey = runtime::RuntimeWriteKey;

    MultiplayerState State = MultiplayerState::Offline;
    // Why the last multiplayer game ended or could not start, a name of net::NetCloseReason such as "TimedOut". Empty
    // while one runs and before the first.
    core::StringId EndReason;
};

void RegisterMultiplayerTypes(world::World& TargetWorld);

}  // namespace plana::gameplay
