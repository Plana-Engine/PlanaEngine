#pragma once

#include <map>
#include <span>
#include <unordered_map>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/net/NetConnection.h"
#include "plana/net/ReplicatedTypes.h"
#include "plana/net/ReplicationReceiver.h"
#include "plana/net/ReplicationSender.h"
#include "plana/net/SharedItem.h"
#include "plana/world/World.h"

namespace plana::net {

// Keeps the replicated entities and game resources of one scene the same on every machine. The host tells everyone
// about all of them. The machine that owns an entity decides its FieldDecider::Owner fields: it tells the host, which
// passes them on. A machine that joined knows only the host.
class WorldReplication {
public:
    // SceneSerial tells the packets of this scene from those of the scenes before it.
    WorldReplication(const world::World& Source, u32 InSceneSerial);
    ~WorldReplication() = default;
    WorldReplication(const WorldReplication&) = delete;
    WorldReplication& operator=(const WorldReplication&) = delete;

    [[nodiscard]] const ReplicatedTypes& GetTypes() const noexcept {
        return Types;
    }

    // Peer numbers are never used twice. On a machine that joined, the only peer is world::HostPeer.
    void AddPeer(u32 Peer);
    void RemovePeer(u32 Peer);
    [[nodiscard]] bool HasPeer(u32 Peer) const noexcept {
        return Peers.contains(Peer);
    }

    // At any time, also while no tick runs. False means the peer does not speak the same protocol.
    [[nodiscard]] bool Receive(u32 Peer, const ReceivedState& State);
    void NoteDelivery(u32 Peer, const StateDelivery& Delivery);

    // At the start of a tick, before any system.
    void ApplyReceived(world::World& Target);

    // At the end of every tick, before Collect and before anything is drawn: the rules of the game ran here too, so
    // what they wrote into a value that another machine decides is undone.
    void RestoreDecisions(world::World& Target);

    // After a tick: Collect once, then SendTo for each peer.
    void Collect(const world::World& Source);
    void SendTo(u32 Peer, u64 Tick, NetConnection& Connection);

    // A machine that enters a running game tells the host which entities its scene file made, and removes those that
    // the host answers with.
    [[nodiscard]] static std::vector<core::Uuid> ListReplicated(const world::World& Source);
    [[nodiscard]] static std::vector<core::Uuid> FindMissing(
        const world::World& Source,
        std::span<const core::Uuid> Entities
    );

private:
    struct PeerLink {
        ReplicationSender Sender;
        ReplicationReceiver Receiver;
    };

    [[nodiscard]] SharedItem* FindItem(const core::Uuid& Id) noexcept;
    SharedItem& AddItem(const world::World& Source, world::EntityId Entity, const core::Uuid& Id);
    void RemoveItem(const core::Uuid& Id, bool EntityIsGone);
    [[nodiscard]] FieldBits WriteFarewell(const SharedItem& Item);
    void CollectEntity(const world::World& Source, world::EntityId Entity, u32 OwnerPeer);
    void CollectResources(const world::World& Source);
    void ReadFields(world::EntityId Entity, SharedItem& Item, bool WithOwnerFields);
    void HandOver(world::EntityId Entity, SharedItem& Item, u32 OwnerPeer, u32 Epoch);
    void SetField(SharedItem& Item, u32 Index, std::span<const u8> Bytes, usize BitCount);

    enum class OwnerFields : u8 {
        Taken,
        Dropped,
    };

    // Despawns the entity of an item that is leaving, once its last values were shown for a tick.
    [[nodiscard]] static bool IsGoneNow(world::World& Target, ReceivedItem& Item);
    // False once the peer has nothing more to say about the item.
    [[nodiscard]] bool ApplyItem(world::World& Target, u32 PeerNumber, const PeerLink& From, ReceivedItem& Item);
    [[nodiscard]] world::EntityId FindOrMake(world::World& Target, ReceivedItem& Item);
    void ApplyOwner(world::World& Target, world::EntityId Entity, ReceivedItem& Item);
    void PassOn(const ReceivedItem& Item, SharedItem& Shared);
    [[nodiscard]] bool IsOfRemovedComponent(const ReceivedItem& Item, u32 Index) const;
    [[nodiscard]] bool DiffersHere(const world::World& Target, world::EntityId Entity, const ReceivedField& Field);
    [[nodiscard]] bool HoldsValue(const void* Instance, const ReceivedField& Field);
    void ApplyFields(world::World& Target, world::EntityId Entity, ReceivedItem& Item, OwnerFields FromOwner);
    void ApplyValues(world::World& Target, world::EntityId Entity, std::vector<ReceivedField*>& Values);
    void ApplyComponent(
        world::World& Target,
        world::EntityId Entity,
        const world::IComponentPool& Pool,
        std::span<ReceivedField* const> Values
    ) const;
    void ApplyResources(world::World& Target, ReceivedItem& Item);
    void ApplyTrack(world::World& Target, world::EntityId Entity, f64 PlaybackTick, ReceivedItem& Item) const;

    ReplicatedTypes Types;
    u32 SceneSerial = 0;
    u32 LocalPeer = 0;
    std::map<u32, SharedItem> Items;
    std::unordered_map<core::Uuid, u32, core::UuidHasher> NetIds;
    u32 NextNetId = 1;
    // On a machine that joined: the entities the host handed to it, with the number of the hand-over.
    std::unordered_map<core::Uuid, u32, core::UuidHasher> HandedOver;
    std::map<u32, PeerLink> Peers;
    // Of the entities that were despawned here since the last Collect.
    std::vector<world::LastValues> Ended;
    core::BitWriter Scratch;
};

}  // namespace plana::net
