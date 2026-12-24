#include "plana/games/showcase/ui_showcase/Scan.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId ScanPage = "scan"_id;
constexpr core::StringId HitAction = "ui_showcase.take_hit"_id;
constexpr core::StringId HitKey = "take_hit"_id;
// The compass tape in content/ui/ui_showcase/scan.ui.json has this many pixels for each degree.
constexpr f32 TapePixelsPerDeg = 8.0f;
constexpr f32 FrameHeightPixels = 1080.0f;

using UpdateScanWorld = gameplay::GameWorld<
    world::Reads<
        gameplay::UiActionMessage,
        gameplay::PlayerComponent,
        gameplay::PlayerInputs,
        UiPagesResource,
        ScanTargetComponent,
        world::ProjectionComponent,
        world::FixedTime>,
    world::Writes<ScanResource, ScanViewComponent, world::TransformComponent>>;

struct ScanInput {
    f32 Turn = 0.0f;
    u32 Hits = 0;
};

ScanInput ReadInput(UpdateScanWorld& World) {
    ScanInput Read;
    const gameplay::PlayerInputs& Inputs = World.GetResource<gameplay::PlayerInputs>();
    World.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        const platform::ResolvedInputActions& Input = Inputs.ForPlayer(Player);
        Read.Turn += Input.MoveVector.x;
        Read.Hits += Input.WasActionPressed(HitKey) ? 1u : 0u;
    });
    Read.Hits += static_cast<u32>(std::ranges::count(
        World.ReadMessages<gameplay::UiActionMessage>(),
        HitAction,
        &gameplay::UiActionMessage::Action
    ));
    return Read;
}

void TurnView(ScanViewComponent& View, f32 Turn, f32 DeltaSec) {
    const f32 Yaw = View.Yaw.Value - (Turn * View.TurnDegPerSec * DeltaSec);
    View.Yaw = core::Degrees{
        std::clamp(Yaw, View.MiddleYaw.Value - View.Reach.Value, View.MiddleYaw.Value + View.Reach.Value)
    };
}

[[nodiscard]] core::Quat RotationOf(const ScanViewComponent& View) {
    return glm::angleAxis(core::ToRadians(View.Yaw).Value, core::Axis::Up) *
        glm::angleAxis(core::ToRadians(View.Pitch).Value, core::Axis::Right);
}

struct NamedTarget {
    ScanTargetItem Item;
    core::StringId Kind;
    f32 OffDeg = 0.0f;
};

NamedTarget MeasureTarget(
    const ScanTargetComponent& Target,
    const world::TransformComponent& Place,
    const world::TransformComponent& Eye,
    core::Degrees FovY
) {
    const core::WorldPosition64 Middle = Place.Position.Translated(core::Axis::Up * Target.HeightM);
    const core::Vec3 Offset{Middle.OffsetFrom(Eye.Position)};
    const f32 DistanceM = glm::length(Offset);
    const core::Vec3 Direction = core::SafeNormalize(Offset, core::Axis::Forward);
    const f32 Cosine = std::clamp(glm::dot(Direction, Eye.GetForward()), -1.0f, 1.0f);
    const f32 ViewHeightM = 2.0f * DistanceM * std::tan(core::ToRadians(FovY).Value * 0.5f);
    const f32 FramePixels = ViewHeightM > 0.0f ? Target.SizeM / ViewHeightM * FrameHeightPixels : 0.0f;
    return NamedTarget{
        .Item =
            ScanTargetItem{
                .NameKey = std::format("item.{}", Target.Kind.GetText()),
                .Distance = std::format("{:.2f}", DistanceM),
                .Position = Middle,
                .FrameSize = std::format("{:.0f}px", FramePixels),
                .FrameOffset = std::format("{:.0f}px", FramePixels * -0.5f),
            },
        .Kind = Target.Kind,
        .OffDeg = core::ToDegrees(core::Radians{std::acos(Cosine)}).Value,
    };
}

void LockNearest(ScanResource& Scan, std::vector<NamedTarget>& Targets, const ScanViewComponent& View, f32 DeltaSec) {
    const auto Nearest = std::ranges::min_element(Targets, {}, &NamedTarget::OffDeg);
    const bool Found = Nearest != Targets.end() && Nearest->OffDeg <= View.LockDeg;
    const std::string Key = Found ? Nearest->Item.NameKey : std::string();
    Scan.LockSec = Found && Key == Scan.LockKey ? std::min(Scan.LockSec + DeltaSec, View.LockSec) : 0.0f;
    Scan.LockKey = Found ? Key : Scan.LockKey;
    const f32 Part = View.LockSec > 0.0f ? Scan.LockSec / View.LockSec : 1.0f;
    Scan.Locking = Found;
    Scan.Known = Found && Part >= 1.0f;
    Scan.LockFill = std::format("{:.1f}%", 100.0f * Part);
    Scan.LockPercent = std::format("{:.0f}", 100.0f * Part);
    Scan.NoteKey = Scan.Known ? std::format("item.{}.note", Nearest->Kind.GetText()) : "scan.reading";
    if (Found) {
        Nearest->Item.Locked = true;
    }
}

void ShowShield(ScanResource& Scan, const ScanViewComponent& View, u32 Hits, f32 DeltaSec) {
    const f32 Damage = View.HitDamage * static_cast<f32>(Hits);
    Scan.Shield = std::clamp(Scan.Shield + (View.RepairPerSec * DeltaSec) - Damage, 0.0f, 1.0f);
    Scan.Hits += Hits;
    Scan.ShieldFill = std::format("{:.1f}%", 100.0f * Scan.Shield);
    Scan.ShieldPercent = std::format("{:.0f}", 100.0f * Scan.Shield);
    Scan.ShieldLow = Scan.Shield <= View.LowShield;
}

