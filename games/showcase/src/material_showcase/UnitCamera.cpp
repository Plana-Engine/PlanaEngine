#include "plana/games/showcase/material_showcase/UnitCamera.h"

#include <cmath>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/games/showcase/material_showcase/AgedUnits.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

using FilmUnitWorld = gameplay::GameWorld<
    world::Reads<AgedUnitComponent, AgedUnitsResource, world::FixedTime>,
    world::Writes<
        UnitCameraComponent,
        world::TransformComponent,
        world::ProjectionComponent,
        world::DepthOfFieldComponent>,
    world::Sends<gameplay::OpenScreenRequest>>;

[[nodiscard]] core::Vec3 PlaceOfUnit(FilmUnitWorld& World, u32 Order) {
    core::Vec3 Place{0.0f, 0.0f, 0.0f};
    World.Each<AgedUnitComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/, const AgedUnitComponent& Unit, const world::TransformComponent& Transform) {
            Place = Unit.Order == Order ? Transform.Position.ToCameraRelative({}) : Place;
        }
    );
    return Place;
}

void FilmUnit(FilmUnitWorld& World) {
    const AgedUnitsResource& Shown = World.GetResource<AgedUnitsResource>();
    const world::EntityId Camera = World.Find<
        UnitCameraComponent,
        world::TransformComponent,
        world::ProjectionComponent,
        world::DepthOfFieldComponent>();
    if (!Camera.IsValid() || Shown.View >= World.Get<UnitCameraComponent>(Camera).Views.size()) {
        return;
    }
    UnitCameraComponent& Film = World.Get<UnitCameraComponent>(Camera);
    const UnitView& View = Film.Views[Shown.View];
    const core::Vec3 Origin = Shown.ShowsRow ? core::Vec3{0.0f, 0.0f, 0.0f} : PlaceOfUnit(World, Shown.Unit);
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    const f32 Ratio = Film.Placed ? 1.0f - std::exp(-Film.FollowPerSec * DeltaSec) : 1.0f;
    if (!Film.Placed) {
        World.SendRequest(gameplay::OpenScreenRequest{.Path = Film.Screen});
        Film.Placed = true;
    }
    Film.Eye += (Origin + View.Eye - Film.Eye) * Ratio;
    Film.LookAt += (Origin + View.LookAt - Film.LookAt) * Ratio;
    Film.FovY = Film.FovY + (View.FovY - Film.FovY) * Ratio;
    const core::Vec3 Sight = Film.LookAt - Film.Eye;
    world::TransformComponent Place = World.Get<world::TransformComponent>(Camera);
    Place.Position = core::WorldPosition64{}.Translated(Film.Eye);
    Place.Rotation = glm::quatLookAt(glm::normalize(Sight), core::Axis::Up);
    World.Set(Camera, Place);
    World.Get<world::ProjectionComponent>(Camera).FovYDeg = Film.FovY;
    World.Get<world::DepthOfFieldComponent>(Camera).FocusDistanceM = glm::length(Sight);
}

}  // namespace

const core::TypeDescriptor& UnitView::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UnitView>("Material showcase: where the camera stands, seen from the unit")
            .Field("Name", &UnitView::Name)
            .Describe("Its text is the key unit_view.<Name>")
            .Field("Eye", &UnitView::Eye)
            .Field("LookAt", &UnitView::LookAt)
            .Field("FovY", &UnitView::FovY)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& UnitCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UnitCameraComponent>("Material showcase: films the row or one unit and opens the screen")
            .Requires<world::CameraComponent>()
            .Field("Screen", &UnitCameraComponent::Screen)
            .Field("Views", &UnitCameraComponent::Views)
            .Describe("The first one shows the whole row and stands in the world")
            .Field("FollowPerSec", &UnitCameraComponent::FollowPerSec)
            .Field("Placed", &UnitCameraComponent::Placed)
            .Transient()
            .Field("Eye", &UnitCameraComponent::Eye)
            .Transient()
            .Field("LookAt", &UnitCameraComponent::LookAt)
            .Transient()
            .Field("FovY", &UnitCameraComponent::FovY)
            .Transient()
            .Build();
    return Descriptor;
}

void RegisterUnitCameraComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<UnitCameraComponent>();
}

void RegisterUnitCameraSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.film_unit",
         .Stage = world::SystemStage::Gameplay,
         .After = {"gameplay.camera_rig", "showcase.choose_unit"}},
        FilmUnit
    );
}

}  // namespace plana::games::showcase
