#include "plana/games/showcase/ui_showcase/RosterStage.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "plana/anim/AnimationComponents.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/ui_showcase/Roster.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

using FilmHeroWorld = gameplay::GameWorld<
    world::Reads<HeroComponent, RosterResource, world::FixedTime>,
    world::Writes<RosterCameraComponent, world::TransformComponent, world::DepthOfFieldComponent>>;
using ActHeroWorld = gameplay::GameWorld<
    world::Reads<HeroComponent, HeroFaceComponent, RosterResource, world::FixedTime>,
    world::Writes<world::TransformComponent, anim::ExpressionComponent>>;

using GreetHeroWorld = gameplay::GameWorld<
    world::Reads<HeroComponent, RosterResource>,
    world::Writes<HeroGreetingComponent>,
    world::Sends<anim::AnimationActionRequest>>;

[[nodiscard]] f32 FollowRatio(f32 PerSec, f32 DeltaSec) {
    return 1.0f - std::exp(-PerSec * DeltaSec);
}

[[nodiscard]] world::EntityId FindHero(FilmHeroWorld& World, u32 Order) {
    world::EntityId Found{};
    World.Each<HeroComponent, world::TransformComponent>(
        [&](world::EntityId Entity, const HeroComponent& Hero, const world::TransformComponent& /*Place*/) {
            Found = Hero.Order == Order ? Entity : Found;
        }
    );
    return Found;
}

// Cuts to a new hero and arrives from a little further away; a new tab moves the camera on the same stage.
void FilmHero(FilmHeroWorld& World) {
    const RosterResource& Shown = World.GetResource<RosterResource>();
    const world::EntityId Hero = FindHero(World, Shown.Hero);
    const world::EntityId Camera =
        World.Find<RosterCameraComponent, world::TransformComponent, world::DepthOfFieldComponent>();
    if (!Hero.IsValid() || !Camera.IsValid()) {
        return;
    }
    RosterCameraComponent& Film = World.Get<RosterCameraComponent>(Camera);
    const auto View = std::ranges::find(Film.Views, Shown.TabName, &RosterView::Tab);
    if (View == Film.Views.end()) {
        return;
    }
    if (!Film.Placed || Film.HeroChanges != Shown.HeroChanges) {
        Film.LookAt = View->LookAt;
        Film.Eye = View->LookAt + ((View->Eye - View->LookAt) * Film.ArriveScale);
        Film.HeroChanges = Shown.HeroChanges;
        Film.Placed = true;
    }
    const f32 Ratio = FollowRatio(Film.FollowPerSec, World.GetResource<world::FixedTime>().DeltaSec);
    Film.Eye += (View->Eye - Film.Eye) * Ratio;
    Film.LookAt += (View->LookAt - Film.LookAt) * Ratio;
    const core::Vec3 Sight = Film.LookAt - Film.Eye;
    world::TransformComponent Eye = World.Get<world::TransformComponent>(Camera);
    Eye.Position = World.Get<world::TransformComponent>(Hero).Position.Translated(Film.Eye);
    Eye.Rotation = glm::quatLookAt(glm::normalize(Sight), core::Axis::Up);
    World.Set(Camera, Eye);
    World.Get<world::DepthOfFieldComponent>(Camera).FocusDistanceM = glm::length(Sight);
}

struct Face {
    f32 Happy = 0.0f;
    f32 Relaxed = 0.0f;
    f32 Sad = 0.0f;
    f32 Surprised = 0.0f;
    f32 Mouth = 0.0f;
};

[[nodiscard]] Face FaceFor(const HeroComponent& Hero, const HeroFaceComponent& Acting, const RosterResource& Shown) {
    if (Hero.Order != Shown.Hero || !Shown.ShowsRecord || Shown.Line >= Hero.Lines.size()) {
        return Face{.Relaxed = Acting.Smile};
    }
    const HeroLine& Line = Hero.Lines[Shown.Line];
    const f32 Wave = std::abs(std::sin(std::numbers::pi_v<f32> * Acting.MouthPerSec * Shown.LineSec));
    return Face{
        .Happy = Line.Happy,
        .Relaxed = Line.Relaxed,
        .Sad = Line.Sad,
        .Surprised = Line.Surprised,
        .Mouth = Shown.Speaking ? Acting.MouthOpen * Wave : 0.0f,
    };
}

struct TurnedHero {
    world::EntityId Entity{};
    world::TransformComponent Place{};
};