void UpdateScan(UpdateScanWorld& World) {
    ScanResource& Scan = World.GetResource<ScanResource>();
    const world::EntityId Camera =
        World.Find<ScanViewComponent, world::TransformComponent, world::ProjectionComponent>();
    if (World.GetResource<UiPagesResource>().Title != ScanPage || !Camera.IsValid()) {
        return;
    }
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    const ScanInput Input = ReadInput(World);
    ScanViewComponent& View = World.Get<ScanViewComponent>(Camera);
    TurnView(View, Input.Turn, DeltaSec);
    world::TransformComponent Eye = World.Get<world::TransformComponent>(Camera);
    Eye.Rotation = RotationOf(View);
    World.Set(Camera, Eye);
    const core::Degrees FovY = World.Get<world::ProjectionComponent>(Camera).FovYDeg;
    std::vector<NamedTarget> Targets;
    World.Each<ScanTargetComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/, const ScanTargetComponent& Target, const world::TransformComponent& Place) {
            Targets.push_back(MeasureTarget(Target, Place, Eye, FovY));
        }
    );
    std::ranges::sort(Targets, {}, [](const NamedTarget& Target) {
        return Target.Kind.GetText();
    });
    LockNearest(Scan, Targets, View, DeltaSec);
    Scan.Targets.clear();
    for (NamedTarget& Target : Targets) {
        Scan.Targets.push_back(std::move(Target.Item));
    }
    ShowShield(Scan, View, Input.Hits, DeltaSec);
    const f32 Heading = std::fmod(360.0f - View.Yaw.Value, 360.0f);
    Scan.Heading = std::format("{:03.0f}", Heading);
    Scan.TapeOffset = core::Vec2{View.Yaw.Value * TapePixelsPerDeg, 0.0f};
}

}  // namespace

const core::TypeDescriptor& ScanTargetComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScanTargetComponent>("UI showcase: a thing the scanner names")
            .Requires<world::TransformComponent>()
            .Field("Kind", &ScanTargetComponent::Kind)
            .Describe("Its text is the key item.<Kind>")
            .Field("HeightM", &ScanTargetComponent::HeightM)
            .Describe("Of its middle over its origin")
            .Field("SizeM", &ScanTargetComponent::SizeM)
            .Describe("How large the frame around it is")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ScanViewComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScanViewComponent>("UI showcase: a camera that looks around for the scanner")
            .Requires<world::CameraComponent>()
            .Field("MiddleYaw", &ScanViewComponent::MiddleYaw)
            .Field("Reach", &ScanViewComponent::Reach)
            .Describe("How far it turns to each side")
            .Field("TurnDegPerSec", &ScanViewComponent::TurnDegPerSec)
            .Field("Yaw", &ScanViewComponent::Yaw)
            .Field("Pitch", &ScanViewComponent::Pitch)
            .Field("LockDeg", &ScanViewComponent::LockDeg)
            .Describe("How near the middle a thing must be to be locked")
            .Field("LockSec", &ScanViewComponent::LockSec)
            .Field("HitDamage", &ScanViewComponent::HitDamage)
            .Describe("Of a full shield")
            .Field("RepairPerSec", &ScanViewComponent::RepairPerSec)
            .Field("LowShield", &ScanViewComponent::LowShield)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ScanTargetItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScanTargetItem>("UI showcase: a thing the scanner names, as the screen shows it")
            .Field("NameKey", &ScanTargetItem::NameKey)
            .Field("Distance", &ScanTargetItem::Distance)
            .Field("Position", &ScanTargetItem::Position)
            .Field("FrameSize", &ScanTargetItem::FrameSize)
            .Describe("A Node length")
            .Field("FrameOffset", &ScanTargetItem::FrameOffset)
            .Describe("Half of it, to the left and up")
            .Field("Locked", &ScanTargetItem::Locked)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ScanResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScanResource>("UI showcase: what the scanner shows")
            .Field("Targets", &ScanResource::Targets)
            .ReadOnlyNotSaved()
            .Field("LockSec", &ScanResource::LockSec)
            .ReadOnlyNotSaved()
            .Field("LockKey", &ScanResource::LockKey)
            .ReadOnlyNotSaved()
            .Field("NoteKey", &ScanResource::NoteKey)
            .ReadOnlyNotSaved()
            .Field("LockFill", &ScanResource::LockFill)
            .ReadOnlyNotSaved()
            .Field("LockPercent", &ScanResource::LockPercent)
            .ReadOnlyNotSaved()
            .Field("Locking", &ScanResource::Locking)
            .ReadOnlyNotSaved()
            .Field("Known", &ScanResource::Known)
            .ReadOnlyNotSaved()
            .Field("Heading", &ScanResource::Heading)
            .ReadOnlyNotSaved()
            .Field("TapeOffset", &ScanResource::TapeOffset)
            .ReadOnlyNotSaved()
            .Field("Shield", &ScanResource::Shield)
            .ReadOnlyNotSaved()
            .Field("ShieldFill", &ScanResource::ShieldFill)
            .ReadOnlyNotSaved()
            .Field("ShieldPercent", &ScanResource::ShieldPercent)
            .ReadOnlyNotSaved()
            .Field("ShieldLow", &ScanResource::ShieldLow)
            .ReadOnlyNotSaved()
            .Field("Hits", &ScanResource::Hits)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterScanComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ScanTargetComponent>();
    Components.RegisterComponent<ScanViewComponent>();
    Components.RegisterGameResource<ScanResource>();
    Components.RegisterUiAction(HitAction.GetText());
}

void RegisterScanSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_scan",
         .Stage = world::SystemStage::Gameplay,
         .After = {"showcase.turn_page", "gameplay.camera_rig"}},
        UpdateScan
    );
}

}  // namespace plana::games::showcase
