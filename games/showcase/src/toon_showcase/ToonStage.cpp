#include "plana/games/showcase/toon_showcase/ToonStage.h"

#include <cmath>
#include <format>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId ChooseLightAction = "toon_showcase.choose_light"_id;
constexpr core::StringId ChooseViewAction = "toon_showcase.choose_view"_id;
constexpr core::StringId ChooseMoodAction = "toon_showcase.choose_mood"_id;
constexpr core::StringId ChoosePoseAction = "toon_showcase.choose_pose"_id;
constexpr core::StringId ChooseCharacterAction = "toon_showcase.choose_character"_id;
constexpr core::StringId TurnLightAction = "toon_showcase.turn_light"_id;

using ChooseToonStageWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage>,
    world::Writes<ToonStageResource, ToonStageComponent>,
    world::Sends<gameplay::OpenScreenRequest>>;
using CastToonStageWorld = gameplay::GameWorld<
    world::Reads<
        gameplay::UiActionMessage,
        ToonStageComponent,
        anim::CharacterModelsResource,
        anim::SkinnedMeshComponent,
        world::TransformComponent>,
    world::Writes<ToonStageResource, world::MeshComponent>,
    world::Sends<>>;
using LightToonStageWorld = gameplay::GameWorld<
    world::Reads<ToonStageResource, ToonStageComponent>,
    world::Writes<
        world::TransformComponent,
        world::DirectionalLightComponent,
        world::EnvironmentComponent,
        world::ExposureComponent>>;
using FilmToonStageWorld = gameplay::GameWorld<
    world::Reads<ToonStageResource, world::FixedTime, anim::ExpressionComponent, anim::SkinnedMeshRuntimeComponent>,
    world::Writes<ToonStageComponent, world::TransformComponent, world::ProjectionComponent>>;
using ExpressToonStageWorld = gameplay::GameWorld<
    world::Reads<ToonStageResource, ToonStageComponent, world::FixedTime>,
    world::Writes<anim::ExpressionComponent, anim::AnimationGraphPlayerComponent, anim::SpringBoneComponent>>;

template <typename ChoiceType>
[[nodiscard]] std::vector<ToonChoiceItem> DescribeChoices(
    const std::vector<ChoiceType>& Choices,
    std::string_view KeyPrefix,
    u32 Current
) {
    std::vector<ToonChoiceItem> Items;
    Items.reserve(Choices.size());
    for (const ChoiceType& Choice : Choices) {
        Items.push_back(
            ToonChoiceItem{
                .NameKey = std::format("{}.{}", KeyPrefix, Choice.Name.GetText()),
                .Current = Items.size() == Current,
            }
        );
    }
    return Items;
}

void ChooseToonStage(ChooseToonStageWorld& World) {
    const world::EntityId Entity = World.Find<ToonStageComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    const ToonStageComponent& Stage = World.Get<ToonStageComponent>(Entity);
    ToonStageResource& Shown = World.GetResource<ToonStageResource>();
    if (!Stage.Placed) {
        World.SendRequest(gameplay::OpenScreenRequest{.Path = Stage.Screen});
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == ChooseLightAction && Message.Item && *Message.Item < Stage.Lights.size()) {
            Shown.Light = *Message.Item;
            Shown.LightTurn = 0.0f;
        } else if (Message.Action == ChooseViewAction && Message.Item && *Message.Item < Stage.Views.size()) {
            Shown.View = *Message.Item;
        } else if (Message.Action == ChooseMoodAction && Message.Item && *Message.Item < Stage.Moods.size()) {
            Shown.Mood = *Message.Item;
        } else if (Message.Action == ChoosePoseAction && Message.Item && *Message.Item < Stage.Poses.size()) {
            Shown.Pose = *Message.Item;
        } else if (Message.Action == TurnLightAction && Message.Value.Slider) {
            Shown.LightTurn = *Message.Value.Slider;
        }
    }
    Shown.Lights = DescribeChoices(Stage.Lights, "toon_light", Shown.Light);
    Shown.Views = DescribeChoices(Stage.Views, "toon_view", Shown.View);
    Shown.Moods = DescribeChoices(Stage.Moods, "toon_mood", Shown.Mood);
    Shown.Poses = DescribeChoices(Stage.Poses, "toon_pose", Shown.Pose);
}

// "game://models/toon_2a7/toon_2a7.vrm" is shown as "toon_2a7".
[[nodiscard]] std::string ModelName(const core::MeshPath& Mesh) {
    const std::string& Path = Mesh.GetPath();
    const std::string File = Path.substr(Path.rfind('/') + 1);
    return File.substr(0, File.rfind('.'));
}

