use plana_asset::material_rule::{describe_material, is_material_rule_field, material_rule_keys};
use plana_asset::mesh::Mesh;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_runtime::runtime::Runtime;

use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::material_files::{changed_fields, cooked_material, save_material};
use crate::world_editor::WorldEditor;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::query(
            "material_inspect",
            "Material look values in the <model file>.cook.json rule vocabulary. Path = a cooked model name (lists \
             every material its meshes use) or a material path <model>/mat_<n>. Each entry has Path, SourceName (the \
             glTF material name a cook.json rule matches with \"Name\"), Values, and for overridden materials the \
             cooked values plus CookJsonRule",
            inspect,
        ),
        EditorCommand::live_edit(
            "material_patch",
            "Change a material's look live (seen next frame). Patch uses the <model file>.cook.json / .material.json \
             keys: BaseColor [r,g,b(,a)], EmissiveNits [r,g,b], Metallic, Roughness, NormalScale, OcclusionStrength, \
             AlphaMode (Opaque/Mask/Blend), AlphaCutoff, DoubleSided; ShadingModel (LitPbr/Unlit/Toon), Role \
             (None/Face/Skin/Hair/Eye/Brow/Cloth/Metal), Outline, SeeThrough, EyeParallax, PaintedEyeHighlights \
             (bool), CustomParams [4 values of the custom shader], ShadingShift (Toon, higher is lit more), \
             OutlineWidthScale, RimScale, SpecularScale, ShadowScale (0..1), ShadeColor [r,g,b], OutlineColor \
             [r,g,b,blend], SkinUnderFabric [r,g,b,show]; Lit PBR: Ior (0 or >= 1), SpecularFactor, SpecularColor \
             [r,g,b], Clearcoat [factor, roughness], DetailUvScale, DetailNormalScale; shorter arrays keep the rest. \
             Live only: lasts until material_reset or quit; material_save writes it into the file it is cooked from",
            patch,
        ),
        EditorCommand::live_edit(
            "material_reset",
            "Drop live material_patch overrides: one material (Path) or all (no Path); the cooked values show again",
            reset,
        ),
        EditorCommand::control(
            "material_save",
            "Write a material's material_patch changes into the file it is cooked from: a model material goes into \
             the model's .cook.json as a rule matching its glTF name (placed last so it wins), a material instance \
             into its .material.json. The live look stays; a game's file is cooked again right away (engine_state \
             'hot_reload' shows a failure), an engine file by the next build. Save only when the user asks",
            save,
        ),
    ]
}

/// The materials that a model's meshes use, or the one material at the path.
fn list_materials(runtime: &Runtime, path: String) -> Vec<String> {
    let assets = runtime.assets();
    let Some(model) = assets.cooked_model(&path) else {
        return vec![path];
    };
    let mut paths: Vec<String> = Vec::new();
    for mesh_path in model
        .nodes
        .iter()
        .filter_map(|node| node.mesh_path.as_ref())
    {
        let mesh = assets.load_now::<Mesh>(mesh_path);
        let used = mesh.get().into_iter().flat_map(|mesh| &mesh.material_paths);
        for material in used {
            if !material.is_empty() && !paths.contains(material) {
                paths.push(material.clone());
            }
        }
    }
    paths
}

fn make_rule(source_name: &str, cooked: &Json, look: &Json) -> Json {
    let mut rule = changed_fields(cooked, look);
    rule.set("Name", source_name);
    rule
}

#[derive(Clone, Debug, Reflect)]
struct Inspect {
    /// A cooked model name or a material path <model>/mat_<n>
    #[field(required)]
    path: String,
}

fn inspect(commands: &EditorCommands, params: Inspect) -> Result<Json> {
    if params.path.is_empty() {
        bail!("Path must be a material path (<model>/mat_<n>) or a cooked model name");
    }
    let runtime = commands.runtime();
    let mut materials = Vec::new();
    for path in list_materials(runtime, params.path) {
        let cooked = cooked_material(runtime, &path).ok_or_else(|| {
            let message = format!(
                "material '{path}' not found (expected <model>/mat_<n> or a cooked model name)"
            );
            Error::new(ErrorCode::NotFound, message)
        })?;
        let cooked_look = describe_material(&cooked.record);
        let changed = runtime.material_overrides().get(&path);
        let mut entry = json_object! {
            "Path": path,
            "SourceName": cooked.source_name.as_str(),
            "Overridden": changed.is_some(),
        };
        if let Some(changed) = changed {
            let look = describe_material(&changed.record);
            let rule = make_rule(&cooked.source_name, &cooked_look, &look);
            entry.set("Values", look);
            entry.set("Cooked", cooked_look);
            entry.set("CookJsonRule", rule);
        } else {
            entry.set("Values", cooked_look);
        }
        materials.push(entry);
    }
    Ok(json_object! { "Materials": materials })
}

#[derive(Clone, Debug, Reflect)]
struct Patch {
    /// <model>/mat_<n>, from material_inspect
    #[field(required)]
    path: String,
    /// An object of .cook.json material keys
    #[field(required)]
    patch: Json,
}

fn check_patch(patch: &Json) -> Result<()> {
    if !patch.is_object() || patch.is_empty() {
        bail!("Patch must be a non-empty JSON object");
    }
    for (field, value) in patch.members() {
        if !is_material_rule_field(field) {
            let known: Vec<_> = material_rule_keys().collect();
            bail!(
                "unknown material field '{field}' (fields: {}; textures need a recook)",
                known.join(" ")
            );
        }
        if value.is_null() {
            bail!("{field} needs a value; material_reset brings the cooked look back");
        }
    }
    Ok(())
}

fn patch(editor: &mut WorldEditor, params: Patch) -> Result<Json> {
    let Patch { path, patch } = params;
    check_patch(&patch)?;
    let cooked = cooked_material(editor.runtime(), &path).ok_or_else(|| {
        let message = format!("material '{path}' not found (expected <model>/mat_<n>)");
        Error::new(ErrorCode::NotFound, message)
    })?;
    editor.change_material_look(&path, &patch)?;
    let look = editor.runtime().material_look(&path)?;
    let rule = make_rule(
        &cooked.source_name,
        &describe_material(&cooked.record),
        &look,
    );
    Ok(json_object! {
        "Path": path,
        "SourceName": cooked.source_name.as_str(),
        "Values": look,
        "CookJsonRule": rule,
    })
}

#[derive(Clone, Debug, Reflect)]
struct Reset {
    /// One material; empty resets all
    path: String,
}

fn reset(editor: &mut WorldEditor, params: Reset) -> Result<Json> {
    let path = Some(params.path).filter(|path| !path.is_empty());
    let count = editor.reset_material_looks(path.as_deref());
    Ok(json_object! { "Reset": count })
}

#[derive(Clone, Debug, Reflect)]
struct Save {
    /// <model>/mat_<n> or a material instance key
    #[field(required)]
    path: String,
}

fn save(commands: &mut EditorCommands, params: Save) -> Result<Json> {
    let saved = save_material(commands.runtime_mut(), &params.path)?;
    Ok(json_object! { "Path": params.path, "File": saved.file, "Saved": saved.changed })
}
