#include "plana/games/horror_sample/Messages.h"

#include "plana/gameplay/GameModule.h"

namespace plana::games::horror_sample {

const core::TypeDescriptor& KeyPickedUpMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<KeyPickedUpMessage>("KeyPickedUp", "Horror sample: a character picked up a key.")
            .Field("Character", &KeyPickedUpMessage::Character)
            .Field("Key", &KeyPickedUpMessage::Key)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MemoReadMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MemoReadMessage>("MemoRead", "Horror sample: a character read a memo.")
            .Field("Character", &MemoReadMessage::Character)
            .Field("Memo", &MemoReadMessage::Memo)
            .Field("FirstTime", &MemoReadMessage::FirstTime)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PlayerCaughtMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerCaughtMessage>("PlayerCaught", "Horror sample: the chaser caught a player character.")
            .Field("Chaser", &PlayerCaughtMessage::Chaser)
            .Field("Character", &PlayerCaughtMessage::Character)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PlayerEscapedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PlayerEscapedMessage>(
                                                       "PlayerEscaped",
                                                       "Horror sample: a player character came into an exit zone."
    )
                                                       .Field("Character", &PlayerEscapedMessage::Character)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DoorBlocksChaserMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DoorBlocksChaserMessage>(
            "DoorBlocksChaser",
            "Horror sample: a closed door the chaser may open stands in its way."
        )
            .Field("Chaser", &DoorBlocksChaserMessage::Chaser)
            .Field("Door", &DoorBlocksChaserMessage::Door)
            .Build();
    return Descriptor;
}

void RegisterMessages(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameMessage<KeyPickedUpMessage>();
    Components.RegisterGameMessage<MemoReadMessage>();
    Components.RegisterGameMessage<PlayerCaughtMessage>();
    Components.RegisterGameMessage<PlayerEscapedMessage>();
    Components.RegisterGameMessage<DoorBlocksChaserMessage>();
}

}  // namespace plana::games::horror_sample