void CastToonStage(CastToonStageWorld& World) {
    const world::EntityId Camera = World.Find<ToonStageComponent>();
    const world::EntityId Shown =
        World.Find<anim::SkinnedMeshComponent, world::MeshComponent, world::TransformComponent>();
    if (!Camera.IsValid() || !Shown.IsValid()) {
        return;
    }
    const std::vector<anim::CharacterModel>& Models = World.GetResource<anim::CharacterModelsResource>().Models;
    core::MeshPath Mesh = World.Get<world::MeshComponent>(Shown).MeshAssetPath;
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        const u32 Item = Message.Item.value_or(static_cast<u32>(Models.size()));
        if (Message.Action != ChooseCharacterAction || Item >= Models.size()) {
            continue;
        }
        const anim::CharacterModel& Chosen = Models[Item];
        if (Chosen.Mesh == Mesh) {
            continue;
        }
        const world::TransformComponent& Place = World.Get<world::TransformComponent>(Shown);
        World.GetCommands().Despawn(Shown);
        World.GetCommands().SpawnPrefab(
            World.Get<ToonStageComponent>(Camera).Character,
            world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation}
                .SetRootField(&world::MeshComponent::MeshAssetPath, Chosen.Mesh)
                .SetRootField(&anim::SkinnedMeshComponent::SkeletonAssetPath, Chosen.Skeleton)
                .SetRootField(&anim::SkinnedMeshComponent::AvatarAssetPath, Chosen.Avatar)
        );
        Mesh = Chosen.Mesh;
        break;
    }
    std::vector<ToonCharacterItem>& Items = World.GetResource<ToonStageResource>().Characters;
    Items.clear();
    for (const anim::CharacterModel& Model : Models) {
        Items.push_back(ToonCharacterItem{.Name = ModelName(Model.Mesh), .Current = Model.Mesh == Mesh});
    }
}

void LightToonStage(LightToonStageWorld& World) {
    const world::EntityId Camera = World.Find<ToonStageComponent, world::ExposureComponent>();
    const world::EntityId Sun =
        World.Find<world::DirectionalLightComponent, world::EnvironmentComponent, world::TransformComponent>();
    const ToonStageResource& Shown = World.GetResource<ToonStageResource>();
    if (!Camera.IsValid() || !Sun.IsValid() || Shown.Light >= World.Get<ToonStageComponent>(Camera).Lights.size()) {
        return;
    }
    const ToonLight& Light = World.Get<ToonStageComponent>(Camera).Lights[Shown.Light];
    world::TransformComponent Place = World.Get<world::TransformComponent>(Sun);
    Place.Rotation =
        glm::angleAxis(core::ToRadians(Light.Side + core::Degrees{Shown.LightTurn}).Value, core::Axis::Up) *
        glm::angleAxis(-core::ToRadians(Light.Height).Value, core::Axis::Right);
    World.Set(Sun, Place);
    world::DirectionalLightComponent& Rays = World.Get<world::DirectionalLightComponent>(Sun);
    Rays.Color = Light.Color;
    Rays.IlluminanceLux = Light.IlluminanceLux;
    world::EnvironmentComponent& Sky = World.Get<world::EnvironmentComponent>(Sun);
    Sky.SkyTexturePath = Light.SkyTexturePath;
    Sky.SkyLuminanceNits = Light.SkyLuminanceNits;
    Sky.SkyYawDeg = Light.SkyYaw;
    World.Get<world::ExposureComponent>(Camera).Ev100 = Light.Ev100;
}

// Measured once per character, so that breathing does not move the camera.
void MeasureCharacter(FilmToonStageWorld& World, ToonStageComponent& Stage) {
    const world::EntityId Character = World.Find<anim::ExpressionComponent, anim::SkinnedMeshRuntimeComponent>();
    if (!Character.IsValid() || World.Resolve(Stage.Filmed) == Character) {
        return;
    }
    const auto& Pose = World.Get<anim::SkinnedMeshRuntimeComponent>(Character);
    if (Pose.Avatar == nullptr || Pose.ModelSpaceMatrices.empty()) {
        return;
    }
    constexpr f32 HeadJointToEyesM = 0.06f;
    const i32 Eye = Pose.Avatar->FindJointIndex(asset::HumanoidBoneId::LeftEye);
    const i32 Joint = Eye >= 0 ? Eye : Pose.Avatar->FindJointIndex(asset::HumanoidBoneId::Head);
    if (Joint < 0) {
        return;
    }
    const f32 HeightM = Pose.ModelSpaceMatrices[static_cast<usize>(Joint)][3].y + (Eye >= 0 ? 0.0f : HeadJointToEyesM);
    Stage.ViewScale = HeightM > 0.0f ? HeightM / Stage.ViewsEyeHeightM : 1.0f;
    Stage.Filmed = World.MakeRef(Character);
}

