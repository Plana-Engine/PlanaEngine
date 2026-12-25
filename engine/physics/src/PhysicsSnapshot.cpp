// Physics snapshots for rewinding play: the tracked bodies and characters and Jolt's own state, put back between two
// ticks so the next steps run as they did the first time.

#include <algorithm>
#include <cfloat>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "PhysicsWorldInternal.h"
#include "plana/physics/PhysicsWorld.h"

namespace plana::physics {

struct PhysicsSnapshot::Data {
    struct Character {
        TrackedCharacterRecord Record;
        JPH::RefConst<JPH::Shape> Shape;
        JPH::RefConst<JPH::Shape> InnerShape;
        std::string JoltState;
        JPH::CharacterID JoltId;
        JPH::BodyID InnerBodyId;
    };

    std::map<world::EntityId, TrackedBodyRecord> Bodies;
    std::map<world::EntityId, JPH::RefConst<JPH::Shape>> BodyShapes;
    std::map<world::EntityId, Character> Characters;
    // Jolt moves characters out of each other in this order.
    std::vector<world::EntityId> CharactersInMeetingOrder;
    std::string JoltState;
    std::vector<JPH::BodyID> FreeBodyIds;
    std::vector<CollisionMessage> LastContacts;
    u64 StepsExecuted = 0;
    f32 TickDeltaSec = 0.0f;
    u32 NextCharacterId = 1u;
    u32 NextRagdollGroupId = 1u;
};

PhysicsSnapshot::PhysicsSnapshot() = default;
PhysicsSnapshot::PhysicsSnapshot(PhysicsSnapshot&&) noexcept = default;
PhysicsSnapshot& PhysicsSnapshot::operator=(PhysicsSnapshot&&) noexcept = default;
PhysicsSnapshot::~PhysicsSnapshot() = default;

namespace {

// A body is kept as it is only when nothing that made it changed since the snapshot; otherwise it is made again.
[[nodiscard]] bool MadeTheSameWay(const TrackedBodyRecord& Current, const TrackedBodyRecord& Saved) {
    return Current.BodyId == Saved.BodyId && Current.Owner == Saved.Owner && Current.LayerIndex == Saved.LayerIndex &&
        Current.IsSensor == Saved.IsSensor && Current.LastCollider == Saved.LastCollider &&
        Current.LastSettings == Saved.LastSettings && Current.LastScale == Saved.LastScale;
}

[[nodiscard]] bool MakeBodyAgain(
    JoltSimulationState& Sim,
    const TrackedBodyRecord& Saved,
    const JPH::RefConst<JPH::Shape>& Shape
) {
    const JPH::BodyCreationSettings Settings = MakeStandaloneBodySettings(
        Shape,
        Saved.Entity,
        Saved.LastPosition,
        Saved.LastRotation,
        Saved.LastSettings,
        Saved.LayerIndex,
        Saved.IsSensor
    );
    JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    if (Bodies.CreateBodyWithID(Saved.BodyId, Settings) == nullptr) {
        return false;
    }
    Bodies.AddBody(Saved.BodyId, JPH::EActivation::DontActivate);
    return true;
}

[[nodiscard]] core::Result<void> MatchBodies(JoltSimulationState& Sim, const PhysicsSnapshot::Data& Saved) {
    std::vector<world::EntityId> Dropped;
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider) {
            continue;
        }
        const auto Kept = Saved.Bodies.find(Entity);
        if (Kept == Saved.Bodies.end() || !MadeTheSameWay(Record, Kept->second)) {
            RemoveBody(Sim, Record);
            Dropped.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Dropped) {
        Sim.BodiesByEntity.erase(Entity);
    }
    for (const auto& [Entity, Record] : Saved.Bodies) {
        if (Record.Owner != BodyOwnerKind::StandaloneCollider || Sim.BodiesByEntity.contains(Entity)) {
            continue;
        }
        if (!MakeBodyAgain(Sim, Record, Saved.BodyShapes.at(Entity))) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("Jolt could not make entity {:#x}'s body again with its old id", Entity.Pack64())
            );
        }
    }
    return {};
}

void DropChangedCharacters(JoltSimulationState& Sim, const PhysicsSnapshot::Data& Saved) {
    std::vector<world::EntityId> Dropped;
    for (const auto& [Entity, Record] : Sim.CharactersByEntity) {
        const auto Kept = Saved.Characters.find(Entity);
        if (Kept == Saved.Characters.end() || Kept->second.JoltId != Record->Character->GetID() ||
            Kept->second.InnerBodyId != Record->Character->GetInnerBodyID()) {
            Dropped.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Dropped) {
        DestroyTrackedCharacter(Sim, Entity);
    }
}

[[nodiscard]] core::Result<void> MakeMissingCharacters(JoltSimulationState& Sim, const PhysicsSnapshot::Data& Saved) {
    for (const auto& [Entity, Character] : Saved.Characters) {
        if (!Sim.CharactersByEntity.contains(Entity) &&
            !MakeTrackedCharacterAgain(Sim, Character.Record, Character.JoltId, Character.InnerBodyId)) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("Jolt could not make entity {:#x}'s character again with its old id", Entity.Pack64())
            );
        }
    }
    return {};
}