void ActHero(ActHeroWorld& World) {
    const RosterResource& Shown = World.GetResource<RosterResource>();
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    std::vector<TurnedHero> Turned;
    World.Each<HeroComponent, HeroFaceComponent, world::TransformComponent, anim::ExpressionComponent>(
        [&](world::EntityId Entity,
            const HeroComponent& Hero,
            const HeroFaceComponent& Acting,
            const world::TransformComponent& Place,
            anim::ExpressionComponent& Expression) {
            const Face Goal = FaceFor(Hero, Acting, Shown);
            const f32 Ratio = FollowRatio(Acting.FollowPerSec, DeltaSec);
            Expression.HappyWeight += (Goal.Happy - Expression.HappyWeight) * Ratio;
            Expression.RelaxedWeight += (Goal.Relaxed - Expression.RelaxedWeight) * Ratio;
            Expression.SadWeight += (Goal.Sad - Expression.SadWeight) * Ratio;
            Expression.SurprisedWeight += (Goal.Surprised - Expression.SurprisedWeight) * Ratio;
            Expression.AaWeight = Goal.Mouth;
            const core::Degrees Turn = Hero.Order == Shown.Hero ? Shown.Turn : core::Degrees{};
            const core::Quat Facing = glm::angleAxis(core::ToRadians(Acting.Yaw + Turn).Value, core::Axis::Up);
            Turned.push_back(TurnedHero{.Entity = Entity, .Place = Place});
            Turned.back().Place.Rotation = glm::slerp(Place.Rotation, Facing, Ratio);
        }
    );
    for (const TurnedHero& Hero : Turned) {
        World.Set(Hero.Entity, Hero.Place);
    }
}

// Greets every time the hero steps into view: when the page opens and when another hero is chosen.
void GreetHero(GreetHeroWorld& World) {
    const RosterResource& Shown = World.GetResource<RosterResource>();
    World.Each<HeroComponent, HeroGreetingComponent>(
        [&](world::EntityId Entity, const HeroComponent& Hero, HeroGreetingComponent& Greeting) {
            const bool OnStage = Shown.Open && Hero.Order == Shown.Hero;
            if (OnStage && !Greeting.OnStage) {
                World.SendRequest(
                    anim::AnimationActionRequest{.Target = World.MakeRef(Entity), .StateName = Greeting.StateName}
                );
            }
            Greeting.OnStage = OnStage;
        }
    );
}

}  // namespace

const core::TypeDescriptor& RosterView::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterView>("UI showcase: where the camera stands for a tab, seen from the hero")
            .Field("Tab", &RosterView::Tab)
            .Field("Eye", &RosterView::Eye)
            .Field("LookAt", &RosterView::LookAt)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterCameraComponent>("UI showcase: films the hero that the character window shows")
            .Requires<world::CameraComponent>()
            .Field("Views", &RosterCameraComponent::Views)
            .Field("FollowPerSec", &RosterCameraComponent::FollowPerSec)
            .Field("ArriveScale", &RosterCameraComponent::ArriveScale)
            .Describe("How much further away the camera starts at a new hero")
            .Field("HeroChanges", &RosterCameraComponent::HeroChanges)
            .Transient()
            .Field("Placed", &RosterCameraComponent::Placed)
            .Transient()
            .Field("Eye", &RosterCameraComponent::Eye)
            .Transient()
            .Field("LookAt", &RosterCameraComponent::LookAt)
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& HeroFaceComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroFaceComponent>("UI showcase: the hero on the stage acts the voice line")
            .Requires<anim::ExpressionComponent>()
            .Field("Yaw", &HeroFaceComponent::Yaw)
            .Describe("Where the hero looks before it is turned")
            .Field("FollowPerSec", &HeroFaceComponent::FollowPerSec)
            .Field("MouthPerSec", &HeroFaceComponent::MouthPerSec)
            .Describe("How often the mouth opens while the text runs")
            .Field("MouthOpen", &HeroFaceComponent::MouthOpen)
            .Describe("How wide, 0 to 1")
            .Field("Smile", &HeroFaceComponent::Smile)
            .Describe("Relaxed weight while no line is read")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& HeroGreetingComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroGreetingComponent>("UI showcase: the hero greets when it steps into view")
            .Requires<HeroComponent>()
            .Field("StateName", &HeroGreetingComponent::StateName)
            .Describe("State of the hero's animation graph")
            .Field("OnStage", &HeroGreetingComponent::OnStage)
            .Transient()
            .Build();
    return Descriptor;
}

void RegisterRosterStageComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<RosterCameraComponent>();
    Components.RegisterComponent<HeroFaceComponent>();
    Components.RegisterComponent<HeroGreetingComponent>();
}

void RegisterRosterStageSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.act_hero",
         .Stage = world::SystemStage::Gameplay,
         .After = {"gameplay.camera_rig", "showcase.update_roster", "showcase.film_bench"}},
        ActHero
    );
    Systems.Add({.Name = "showcase.greet_hero", .Stage = world::SystemStage::Gameplay}, GreetHero);
    Systems.Add(
        {.Name = "showcase.film_hero", .Stage = world::SystemStage::Gameplay, .After = {"showcase.act_hero"}},
        FilmHero
    );
}

}  // namespace plana::games::showcase