void FilmToonStage(FilmToonStageWorld& World) {
    const world::EntityId Camera =
        World.Find<ToonStageComponent, world::TransformComponent, world::ProjectionComponent>();
    const u32 ViewIndex = World.GetResource<ToonStageResource>().View;
    if (!Camera.IsValid() || ViewIndex >= World.Get<ToonStageComponent>(Camera).Views.size()) {
        return;
    }
    ToonStageComponent& Stage = World.Get<ToonStageComponent>(Camera);
    MeasureCharacter(World, Stage);
    const ToonView& View = Stage.Views[ViewIndex];
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    const f32 Ratio = Stage.Placed ? 1.0f - std::exp(-Stage.FollowPerSec * DeltaSec) : 1.0f;
    Stage.Placed = true;
    Stage.Eye += ((View.Eye * Stage.ViewScale) - Stage.Eye) * Ratio;
    Stage.LookAt += ((View.LookAt * Stage.ViewScale) - Stage.LookAt) * Ratio;
    Stage.FovY = Stage.FovY + (View.FovY - Stage.FovY) * Ratio;
    world::TransformComponent Place = World.Get<world::TransformComponent>(Camera);
    Place.Position = core::WorldPosition64{}.Translated(Stage.Eye);
    Place.Rotation = glm::quatLookAt(glm::normalize(Stage.LookAt - Stage.Eye), core::Axis::Up);
    World.Set(Camera, Place);
    World.Get<world::ProjectionComponent>(Camera).FovYDeg = Stage.FovY;
}

void ExpressToonStage(ExpressToonStageWorld& World) {
    const world::EntityId Camera = World.Find<ToonStageComponent>();
    const world::EntityId Character = World.Find<anim::ExpressionComponent, anim::AnimationGraphPlayerComponent>();
    if (!Camera.IsValid() || !Character.IsValid()) {
        return;
    }
    const ToonStageComponent& Stage = World.Get<ToonStageComponent>(Camera);
    const ToonStageResource& Shown = World.GetResource<ToonStageResource>();
    if (Shown.Mood >= Stage.Moods.size() || Shown.Pose >= Stage.Poses.size()) {
        return;
    }
    const ToonPose& Pose = Stage.Poses[Shown.Pose];
    World.Get<anim::AnimationGraphPlayerComponent>(Character).CustomStateName = Pose.Name;
    const ToonMood& Mood = Stage.Moods[Shown.Mood];
    const f32 Ratio = 1.0f - std::exp(-Stage.FollowPerSec * World.GetResource<world::FixedTime>().DeltaSec);
    if (anim::SpringBoneComponent* Spring = World.TryGet<anim::SpringBoneComponent>(Character)) {
        Spring->HeadwindStrength += (Pose.HeadwindStrength - Spring->HeadwindStrength) * Ratio;
    }
    anim::ExpressionComponent& Expression = World.Get<anim::ExpressionComponent>(Character);
    Expression.PupilScale += (Mood.PupilScale - Expression.PupilScale) * Ratio;
    Expression.EyeCatchlightStrength += (Mood.EyeCatchlightStrength - Expression.EyeCatchlightStrength) * Ratio;
    Expression.EyeTrembleStrength += (Mood.EyeTrembleStrength - Expression.EyeTrembleStrength) * Ratio;
}

}  // namespace

