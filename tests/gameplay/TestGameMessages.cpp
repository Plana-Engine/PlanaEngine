// Game messages (plana/world/Message.h): a game registers its own message type, one of its systems writes it and any
// number of later systems read it in the same tick; agents read it by name.

#include <catch2/catch_test_macros.hpp>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Message.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct KeyPickedUpMessage {
    using IsMessage = world::GameMessageTag;
    u32 KeyNumber = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeyPickedUpMessage>("KeyPickedUp", "Test game message: a key was picked up.")
                .Field("KeyNumber", &KeyPickedUpMessage::KeyNumber)
                .Build();
        return Descriptor;
    }
};

// Only a game's own messages count as game messages; engine messages stay their module's to write.
static_assert(world::GameMessage<KeyPickedUpMessage>);
static_assert(world::ReflectableMessage<KeyPickedUpMessage>);
static_assert(!world::GameMessage<gameplay::InteractionMessage>);
static_assert(!world::ReflectableRequest<KeyPickedUpMessage>);

// What the test reads back after the ticks: the next key's number and the keys each listener heard.
struct KeyMessageLogResource {
    static constexpr std::string_view ResourceName = "KeyMessageLog";
    u32 NextKeyNumber = 1;
    std::vector<u32> HeardBySound;
    std::vector<u32> HeardByUi;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeyMessageLogResource>("KeyMessageLog", "Test game resource: keys picked up and heard.")
                .Field("NextKeyNumber", &KeyMessageLogResource::NextKeyNumber)
                .Field("HeardBySound", &KeyMessageLogResource::HeardBySound)
                .Field("HeardByUi", &KeyMessageLogResource::HeardByUi)
                .Build();
        return Descriptor;
    }
};

using PickUpWorld = gameplay::GameWorld<world::Reads<>, world::Writes<KeyPickedUpMessage, KeyMessageLogResource>>;
using ListenWorld = gameplay::GameWorld<world::Reads<KeyPickedUpMessage>, world::Writes<KeyMessageLogResource>>;

void PickUpKey(PickUpWorld& World) {
    World.WriteMessage(KeyPickedUpMessage{.KeyNumber = World.GetResource<KeyMessageLogResource>().NextKeyNumber++});
}

void HearKeyAsSound(ListenWorld& World) {
    for (const KeyPickedUpMessage& Message : World.ReadMessages<KeyPickedUpMessage>()) {
        World.GetResource<KeyMessageLogResource>().HeardBySound.push_back(Message.KeyNumber);
    }
}

void HearKeyOnUi(ListenWorld& World) {
    for (const KeyPickedUpMessage& Message : World.ReadMessages<KeyPickedUpMessage>()) {
        World.GetResource<KeyMessageLogResource>().HeardByUi.push_back(Message.KeyNumber);
    }
}

// One system picks up a numbered key every tick; two others, which know nothing of the first, each hear every pickup.
class KeyMessageGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "key_message_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameMessage<KeyPickedUpMessage>();
        Components.RegisterGameResource<KeyMessageLogResource>();
    }

    core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        if (core::Result<void> Added = Systems.Add<PickUpWorld>(
                {.Name = "key_message_game.pick_up", .Stage = world::SystemStage::PrePhysics},
                PickUpKey
            );
            !Added) {
            return Added;
        }
        if (core::Result<void> Added = Systems.Add<ListenWorld>(
                {.Name = "key_message_game.sound", .Stage = world::SystemStage::PostPhysics},
                HearKeyAsSound
            );
            !Added) {
            return Added;
        }
        return Systems.Add<ListenWorld>(
            {.Name = "key_message_game.ui", .Stage = world::SystemStage::PostPhysics},
            HearKeyOnUi
        );
    }
};

}  // namespace

TEST_CASE("A game message reaches every game system that reads it, once, in the tick it is written", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    KeyMessageGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-messages");
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    // Registered before anything wrote it, so agents find it by name from the start.
    const core::Result<core::Json> BeforeAnyTick = Engine.GetWorld().ReadMessagesJson("KeyPickedUp");
    REQUIRE(BeforeAnyTick);
    CHECK(BeforeAnyTick->Size() == 0u);

    REQUIRE(Engine.StepFrames(4) == 4);
    const auto* Log = std::as_const(Engine.GetWorld()).TryGetResource<KeyMessageLogResource>();
    REQUIRE(Log != nullptr);
    const u32 Written = Log->NextKeyNumber - 1;
    REQUIRE(Written >= 3u);
    std::vector<u32> Expected;
    for (u32 Number = 1; Number <= Written; ++Number) {
        Expected.push_back(Number);
    }
    CHECK(Log->HeardBySound == Expected);
    CHECK(Log->HeardByUi == Expected);

    // Between frames agents see the last tick's message as its reflected fields.
    const core::Result<core::Json> LastTick = Engine.GetWorld().ReadMessagesJson("KeyPickedUp");
    REQUIRE(LastTick);
    REQUIRE(LastTick->Size() == 1u);
    CHECK((*LastTick)[usize{0}]["key_number"].AsU64() == Written);
    Engine.Shutdown();
}
