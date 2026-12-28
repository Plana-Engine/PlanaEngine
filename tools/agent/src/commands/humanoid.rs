use std::sync::Arc;

use plana_asset::humanoid::BoneId;
use plana_asset::skeleton::Skeleton;
use plana_core::NamedEnum as _;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_runtime::runtime::Runtime;

use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::cook_sidecar::{read_object_file, sidecar_path};

const BONES: &str = "humanoid_bones";

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::query(
            "humanoid_inspect",
            "Which bone of a cooked character model is which humanoid bone: bones (VRM 1.0 name -> joint), \
             missing_required_bones (humanoid clips do not play right without them) and set_in_file (the bones its \
             .cook.json names; the cooker found the rest by their names)",
            inspect,
        ),
        EditorCommand::control(
            "humanoid_set_bones",
            "Correct which bone of a character model is which humanoid bone: writes bones into the \"humanoid_bones\" \
             of the model's .cook.json and keeps the others there. A game's model is cooked again right away \
             (engine_state 'hot_reload' shows a failure), an engine model by the next build",
            set_bones,
        ),
    ]
}

fn not_found(message: impl Into<String>) -> Error {
    Error::new(ErrorCode::NotFound, message)
}

fn load_skeleton(runtime: &Runtime, model: &str) -> Result<Arc<Skeleton>> {
    let assets = runtime.assets();
    let cooked = assets
        .cooked_model(model)
        .ok_or_else(|| not_found(format!("'{model}' is not a cooked model")))?;
    let path = cooked
        .skeleton_path
        .as_deref()
        .ok_or_else(|| not_found(format!("the model '{model}' has no skeleton")))?;
    let skeleton = assets.load_now::<Skeleton>(path);
    skeleton
        .get()
        .cloned()
        .ok_or_else(|| not_found(format!("the skeleton '{path}' does not load")))
}

/// The bones that the model's sidecar names.
fn bones_in_file(sidecar: &Json, file: &str) -> Result<Json> {
    match sidecar.get(BONES) {
        None => Ok(Json::object()),
        Some(bones) if bones.is_object() => Ok(bones.clone()),
        Some(_) => bail!("{file}: \"{BONES}\" is not an object"),
    }
}

#[derive(Clone, Debug, Reflect)]
struct Inspect {
    /// A cooked model name, such as game://models/hero.glb
    #[field(required)]
    model: String,
    /// Also list every joint of the model
    include_joints: bool,
}

fn inspect(commands: &EditorCommands, params: Inspect) -> Result<Json> {
    let runtime = commands.runtime();
    let model = params.model;
    let skeleton = load_skeleton(runtime, &model)?;
    let avatar = runtime
        .assets()
        .find_or_load_avatar(&skeleton.logical_path)
        .ok_or_else(|| not_found(format!("the model '{model}' has no humanoid avatar")))?;
    let mut bones = Json::object();
    for &(_, bone) in BoneId::ALL {
        let mapping = avatar.bone(bone);
        if mapping.is_mapped() {
            bones.set(bone.vrm_name(), mapping.joint_name.as_str());
        }
    }
    let mut answer = json_object! {
        "model": model.as_str(),
        "bones": bones,
        "missing_required_bones": avatar.missing_required_bones(),
    };
    let files = runtime.files();
    if files.exists(&model) {
        let file = sidecar_path(&model);
        let set_in_file = bones_in_file(&read_object_file(files, &file)?, &file)?;
        answer.set("file", file);
        answer.set("set_in_file", set_in_file);
    }
    if params.include_joints {
        let joints = skeleton.joints.iter().map(|joint| joint.name.clone());
        answer.set("joints", joints.collect::<Vec<_>>());
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct SetBones {
    /// A cooked model name, such as game://models/hero.glb
    #[field(required)]
    model: String,
    /// Humanoid bone -> joint of the model, such as {"leftHand": "Paw_L"}. "" says the model has no such bone, null
    /// lets the cooker find it by name again
    #[field(required)]
    bones: Json,
}

fn set_bone(bones: &mut Json, bone: &str, joint: &Json, skeleton: &Skeleton) -> Result<()> {
    let Some(known) = BoneId::parse(bone) else {
        bail!("'{bone}' is not a humanoid bone name (VRM 1.0, such as leftUpperArm)");
    };
    let bone = known.vrm_name();
    if joint.is_null() {
        bones.remove(bone);
        return Ok(());
    }
    let Some(joint) = joint.as_str() else {
        bail!("{bone} must be a joint name, \"\" (the model has no such bone) or null");
    };
    if !joint.is_empty() && skeleton.find_joint(joint).is_none() {
        let message = format!("{bone} names '{joint}', which is not a joint of the model");
        return Err(not_found(message));
    }
    bones.set(bone, joint);
    Ok(())
}

/// The cooker refuses a file in which two bones use one joint.
fn check_joints_used_once(bones: &Json) -> Result<()> {
    let bones: Vec<_> = bones.members().iter().collect();
    for (index, (bone, joint)) in bones.iter().enumerate() {
        let has_joint = joint.as_str() != Some("");
        let mut later = bones[index + 1..].iter();
        if let Some((other, _)) = later.find(|(_, used)| has_joint && used == joint) {
            bail!(
                "{bone} and {other} both use the joint {}",
                joint.to_compact_text()
            );
        }
    }
    Ok(())
}

fn set_bones(commands: &mut EditorCommands, params: SetBones) -> Result<Json> {
    let runtime = commands.runtime();
    let SetBones { model, bones } = params;
    if !bones.is_object() || bones.is_empty() {
        bail!("Bones must be a non-empty JSON object");
    }
    let skeleton = load_skeleton(runtime, &model)?;
    let files = runtime.files();
    if !files.exists(&model) {
        return Err(not_found(format!(
            "the file the model '{model}' is cooked from is not in the content folders"
        )));
    }
    let file = sidecar_path(&model);
    let mut sidecar = read_object_file(files, &file)?;
    let mut set_in_file = bones_in_file(&sidecar, &file)?;
    for (bone, joint) in bones.members() {
        set_bone(&mut set_in_file, bone, joint, &skeleton)?;
    }
    check_joints_used_once(&set_in_file)?;
    if set_in_file.is_empty() {
        sidecar.remove(BONES);
    } else {
        sidecar.set(BONES, set_in_file.clone());
    }
    files.write(&file, &sidecar.to_canonical_text())?;
    Ok(json_object! { "model": model, "file": file, "set_in_file": set_in_file })
}