[[nodiscard]] JPH::BodyCreationSettings PlaceholderBody(const JoltSimulationState& Sim) {
    return {
        Sim.EmptyCharacterShape,
        JPH::RVec3::sZero(),
        JPH::Quat::sIdentity(),
        JPH::EMotionType::Static,
        JPH::ObjectLayer{0}
    };
}

// Jolt solves bodies in the order of their ids and gives new bodies the ids of removed ones, but does not show which
// come next. So bodies are made until one gets an id that was never used. A returned id says how it was last used.
[[nodiscard]] std::vector<JPH::BodyID> TakeFreeBodyIds(JoltSimulationState& Sim) {
    JPH::BodyIDVector Live;
    Sim.JoltSystem.GetBodies(Live);
    u32 HighestIndex = 0;
    for (const JPH::BodyID Id : Live) {
        HighestIndex = std::max(HighestIndex, Id.GetIndex());
    }
    std::vector<JPH::BodyID> Taken;
    bool NeverUsed = false;
    while (!NeverUsed) {
        const JPH::Body* const Body = Sim.JoltSystem.GetBodyInterface().CreateBody(PlaceholderBody(Sim));
        if (Body == nullptr) {
            break;
        }
        const JPH::BodyID Id = Body->GetID();
        HighestIndex = std::max(HighestIndex, Id.GetIndex());
        NeverUsed = Id.GetSequenceNumber() == 1 && Id.GetIndex() == HighestIndex &&
            Sim.JoltSystem.GetNumBodies() == HighestIndex + 1;
        Taken.emplace_back(Id.GetIndex(), static_cast<JPH::uint8>(Id.GetSequenceNumber() - 1));
    }
    return Taken;
}

void GiveBackBodyIds(JoltSimulationState& Sim, std::span<const JPH::BodyID> Taken, std::span<const JPH::BodyID> Order) {
    JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    for (const JPH::BodyID Id : Taken | std::views::reverse) {
        Bodies.DestroyBody(JPH::BodyID(Id.GetIndex(), static_cast<JPH::uint8>(Id.GetSequenceNumber() + 1)));
    }
    // The last id freed is the first given out.
    for (const JPH::BodyID Id : Order) {
        const JPH::Body* const Body = Bodies.CreateBodyWithID(Id, PlaceholderBody(Sim));
        PLANA_VERIFY(Body != nullptr, "A free body id could not be taken");
    }
    for (const JPH::BodyID Id : Order | std::views::reverse) {
        Bodies.DestroyBody(Id);
    }
}

void RestoreFreeBodyIds(JoltSimulationState& Sim, std::span<const JPH::BodyID> Saved) {
    const std::vector<JPH::BodyID> Taken = TakeFreeBodyIds(Sim);
    std::set<u32> UsedSince;
    for (const JPH::BodyID Id : Taken) {
        UsedSince.insert(Id.GetIndex());
    }
    std::vector<JPH::BodyID> Order(Saved.begin(), Saved.end());
    for (const JPH::BodyID Id : Saved) {
        UsedSince.erase(Id.GetIndex());
    }
    for (const u32 Index : UsedSince) {
        Order.emplace_back(Index, JPH::uint8{0});
    }
    GiveBackBodyIds(Sim, Taken, Order);
}

void PutCharacterBack(
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Live,
    const PhysicsSnapshot::Data::Character& Saved
) {
    JPH::CharacterVirtual& Character = *Live.Character;
    if (Character.GetShape() != Saved.Shape.GetPtr()) {
        Character.SetShape(
            Saved.Shape.GetPtr(),
            FLT_MAX,
            JPH::BroadPhaseLayerFilter{},
            JPH::ObjectLayerFilter{},
            JPH::BodyFilter{},
            JPH::ShapeFilter{},
            *Sim.TempAllocator
        );
    }
    if (Saved.InnerShape != nullptr &&
        Sim.JoltSystem.GetBodyInterface().GetShape(Character.GetInnerBodyID()) != Saved.InnerShape) {
        Character.SetInnerBodyShape(Saved.InnerShape.GetPtr());
    }
    JPH::StateRecorderImpl Stream;
    Stream.WriteBytes(Saved.JoltState.data(), Saved.JoltState.size());
    Stream.Rewind();
    Character.RestoreState(Stream);

    JPH::Ref<JPH::CharacterVirtual> Kept = Live.Character;
    Live = Saved.Record;
    Live.Character = std::move(Kept);
}

}  // namespace

