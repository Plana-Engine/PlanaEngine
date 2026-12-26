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
    return core::Json{{"reset", Editor.ResetMaterials(Params.Path)}};
}

core::Result<core::Json> HandleMaterialSave(EditorCommandRegistry& Commands, const MaterialSaveParams& Params) {
    return SaveMaterial(Commands.GetRuntime(), Params.Path);
}

}  // namespace

std::vector<EditorCommand> ListMaterialCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Query, &HandleMaterialInspect>(
            "material_inspect",
            "Material look values in the <model file>.cook.json rule vocabulary. target = a cooked model name "
            "(lists every material its meshes use) or a material path <model>/mat_<n>. Each entry "
            "has path, source_name (the glTF material name a cook.json rule matches with \"name\"), "
            "values, and for overridden materials the cooked values plus cook_json_rule"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleMaterialPatch>(
            "material_patch",
            "Change a material's look live (seen next frame). fields uses the <model file>.cook.json / "
            ".material.json keys: base_color [r,g,b(,a)], emissive_nits [r,g,b], metallic, roughness, "
            "normal_scale, occlusion_strength, alpha_mode (Opaque/Mask/Blend), alpha_cutoff, "
            "double_sided; shading_model (LitPbr/Unlit/Toon), role (None/Face/Skin/Hair/Eye/Brow/Cloth/"
            "Metal), outline, see_through, eye_parallax, painted_eye_highlights (bool), custom_params "
            "[ShadingShift, ShadingToony, ShadeLuminance], outline_width_scale, rim_scale, specular_scale, "
            "shadow_scale (0..1), shade_color [r,g,b], outline_color [r,g,b,blend], "
            "skin_under_fabric [r,g,b,show]; Lit PBR: ior (0 or >= 1), "
            "specular_factor, specular_color [r,g,b], clearcoat [factor, roughness], "
            "detail_uv_scale, detail_normal_scale; shorter arrays keep the rest. Live only: lasts "
            "until material_reset or quit; material_save writes it into the file it is cooked from"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleMaterialReset>(
            "material_reset",
            "Drop live material_patch overrides: one material (path) or all (no path); the cooked "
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
