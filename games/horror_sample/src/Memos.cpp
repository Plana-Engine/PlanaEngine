#include "plana/games/horror_sample/Memos.h"

#include <algorithm>
#include <format>
#include <string>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using ReadMemosWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage, MemoComponent>,
    world::Writes<MemoLogComponent, MemoReadMessage>,
    world::Sends<world::SoundPlayRequest>>;

void ReadMemos(ReadMemosWorld& World) {
    for (const gameplay::InteractionMessage& Interaction : World.ReadMessages<gameplay::InteractionMessage>()) {
        if (Interaction.Action != ReadMemoAction) {
            continue;
        }
        const auto* Memo = World.TryGet<MemoComponent>(Interaction.Target);
        auto* Log = World.TryGet<MemoLogComponent>(Interaction.Interactor);
        if (Memo == nullptr || Log == nullptr) {
            continue;
        }
        const bool FirstTime = AddMemo(*Log, Memo->Memo);
        if (Memo->ReadSound.IsSet()) {
            World.SendRequest(world::SoundPlayRequest{.Cue = Memo->ReadSound, .Emitter = Interaction.Target});
        }
        World.WriteMessage(
            MemoReadMessage{.Character = Interaction.Interactor, .Memo = Memo->Memo, .FirstTime = FirstTime}
        );
    }
}

}  // namespace

const core::TypeDescriptor& MemoComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MemoComponent>(
            "Memo",
            "Horror sample note that the character using its read affordance reads."
        )
            .Field("Memo", &MemoComponent::Memo)
            .Field("ReadSound", &MemoComponent::ReadSound)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MemoLogComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MemoLogComponent>("MemoLog", "Horror sample memos a character has read, in reading order.")
            .Field("Read", &MemoLogComponent::Read)
            .Build();
    return Descriptor;
}

std::string MemoTextKey(core::StringId Memo) {
    return std::format("memo.{}", Memo.GetText());
}

bool AddMemo(MemoLogComponent& Log, core::StringId Memo) {
    if (std::ranges::contains(Log.Read, Memo)) {
        return false;
    }
    Log.Read.push_back(Memo);
    return true;
}

void RegisterMemoComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<MemoComponent>();
    Components.RegisterComponent<MemoLogComponent>();
}

void RegisterMemoSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.read_memos",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction"}},
        ReadMemos
    );
}

}  // namespace plana::games::horror_sample
