#include "plana/games/horror_sample/Memos.h"

#include <algorithm>
#include <utility>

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

// Every used memo is read by the character that used it.
void ReadMemos(ReadMemosWorld& WorldRef) {
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        const auto* Memo = WorldRef.TryGet<MemoComponent>(WorldRef.Resolve(Interaction.Target));
        auto* Log = WorldRef.TryGet<MemoLogComponent>(WorldRef.Resolve(Interaction.Interactor));
        if (Memo == nullptr || Log == nullptr) {
            continue;
        }
        const bool FirstTime = AddMemo(*Log, Memo->Memo);
        if (Memo->ReadSound.IsSet()) {
            WorldRef.SendRequest(world::SoundPlayRequest{.Sound = Memo->ReadSound, .Emitter = Interaction.Target});
        }
        WorldRef.WriteMessage(
            MemoReadMessage{.Character = Interaction.Interactor, .Memo = Memo->Memo, .FirstTime = FirstTime}
        );
    }
}

}  // namespace

const core::TypeDescriptor& MemoComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MemoComponent>("Memo", "Horror sample note that the character using it (interact) reads.")
            .Field("Memo", &MemoComponent::Memo)
            .Field("Text", &MemoComponent::Text)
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

core::Result<void> RegisterMemoSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, after the engine turned this tick's "interact" press into an InteractionMessage.
    world::SystemPlacement Read{};
    Read.Name = "horror_sample.read_memos";
    Read.Stage = world::SystemStage::PostPhysics;
    Read.After = {"gameplay.interaction"};
    return Systems.AddInState<ReadMemosWorld>(HorrorState::Playing, std::move(Read), ReadMemos);
}

}  // namespace plana::games::horror_sample