core::Result<PhysicsSnapshot> PhysicsWorld::CaptureSnapshot() const {
    if (!IsInitialized()) {
        return core::Fail(core::ErrorCode::Refused, "physics is not running");
    }
    JoltSimulationState& Sim = *Impl->Sim;
    if (!Sim.RagdollsByEntity.empty() || !Sim.StartedRagdolls.empty()) {
        return core::Fail(core::ErrorCode::Refused, "a ragdoll is simulated; its bodies can't be made again");
    }
    PhysicsSnapshot Snapshot;
    Snapshot.Saved = std::make_unique<PhysicsSnapshot::Data>();
    PhysicsSnapshot::Data& Saved = *Snapshot.Saved;
    const JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterfaceNoLock();
    Saved.Bodies = Sim.BodiesByEntity;
    for (const auto& [Entity, Record] : Sim.BodiesByEntity) {
        Saved.BodyShapes.emplace(Entity, Bodies.GetShape(Record.BodyId));
    }
    for (const auto& [Entity, Record] : Sim.CharactersByEntity) {
        PhysicsSnapshot::Data::Character Character{.Record = *Record, .Shape = Record->Character->GetShape()};
        Character.Record.Character = nullptr;
        if (const JPH::BodyID Inner = Record->Character->GetInnerBodyID(); !Inner.IsInvalid()) {
            Character.InnerShape = Bodies.GetShape(Inner);
        }
        Character.JoltId = Record->Character->GetID();
        Character.InnerBodyId = Record->Character->GetInnerBodyID();
        JPH::StateRecorderImpl Stream;
        Record->Character->SaveState(Stream);
        Character.JoltState = Stream.GetData();
        Saved.Characters.emplace(Entity, std::move(Character));
    }
    for (const JPH::CharacterVirtual* const Character : Sim.CharacterVsCharacter.mCharacters) {
        Saved.CharactersInMeetingOrder.push_back(world::EntityId::Unpack64(Character->GetUserData()));
    }
    JPH::StateRecorderImpl Stream;
    Sim.JoltSystem.SaveState(Stream);
    Saved.JoltState = Stream.GetData();
    Saved.FreeBodyIds = TakeFreeBodyIds(Sim);
    GiveBackBodyIds(Sim, Saved.FreeBodyIds, Saved.FreeBodyIds);
    Saved.LastContacts = Sim.LastContacts;
    Saved.StepsExecuted = Sim.StepsExecuted;
    Saved.TickDeltaSec = Sim.TickDeltaSec;
    Saved.NextCharacterId = Sim.NextCharacterId;
    Saved.NextRagdollGroupId = Sim.NextRagdollGroupId;
    return Snapshot;
}

core::Result<void> PhysicsWorld::RestoreSnapshot(const PhysicsSnapshot& Snapshot) {
    if (!IsInitialized() || Snapshot.Saved == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "physics is not running or the snapshot is empty");
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const PhysicsSnapshot::Data& Saved = *Snapshot.Saved;
    DestroyAllTrackedRagdolls(Sim);
    Sim.StartedRagdolls.clear();
    DropChangedCharacters(Sim, Saved);
    if (core::Result<void> Matched = MatchBodies(Sim, Saved); !Matched) {
        return Matched;
    }
    if (core::Result<void> Made = MakeMissingCharacters(Sim, Saved); !Made) {
        return Made;
    }
    for (const auto& [Entity, Record] : Saved.Bodies) {
        Sim.BodiesByEntity.insert_or_assign(Entity, Record);
    }
    JPH::StateRecorderImpl Stream;
    Stream.WriteBytes(Saved.JoltState.data(), Saved.JoltState.size());
    Stream.Rewind();
    if (!Sim.JoltSystem.RestoreState(Stream)) {
        return core::Fail(core::ErrorCode::Refused, "Jolt refused the saved state: its bodies differ");
    }
    for (auto& [Entity, Record] : Sim.CharactersByEntity) {
        PutCharacterBack(Sim, *Record, Saved.Characters.at(Entity));
    }
    Sim.CharacterVsCharacter.mCharacters.clear();
    for (const world::EntityId Entity : Saved.CharactersInMeetingOrder) {
        Sim.CharacterVsCharacter.Add(Sim.CharactersByEntity.at(Entity)->Character.GetPtr());
    }
    RestoreFreeBodyIds(Sim, Saved.FreeBodyIds);
    Sim.ContactCollector.ClearPending();
    Sim.LastContacts = Saved.LastContacts;
    Sim.StepsExecuted = Saved.StepsExecuted;
    Sim.TickDeltaSec = Saved.TickDeltaSec;
    Sim.NextCharacterId = Saved.NextCharacterId;
    Sim.NextRagdollGroupId = Saved.NextRagdollGroupId;
    return {};
}

}  // namespace plana::physics
