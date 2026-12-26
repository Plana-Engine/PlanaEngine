#include "plana/games/showcase/ViewCamera.h"

#include <cmath>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

using ChooseViewWorld = gameplay::
    GameWorld<world::Reads<gameplay::UiActionMessage, ViewCameraComponent>, world::Writes<ViewCameraResource>>;
using FilmViewWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime>,
    world::Writes<
        ViewCameraResource,
        ViewCameraComponent,
        world::TransformComponent,
        world::ProjectionComponent,
        world::DepthOfFieldComponent>,
    world::Sends<gameplay::OpenScreenRequest>>;

void ChooseView(ChooseViewWorld& World) {
    const world::EntityId Camera = World.Find<ViewCameraComponent>();
    if (!Camera.IsValid()) {
        return;
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == ChooseViewAction && Message.Item &&
            *Message.Item < World.Get<ViewCameraComponent>(Camera).Views.size()) {
            World.GetResource<ViewCameraResource>().View = *Message.Item;
        }
    }
}

void FilmView(FilmViewWorld& World) {
    ViewCameraResource& Shown = World.GetResource<ViewCameraResource>();
    const world::EntityId Camera = World.Find<
        ViewCameraComponent,
        world::TransformComponent,
        world::ProjectionComponent,
        world::DepthOfFieldComponent>();
    if (!Camera.IsValid() || Shown.View >= World.Get<ViewCameraComponent>(Camera).Views.size()) {
        return;
    }
    ViewCameraComponent& Film = World.Get<ViewCameraComponent>(Camera);
    Shown.Views.clear();
    for (const CameraView& View : Film.Views) {
        Shown.Views.push_back(
            CameraViewItem{
                .NameKey = std::format("camera_view.{}", View.Name.GetText()),
                .Current = Shown.Views.size() == Shown.View,
            }
        );
    }
    const CameraView& View = Film.Views[Shown.View];
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    const f32 Ratio = Film.Placed ? 1.0f - std::exp(-Film.FollowPerSec * DeltaSec) : 1.0f;
    if (!Film.Placed) {
        World.SendRequest(gameplay::OpenScreenRequest{.Path = Film.Screen});
        Film.Placed = true;
    }
    Film.Eye += (Shown.Origin + View.Eye - Film.Eye) * Ratio;
    Film.LookAt += (Shown.Origin + View.LookAt - Film.LookAt) * Ratio;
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

const core::TypeDescriptor& CameraView::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraView>("Showcase: a place the camera films from")
            .Field("Name", &CameraView::Name)
            .Describe("Its text is the key camera_view.<Name>")
            .Field("Eye", &CameraView::Eye)
            .Describe("From the origin that the level sets")
            .Field("LookAt", &CameraView::LookAt)
            .Field("FovY", &CameraView::FovY)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ViewCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ViewCameraComponent>("Showcase: films a level from one of its views and opens the screen")
            .Requires<world::CameraComponent>()
            .Field("Screen", &ViewCameraComponent::Screen)
            .Field("Views", &ViewCameraComponent::Views)
            .Field("FollowPerSec", &ViewCameraComponent::FollowPerSec)
            .Field("Placed", &ViewCameraComponent::Placed)
            .Transient()
            .Field("Eye", &ViewCameraComponent::Eye)
            .Transient()
            .Field("LookAt", &ViewCameraComponent::LookAt)
            .Transient()
            .Field("FovY", &ViewCameraComponent::FovY)
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CameraViewItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CameraViewItem>("Showcase: a view to pick")
                                                       .Field("NameKey", &CameraViewItem::NameKey)
                                                       .Field("Current", &CameraViewItem::Current)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& ViewCameraResource::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ViewCameraResource>("Showcase: the chosen view")
                                                       .Field("View", &ViewCameraResource::View)
                                                       .ReadOnlyNotSaved()
                                                       .Field("Origin", &ViewCameraResource::Origin)
                                                       .Describe("What the views are measured from")
                                                       .ReadOnlyNotSaved()
                                                       .Field("Views", &ViewCameraResource::Views)
                                                       .ReadOnlyNotSaved()
                                                       .Build();
    return Descriptor;
}

void RegisterViewCameraComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ViewCameraComponent>();
    Components.RegisterGameResource<ViewCameraResource>();
    Components.RegisterUiAction(ChooseViewAction.GetText());
}

void RegisterViewCameraSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_view", .Stage = world::SystemStage::Gameplay}, ChooseView);
    Systems.Add(
        {.Name = "showcase.film_view",
         .Stage = world::SystemStage::Gameplay,
         .After = {"gameplay.camera_rig", "showcase.choose_unit"}},
        FilmView
    );
}

}  // namespace plana::games::showcase
