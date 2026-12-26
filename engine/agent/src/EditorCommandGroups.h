#pragma once

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"

namespace plana::agent {

namespace detail {

template <typename TargetType, typename ParamsType>
struct CommandHandler {
    using Target = TargetType;
    using Params = ParamsType;
};

template <typename TargetType, typename ParamsType>
CommandHandler<TargetType, ParamsType> ReadHandler(core::Result<core::Json> (*)(TargetType&, const ParamsType&));

}  // namespace detail

// Writes the value each optional param has when it is left out into its property, except an empty one.
void AddDefaults(core::Json& Schema, const core::Json& Defaults);

// A command that runs Handler, a function of the EditorCommandRegistry or of a WorldEditor, and its params. An Edit
// command takes a WorldEditor, which records what it changes; the runtime itself is not for it.
template <EditorCommandKind Kind, auto Handler>
[[nodiscard]] EditorCommand MakeCommand(
    std::string_view Name,
    std::string_view Description,
    core::Json InputSchema = decltype(detail::ReadHandler(Handler))::Params::DescribeType().BuildJsonSchema()
) {
    using ParamsType = decltype(detail::ReadHandler(Handler))::Params;
    constexpr bool EditsWorld = std::is_same_v<typename decltype(detail::ReadHandler(Handler))::Target, WorldEditor>;
    static_assert(Kind != EditorCommandKind::Edit || EditsWorld, "an Edit command takes a WorldEditor");
    const ParamsType Defaults{};
    AddDefaults(InputSchema, ParamsType::DescribeType().ToJson(&Defaults, core::FieldFilter::All));
    return EditorCommand{
        .Kind = Kind,
        .Name = Name,
        .Run = [](EditorCommandRegistry& Commands, const core::Json& Params) -> core::Result<core::Json> {
            core::Result<ParamsType> Typed = core::FieldCodec<ParamsType>::FromJson(Params);
            if (!Typed) {
                return core::Fail(std::move(Typed).error());
            }
            if constexpr (EditsWorld) {
                WorldEditor Editor(Commands.GetRuntime(), Commands.GetUndoStack(), Commands.GetRunningSource());
                return Handler(Editor, *Typed);
            } else {
                return Handler(Commands, *Typed);
            }
        },
        .Description = std::string(Description),
        .InputSchema = std::move(InputSchema),
    };
}

// The params' schema with PropertySchema in place of what it says of the property Key.
[[nodiscard]] core::Json WithPropertySchema(
    const core::TypeDescriptor& Params,
    std::string_view Key,
    const core::Json& PropertySchema
);

// Each group is one file with the params, the handlers and this list of its commands; EditorCommandRegistry.cpp names
// every group. The world gives the component, request and message types the schemas list.
[[nodiscard]] std::vector<EditorCommand> ListWorldCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListEntityCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListAssetCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListSimulationCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListCaptureCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListCaptureCompareCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListDebugCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListEditHistoryCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListSceneCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListTuningCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListEngineCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListMaterialCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListHumanoidCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListParticleCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListReplayCommands(const world::World& SourceWorld);
[[nodiscard]] std::vector<EditorCommand> ListPlaytestCommands(const world::World& SourceWorld);

}  // namespace plana::agent
