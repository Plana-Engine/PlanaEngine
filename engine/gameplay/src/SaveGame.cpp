#include "plana/gameplay/SaveGame.h"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <utility>

#include "plana/core/JsonObjectReader.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/gameplay/GameState.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

// One step per change of the save format (core/SchemaUpgrade.h): step i turns version i+1 into i+2. Never edit or
// remove a step; players keep files of every version.
constexpr std::array<core::SchemaUpgradeStep, 0> SaveUpgradeSteps{};

constexpr usize MaxSlotNameLength = 64;

[[nodiscard]] bool IsSlotNameCharacter(char Character) noexcept {
    return (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9') || Character == '_' ||
        Character == '-';
}

}  // namespace

const core::TypeDescriptor& SaveGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SaveGameRequest>("SaveGameRequest", "Writes the game into a save slot once the tick ends")
            .Field(
                "Slot",
                &SaveGameRequest::Slot,
                core::FieldFlags::Default,
                "Save slot name (a-z, 0-9, '_', '-'): the file saves://<slot>.save.json"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LoadGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LoadGameRequest>("LoadGameRequest", "Loads a save slot once the tick ends")
            .Field(
                "Slot",
                &LoadGameRequest::Slot,
                core::FieldFlags::Default,
                "Save slot name (a-z, 0-9, '_', '-'): the file saves://<slot>.save.json"
            )
            .Build();
    return Descriptor;
}

i32 GetSaveSchemaVersion() noexcept {
    return core::CurrentSchemaVersion(SaveUpgradeSteps);
}

core::Result<std::string> GetSaveSlotPath(core::StringId Slot) {
    const std::string_view Name = Slot.GetText();
    if (Name.empty() || Name.size() > MaxSlotNameLength || !std::ranges::all_of(Name, IsSlotNameCharacter)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save slot '{}': expected 1 to {} of a-z, 0-9, '_' and '-'", Name, MaxSlotNameLength)
        );
    }
    return std::format("saves://{}.save.json", Name);
}

core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene) {
    if (const std::string FormError = core::CheckAssetPathForm(core::AssetPathKind::Scene, Scene); !FormError.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("save: scene '{}': {}", Scene, FormError));
    }
    core::Json Root{
        {"schema_version", GetSaveSchemaVersion()},
        {"scene", std::string(Scene)},
        {"game_resources", Source.SerializeGameResources(core::FieldFlags::Serializable)},
    };
    if (const auto* const State = Source.TryGetResource<GameStateResource>();
        State != nullptr && !State->Current.IsEmpty()) {
        Root["game_state"] = std::string(State->Current.GetText());
    }
    return Root;
}

core::Result<SaveGameContents> SaveGameFromJson(core::Json Root, const world::World& Target) {
    if (core::Result<void> Upgraded = core::UpgradeSchemaVersion(Root, SaveUpgradeSteps); !Upgraded) {
        return core::Fail(std::move(Upgraded).error().WithContext("save"));
    }
    i32 Version = 0;
    std::string Scene;
    std::string StateName;
    core::Json Resources = core::Json::MakeObject();
    core::JsonObjectReader Reader(Root, "save");
    Reader.Read("schema_version", Version);
    Reader.ReadRequired("scene", Scene);
    Reader.Read("game_state", StateName);
    Reader.ReadRaw("game_resources", Resources);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    SaveGameContents Contents;
    core::Result<core::ScenePath> ScenePath = core::FieldCodec<core::ScenePath>::FromJson(core::Json(Scene));
    if (!ScenePath || !ScenePath->IsSet()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save.scene '{}': {}", Scene, ScenePath ? "is empty" : ScenePath.error().Message)
        );
    }
    Contents.Scene = *std::move(ScenePath);
    if (!StateName.empty()) {
        Contents.GameState = core::StringId::FromText(StateName);
        const auto* const State = Target.TryGetResource<GameStateResource>();
        if (State == nullptr || !State->Has(Contents.GameState)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("save.game_state: '{}' is not a state of this game", StateName)
            );
        }
    }
    core::Result<std::vector<world::GameResourceSetter>> Setters = Target.ReadGameResources(Resources);
    if (!Setters) {
        return core::Fail(std::move(Setters).error().WithContext("save"));
    }
    Contents.GameResources = *std::move(Setters);
    return Contents;
}

void RegisterSaveGameTypes(world::World& TargetWorld) {
    TargetWorld.RegisterRequest<SaveGameRequest>();
    TargetWorld.RegisterRequest<LoadGameRequest>();
}

}  // namespace plana::gameplay
