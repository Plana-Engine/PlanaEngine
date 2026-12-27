#include <string>
#include <vector>

#include "EditorCommandGroups.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

struct MaterialInspectParams {
    std::string Target;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<MaterialInspectParams>()
                .Field("Target", &MaterialInspectParams::Target)
                .Required()
                .Describe("A cooked model name or a material path <model>/mat_<n>")
                .Build();
        return Descriptor;
    }
};

struct MaterialPatchParams {
    std::string Path;
    core::Json Fields;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<MaterialPatchParams>()
                                                           .Field("Path", &MaterialPatchParams::Path)
                                                           .Required()
                                                           .Describe("<model>/mat_<n>, from material_inspect")
                                                           .Field("Fields", &MaterialPatchParams::Fields)
                                                           .Required()
                                                           .Describe("An object of .cook.json material keys")
                                                           .Build();
        return Descriptor;
    }
};

struct MaterialResetParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<MaterialResetParams>()
                                                           .Field("Path", &MaterialResetParams::Path)
                                                           .Describe("One material; empty resets all")
                                                           .Build();
        return Descriptor;
    }
};

struct MaterialSaveParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<MaterialSaveParams>()
                                                           .Field("Path", &MaterialSaveParams::Path)
                                                           .Required()
                                                           .Describe("<model>/mat_<n> or a material instance key")
                                                           .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleMaterialInspect(EditorCommandRegistry& Commands, const MaterialInspectParams& Params) {
    return InspectMaterials(Commands.GetRuntime(), Params.Target);
}

core::Result<core::Json> HandleMaterialPatch(WorldEditor& Editor, const MaterialPatchParams& Params) {
    return Editor.PatchMaterial(Params.Path, Params.Fields);
}

core::Result<core::Json> HandleMaterialReset(WorldEditor& Editor, const MaterialResetParams& Params) {
    return core::Json{{"Reset", Editor.ResetMaterials(Params.Path)}};
}

core::Result<core::Json> HandleMaterialSave(EditorCommandRegistry& Commands, const MaterialSaveParams& Params) {
    return SaveMaterial(Commands.GetRuntime(), Params.Path);
}

}  // namespace

std::vector<EditorCommand> ListMaterialCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Query, &HandleMaterialInspect>(
            "material_inspect",
            "Material look values in the <model file>.cook.json rule vocabulary. Target = a cooked model name "
            "(lists every material its meshes use) or a material path <model>/mat_<n>. Each entry "
            "has Path, SourceName (the glTF material name a cook.json rule matches with \"Name\"), "
            "values, and for overridden materials the cooked values plus CookJsonRule"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleMaterialPatch>(
            "material_patch",
            "Change a material's look live (seen next frame). Fields uses the <model file>.cook.json / "
            ".material.json keys: BaseColor [r,g,b(,a)], EmissiveNits [r,g,b], metallic, roughness, "
            "NormalScale, OcclusionStrength, AlphaMode (Opaque/Mask/Blend), AlphaCutoff, "
            "DoubleSided; ShadingModel (LitPbr/Unlit/Toon), Role (None/Face/Skin/Hair/Eye/Brow/Cloth/"
            "Metal), outline, SeeThrough, EyeParallax, PaintedEyeHighlights (bool), CustomParams [4 values of the "
            "custom shader], ShadingShift (Toon, higher is lit more), OutlineWidthScale, RimScale, SpecularScale, "
            "ShadowScale (0..1), ShadeColor [r,g,b], OutlineColor [r,g,b,blend], "
            "SkinUnderFabric [r,g,b,show]; Lit PBR: ior (0 or >= 1), "
            "SpecularFactor, SpecularColor [r,g,b], clearcoat [factor, roughness], "
            "DetailUvScale, DetailNormalScale; shorter arrays keep the rest. Live only: lasts "
            "until material_reset or quit; material_save writes it into the file it is cooked from"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleMaterialReset>(
            "material_reset",
            "Drop live material_patch overrides: one material (Path) or all (no Path); the cooked "
            "values show again"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleMaterialSave>(
            "material_save",
            "Write a material's material_patch changes into the file it is cooked from: a model material "
            "goes into the model's .cook.json as a rule matching its glTF name (placed last so it "
            "wins), a material instance into its .material.json. The live look stays; a game's "
            "file is cooked again right away (engine_state 'hot_reload' shows a failure), an engine file by "
            "the next build. Save only when the user asks"
        ),
    };
}

}  // namespace plana::agent