const core::TypeDescriptor& ToonLight::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonLight>("Toon showcase: a sun or moon with its sky")
            .Field("Name", &ToonLight::Name)
            .Describe("Its text is the key toon_light.<Name>")
            .Field("Height", &ToonLight::Height)
            .Describe("Above the horizon")
            .Field("Side", &ToonLight::Side)
            .Describe("0 lights the character from the front, 90 from the right of the picture, 180 from behind")
            .Field("Color", &ToonLight::Color)
            .LinearColor()
            .Field("IlluminanceLux", &ToonLight::IlluminanceLux)
            .Field("SkyTexturePath", &ToonLight::SkyTexturePath)
            .Field("SkyLuminanceNits", &ToonLight::SkyLuminanceNits)
            .Field("SkyYaw", &ToonLight::SkyYaw)
            .Field("Ev100", &ToonLight::Ev100)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonView::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ToonView>("Toon showcase: where the camera stands")
                                                       .Field("Name", &ToonView::Name)
                                                       .Describe("Its text is the key toon_view.<Name>")
                                                       .Field("Eye", &ToonView::Eye)
                                                       .Field("LookAt", &ToonView::LookAt)
                                                       .Field("FovY", &ToonView::FovY)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonMood::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonMood>("Toon showcase: what the eyes of the character tell, as in Expression")
            .Field("Name", &ToonMood::Name)
            .Describe("Its text is the key toon_mood.<Name>")
            .Field("PupilScale", &ToonMood::PupilScale)
            .Field("EyeCatchlightStrength", &ToonMood::EyeCatchlightStrength)
            .Field("EyeTrembleStrength", &ToonMood::EyeTrembleStrength)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonPose::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonPose>("Toon showcase: how the character stands or moves")
            .Field("Name", &ToonPose::Name)
            .Describe("The state of the character's animation graph; its text is the key toon_pose.<Name>")
            .Field("HeadwindStrength", &ToonPose::HeadwindStrength)
            .Describe("The air the character runs into, as in SpringBone")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonStageComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonStageComponent>("Toon showcase: films the character and lights it as chosen")
            .Requires<world::CameraComponent>()
            .Field("Screen", &ToonStageComponent::Screen)
            .Field("Lights", &ToonStageComponent::Lights)
            .Field("Views", &ToonStageComponent::Views)
            .Field("Moods", &ToonStageComponent::Moods)
            .Field("Poses", &ToonStageComponent::Poses)
            .Field("Character", &ToonStageComponent::Character)
            .Describe("Spawned with the mesh, skeleton and avatar of the chosen model")
            .Field("ViewsEyeHeightM", &ToonStageComponent::ViewsEyeHeightM)
            .Describe("Eye height of the character the views are made for; they scale to a taller or smaller one")
            .Field("FollowPerSec", &ToonStageComponent::FollowPerSec)
            .Field("Placed", &ToonStageComponent::Placed)
            .Transient()
            .Field("Filmed", &ToonStageComponent::Filmed)
            .Transient()
            .Field("ViewScale", &ToonStageComponent::ViewScale)
            .Transient()
            .Field("Eye", &ToonStageComponent::Eye)
            .Transient()
            .Field("LookAt", &ToonStageComponent::LookAt)
            .Transient()
            .Field("FovY", &ToonStageComponent::FovY)
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonChoiceItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonChoiceItem>("Toon showcase: a light, a view, a mood or a pose to pick")
            .Field("NameKey", &ToonChoiceItem::NameKey)
            .Field("Current", &ToonChoiceItem::Current)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonCharacterItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonCharacterItem>("Toon showcase: a character to pick")
            .Field("Name", &ToonCharacterItem::Name)
            .Field("Current", &ToonCharacterItem::Current)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ToonStageResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ToonStageResource>("Toon showcase: the chosen light, view, mood and pose")
            .Field("Light", &ToonStageResource::Light)
            .ReadOnlyNotSaved()
            .Field("View", &ToonStageResource::View)
            .ReadOnlyNotSaved()
            .Field("Mood", &ToonStageResource::Mood)
            .ReadOnlyNotSaved()
            .Field("Pose", &ToonStageResource::Pose)
            .ReadOnlyNotSaved()
            .Field("LightTurn", &ToonStageResource::LightTurn)
            .Describe("Degrees the slider adds to the side of the light, -180 to 180")
            .ReadOnlyNotSaved()
            .Field("Lights", &ToonStageResource::Lights)
            .ReadOnlyNotSaved()
            .Field("Views", &ToonStageResource::Views)
            .ReadOnlyNotSaved()
            .Field("Moods", &ToonStageResource::Moods)
            .ReadOnlyNotSaved()
            .Field("Poses", &ToonStageResource::Poses)
            .ReadOnlyNotSaved()
            .Field("Characters", &ToonStageResource::Characters)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterToonStageComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ToonStageComponent>();
    Components.RegisterGameResource<ToonStageResource>();
    Components.RegisterUiAction(ChooseLightAction.GetText());
    Components.RegisterUiAction(ChooseViewAction.GetText());
    Components.RegisterUiAction(ChooseMoodAction.GetText());
    Components.RegisterUiAction(ChoosePoseAction.GetText());
    Components.RegisterUiAction(ChooseCharacterAction.GetText());
    Components.RegisterUiAction(TurnLightAction.GetText());
}

void RegisterToonStageSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_toon_stage", .Stage = world::SystemStage::Gameplay}, ChooseToonStage);
    Systems.Add(
        {.Name = "showcase.cast_toon_stage",
         .Stage = world::SystemStage::Gameplay,
         .After = {"showcase.choose_toon_stage"}},
        CastToonStage
    );
    Systems.Add(
        {.Name = "showcase.light_toon_stage",
         .Stage = world::SystemStage::Gameplay,
         .After = {"showcase.cast_toon_stage", "showcase.film_hero", "showcase.choose_unit"}},
        LightToonStage
    );
    Systems.Add(
        {.Name = "showcase.film_toon_stage",
         .Stage = world::SystemStage::Gameplay,
         .After = {"gameplay.camera_rig", "showcase.light_toon_stage"}},
        FilmToonStage
    );
    Systems.Add(
        {.Name = "showcase.express_toon_stage",
         .Stage = world::SystemStage::Gameplay,
         .After = {"showcase.film_toon_stage"}},
        ExpressToonStage
    );
}

}  // namespace plana::games::showcase
