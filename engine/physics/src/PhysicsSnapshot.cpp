// Physics snapshots for rewinding play: the tracked bodies and characters and Jolt's own state, put back between two
// ticks so the next steps run as they did the first time.

#include <cfloat>
#include <format>
#include <map>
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
    };

    std::map<world::EntityId, TrackedBodyRecord> Bodies;
    std::map<world::EntityId, JPH::RefConst<JPH::Shape>> BodyShapes;
    std::map<world::EntityId, Character> Characters;
    std::string JoltState;
    std::vector<CollisionMessage> LastContacts;
    u64 StepsExecuted = 0;
    f32 LastFixedDeltaSec = 0.0f;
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
    return Current.BodyId == Saved.BodyId && Current.Owner == Saved.Owner && Current.MotionKind == Saved.MotionKind &&
        Current.LayerIndex == Saved.LayerIndex && Current.IsSensor == Saved.IsSensor &&
        Current.LastCollider == Saved.LastCollider && Current.LastSettings == Saved.LastSettings &&
        Current.LastScale == Saved.LastScale;
}

void RemoveBody(JoltSimulationState& Sim, const TrackedBodyRecord& Record) {
    JPH::BodyInterface& Bodies = Sim.JoltSystem.GetBodyInterface();
    Bodies.RemoveBody(Record.BodyId);
    Bodies.DestroyBody(Record.BodyId);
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
    for (const auto& [Entity, Record] : Saved.Bodies) {
        Sim.BodiesByEntity.insert_or_assign(Entity, Record);
    }
    return {};
}

void PutCharacterBack(
    JoltSimulationState& Sim,
    TrackedCharacterRecord& Live,
    const PhysicsSnapshot::Data::Character& Saved
) {
    JPH::CharacterVirtual& Character = *Live.Character;
    if (Character.GetShape() != Saved.Shape.GetPtr()) {
        (void)Character.SetShape(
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
    if (Live.RegisteredInVsCharacter != Saved.Record.RegisteredInVsCharacter) {
        if (Saved.Record.RegisteredInVsCharacter) {
            Sim.CharacterVsCharacter.Add(&Character);
        } else {
            Sim.CharacterVsCharacter.Remove(&Character);
        }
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
    const JoltSimulationState& Sim = *Impl->Sim;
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
        JPH::StateRecorderImpl Stream;
        Record->Character->SaveState(Stream);
        Character.JoltState = Stream.GetData();
        Saved.Characters.emplace(Entity, std::move(Character));
    }
    JPH::StateRecorderImpl Stream;
    Sim.JoltSystem.SaveState(Stream);
    Saved.JoltState = Stream.GetData();
    Saved.LastContacts = Sim.LastContacts;
    Saved.StepsExecuted = Sim.StepsExecuted;
    Saved.LastFixedDeltaSec = Sim.LastFixedDeltaSec;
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
    const bool SameCharacters =
        std::ranges::equal(Sim.CharactersByEntity, Saved.Characters, [](const auto& Live, const auto& Kept) {
            return Live.first == Kept.first;
        });
    if (!SameCharacters) {
        return core::Fail(core::ErrorCode::Refused, "the characters are not the ones the snapshot has");
    }
    DestroyAllTrackedRagdolls(Sim);
    Sim.StartedRagdolls.clear();
    if (core::Result<void> Matched = MatchBodies(Sim, Saved); !Matched) {
        return Matched;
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
    Sim.ContactCollector.ClearPending();
    Sim.LastContacts = Saved.LastContacts;
    Sim.StepsExecuted = Saved.StepsExecuted;
    Sim.LastFixedDeltaSec = Saved.LastFixedDeltaSec;
    Sim.NextCharacterId = Saved.NextCharacterId;
    Sim.NextRagdollGroupId = Saved.NextRagdollGroupId;
    return {};
}

}  // namespace plana::physics
