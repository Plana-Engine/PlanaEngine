#!/usr/bin/env python3
"""Rewrite old scenes, prefabs and other content files to the current format, after saving a backup, and rename old
.cook.json files to <file>.cook.json (hero.cook.json to hero.glb.cook.json).

CI never sees the gitignored scenes under engine/content/local/, so a format change cannot update them in its own
commit: run this on them when `plana --content-check` says that their format is old. This is the only scene migrator: a
change that renames or removes a reflected field, or changes the scene format in another way, adds its step here in the
same commit. A step is deleted once every committed file has passed it and no uncommitted old file is left.

    python scripts/content/migrate_scenes.py engine/content/local
    python scripts/content/migrate_scenes.py path/to/file.scene.json

The same keys in the Editor's own settings: pass it the editor_preferences.json of the person.
"""

from __future__ import annotations

import functools
import json
import re
import shutil
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "check"))
from format_json import to_canonical_text  # noqa: E402
from mesh_parts import mesh_parts  # noqa: E402

INPUT_BINDINGS_NAME = "input_bindings.json"
SIDECAR_SUFFIX = ".cook.json"
SIDECAR_SOURCES = (".gltf", ".glb", ".vrm", ".fbx", ".png", ".jpg", ".jpeg", ".tga", ".hdr")

ROOT = Path(__file__).resolve().parents[2]
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

RENAMED_COMPONENTS = {"CharacterController": "CharacterMovement", "UiClip": "UiAnimation"}

# {component: {old JSON key at any depth: new key, or None when the field was removed}}
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {
    "CharacterMovement": {
        "CrouchCapsuleHalfHeightM": "CrouchCylinderHalfHeightM",
        "StandingCapsuleHalfHeightM": "StandingCylinderHalfHeightM",
    },
    "Collider": {"HalfHeightM": "CylinderHalfHeightM"},
    "Interactable": {
        "Availability": None,
        "DisabledReason": None,
        "OncePerTick": None,
        "OneTakerPerTick": None,
        "Slot": None,
        "Slots": None,
    },
    "Interactor": {"CycleAction": "CycleInputAction"},
    "LightFlicker": {"SwingRatio": "BrightnessSwingRatio"},
    "LookAtIk": {"TargetWorld": "TargetWorldPosition"},
    "Ragdoll": {
        "HipConeDeg": "HipSwingLimitDeg",
        "NeckConeDeg": "NeckSwingLimitDeg",
        "ShoulderConeDeg": "ShoulderSwingLimitDeg",
        "SpineConeDeg": "SpineSwingLimitDeg",
    },
    "RigidBody": {"GravityFactor": "GravityScale"},
    "Toon": {
        "Shading.DirectLightScale": "Light.DirectScale",
        "Shading.AmbientScale": "Light.AmbientScale",
        "Shading.LightMaxRatio": "Light.MaxRatio",
        "Shading.IblFlattenBlend": "Light.IblFlattenBlend",
        "Shading.MinShadowLightRatio": "Light.MinShadowRatio",
        "Shading.IndirectCameraPullBlend": "Light.IndirectCameraPullBlend",
        "Shading.IndirectHeadSphericalBlend": "Light.IndirectHeadSphericalBlend",
        "Shading.IndirectMaxSaturation": "Light.IndirectMaxSaturation",
        "Shading.IndirectSkinSaturation": "Light.IndirectSkinSaturation",
        "Shading.IndirectMinValueRatio": "Light.IndirectMinValueRatio",
        "Shading.IndirectMaxValueRatio": "Light.IndirectMaxValueRatio",
        "Shading.ShadowCoolTint": None,
        "Shading.ShadowCoolBlend": None,
        "Shading.ScreenAoStrength": "Light.ScreenAoStrength",
        "Shading.LocalLightValuePreserveBlend": "Light.LocalValuePreserveBlend",
        "Shading.SssTint": "SkinGlow.Tint",
        "Shading.SssStrength": "SkinGlow.Strength",
        "Shading.RimEnabled": "Rim.Enabled",
        "Shading.RimColor": "Rim.Color",
        "Shading.RimStrength": "Rim.Strength",
        "Shading.RimWidthPixels": "Rim.WidthPixels",
        "Shading.RimDepthThresholdM": "Rim.DepthThresholdM",
        "Shading.RimShadowSideScale": "Rim.ShadowSideScale",
        "Shading.RimLightFacingBlend": "Rim.LightFacingBlend",
        "Shading.RimFresnelExponent": "Rim.FresnelExponent",
        "Shading.RimDarkStrength": "Rim.DarkStrength",
        "Shading.FaceSdfSoftnessRatio": "Face.SdfSoftnessRatio",
        "Shading.FaceSphericalNormalBlend": "Face.SphericalNormalBlend",
        "Shading.FaceCenterHeightM": "Face.CenterHeightM",
        "Shading.FaceRadiusM": "Face.RadiusM",
        "Shading.FaceNoseLineStrength": "Face.NoseLineStrength",
        "Shading.HairShadowEnabled": "BangsShadow.Enabled",
        "Shading.HairShadowOffsetPixels": "BangsShadow.OffsetPixels",
        "Shading.HairShadowStrength": "BangsShadow.Strength",
        "Shading.HairShadowMaxDepthM": "BangsShadow.MaxDepthM",
        "Shading.HairSpecularStrength": "HairShine.Strength",
        "Shading.HairSpecularExponent": "HairShine.Exponent",
        "Shading.HairSpecularShiftRatio": "HairShine.ShiftRatio",
        "Shading.HairSphericalBlend": "HairShine.SphericalBlend",
        "Shading.HairSecondaryStrength": "HairShine.SecondaryStrength",
        "Shading.HairSecondaryExponent": "HairShine.SecondaryExponent",
        "Shading.HairSecondaryShiftRatio": "HairShine.SecondaryShiftRatio",
        "Shading.HairViewLockBlend": "HairShine.ViewLockBlend",
        "Shading.EyeParallaxDepthUv": "Eyes.ParallaxDepthUv",
        "Shading.EyeHighlightStrength": "Eyes.HighlightStrength",
        "Shading.EyeHighlightExponent": "Eyes.HighlightExponent",
        "Shading.EyeAlwaysLitRatio": "Eyes.AlwaysLitRatio",
        "Shading.SeeThroughEnabled": "EyesThroughHair.Enabled",
        "Shading.SeeThroughBrowOpacity": "EyesThroughHair.BrowOpacity",
        "Shading.SeeThroughEyeOpacity": "EyesThroughHair.EyeOpacity",
        "Shading.SeeThroughMaxDepthM": "EyesThroughHair.MaxDepthM",
        "Shading.SeeThroughHorizontalAngleDeg": "EyesThroughHair.HorizontalAngleDeg",
        "Shading.SeeThroughVerticalAngleDeg": "EyesThroughHair.VerticalAngleDeg",
        "Shading.SpecularStrength": "Shine.SpecularStrength",
        "Shading.MatCapStrength": "Shine.MatCapStrength",
        "Shading.MatCapShadowScale": "Shine.MatCapShadowScale",
        "Shading.FabricSheenStrength": "Shine.FabricSheenStrength",
        "Shading.FabricRimDarkeningStrength": "Shine.FabricRimDarkeningStrength",
        "Shading.OutlineEnabled": "Outline.Enabled",
        "Shading.OutlineWidthPixels": "Outline.WidthPixels",
        "Shading.OutlineMaxWidthM": "Outline.MaxWidthM",
        "Shading.OutlineFadeStartM": "Outline.FadeStartM",
        "Shading.OutlineFadeLengthM": "Outline.FadeLengthM",
        "Shading.OutlineDepthBiasNdc": "Outline.DepthBiasNdc",
        "Shading.OutlineFlattenViewZBlend": "Outline.FlattenViewZBlend",
        "Shading.OutlineDarkTint": "Outline.Tint",
        "RampDefault.ShadowThresholdRatio": "Other.FirstShadeAmountRatio",
        "RampDefault.ShadowSoftnessRatio": "Other.FirstShadeSoftnessRatio",
        "RampDefault.DeepShadowThresholdRatio": "Other.SecondShadeAmountRatio",
        "RampDefault.DeepShadowSoftnessRatio": "Other.SecondShadeSoftnessRatio",
        "RampDefault.ShadowTint": "Other.FirstShadeTint",
        "RampDefault.DeepShadowTint": "Other.SecondShadeTint",
        "RampSkin.ShadowThresholdRatio": "Skin.FirstShadeAmountRatio",
        "RampSkin.ShadowSoftnessRatio": "Skin.FirstShadeSoftnessRatio",
        "RampSkin.DeepShadowThresholdRatio": "Skin.SecondShadeAmountRatio",
        "RampSkin.DeepShadowSoftnessRatio": "Skin.SecondShadeSoftnessRatio",
        "RampSkin.ShadowTint": "Skin.FirstShadeTint",
        "RampSkin.DeepShadowTint": "Skin.SecondShadeTint",
        "RampHair.ShadowThresholdRatio": "Hair.FirstShadeAmountRatio",
        "RampHair.ShadowSoftnessRatio": "Hair.FirstShadeSoftnessRatio",
        "RampHair.DeepShadowThresholdRatio": "Hair.SecondShadeAmountRatio",
        "RampHair.DeepShadowSoftnessRatio": "Hair.SecondShadeSoftnessRatio",
        "RampHair.ShadowTint": "Hair.FirstShadeTint",
        "RampHair.DeepShadowTint": "Hair.SecondShadeTint",
        "RampCloth.ShadowThresholdRatio": "Cloth.FirstShadeAmountRatio",
        "RampCloth.ShadowSoftnessRatio": "Cloth.FirstShadeSoftnessRatio",
        "RampCloth.DeepShadowThresholdRatio": "Cloth.SecondShadeAmountRatio",
        "RampCloth.DeepShadowSoftnessRatio": "Cloth.SecondShadeSoftnessRatio",
        "RampCloth.ShadowTint": "Cloth.FirstShadeTint",
        "RampCloth.DeepShadowTint": "Cloth.SecondShadeTint",
        "RampMetal.ShadowThresholdRatio": "Metal.FirstShadeAmountRatio",
        "RampMetal.ShadowSoftnessRatio": "Metal.FirstShadeSoftnessRatio",
        "RampMetal.DeepShadowThresholdRatio": "Metal.SecondShadeAmountRatio",
        "RampMetal.DeepShadowSoftnessRatio": "Metal.SecondShadeSoftnessRatio",
        "RampMetal.ShadowTint": "Metal.FirstShadeTint",
        "RampMetal.DeepShadowTint": "Metal.SecondShadeTint",
    },
    "UiAnimation": {"PlayCount": "ReplayTrigger"},
}

RENAMED_BINDING_FIELDS: dict[str, str | None] = {
    "signed_axis_response_exponent": "axis_response_exponent",
    "use_signed_axis_curve": "use_axis_response_exponent",
}

REMOVED_COMPONENTS = (
    "CrouchPose",
    "FootLock",
    "FootPlacement",
    "InteractorAffordances",
    "InteractorOverrides",
    "LandingAbsorption",
    "LocomotionLean",
    "StrideWarping",
)

# {component: {JSON key: {old enum value: new value}}}
RENAMED_VALUES: dict[str, dict[str, dict[str, str]]] = {}


def drop_removed_components(scene: dict) -> None:
    for entity in scene.get("Entities", []):
        for component in REMOVED_COMPONENTS:
            entity.get("Components", {}).pop(component, None)


def rename_components(scene: dict) -> None:
    for entity in scene.get("Entities", []):
        components = entity.get("Components", {})
        for old, new in RENAMED_COMPONENTS.items():
            if old in components:
                components.setdefault(new, components.pop(old))


def rename_keys(value: object, renames: dict[str, str | None]) -> None:
    for item in value.values() if isinstance(value, dict) else value if isinstance(value, list) else ():
        rename_keys(item, renames)
    if not isinstance(value, dict):
        return
    for old_key, new_key in renames.items():
        if old_key not in value:
            continue
        item = value.pop(old_key)
        if new_key is not None:
            value.setdefault(new_key, item)


def rename_fields(scene: dict) -> None:
    for entity in scene.get("Entities", []):
        for component, fields in entity.get("Components", {}).items():
            rename_keys(fields, RENAMED_FIELDS.get(component, {}))


def replace_cylinder_colliders(scene: dict) -> None:
    """A long cylinder became a capsule of the same length, a flat one the hull of what is drawn, or else a box."""
    for entity in scene.get("Entities", []):
        components = entity.get("Components", {})
        collider = components.get("Collider") or {}
        if collider.get("Shape") != "Cylinder":
            continue
        radius_m = collider.get("RadiusM", 0.5)
        half_height_m = collider.get("CylinderHalfHeightM", 0.5)
        mesh = (components.get("Mesh") or {}).get("MeshAssetPath")
        if half_height_m >= 2 * radius_m:
            collider["Shape"] = "Capsule"
            collider["CylinderHalfHeightM"] = round(half_height_m - radius_m, 4)
            continue
        for key in ("Shape", "RadiusM", "CylinderHalfHeightM"):
            collider.pop(key, None)
        if mesh:
            for key in ("LocalOffsetM", "LocalRotation"):
                collider.pop(key, None)
            collider |= {"Shape": "ConvexHull", "MeshAssetPath": mesh}
        else:
            collider["HalfExtentsM"] = [radius_m, half_height_m, radius_m]


def rename_values(scene: dict) -> None:
    for entity in scene.get("Entities", []):
        for component, fields in entity.get("Components", {}).items():
            for key, values in RENAMED_VALUES.get(component, {}).items():
                if fields.get(key) in values:
                    fields[key] = values[fields[key]]


CURRENT_SCHEMA_VERSION = 5  # SCHEMA_VERSION in engine/world/src/scene/mod.rs


def check_schema_version(scene: dict) -> None:
    """Every older SchemaVersion has been migrated away; a file still on one is reported, not guessed at."""
    version = scene.get("SchemaVersion", CURRENT_SCHEMA_VERSION)
    if version != CURRENT_SCHEMA_VERSION:
        raise ValueError(
            f"scene SchemaVersion {version!r} is not {CURRENT_SCHEMA_VERSION}; its migration steps were deleted"
        )


def migrate_input_bindings(bindings: dict) -> None:
    """Axis 'use_*' switches became the 'sources' list; the context a player's input is read in left the file for the
    Player component."""
    bindings.pop("active_context", None)
    rename_keys(bindings, RENAMED_BINDING_FIELDS)
    for context in bindings.get("contexts", {}).values():
        for axis in context.get("axes", {}).values():
            for name in ("move_axis_x", "move_axis_y", "left_trigger", "right_trigger", "left_stick_x", "left_stick_y"):
                if axis.pop(f"use_{name}", False):
                    axis.setdefault("sources", []).append(name.title().replace("_", ""))


def migrate_cook_sidecar(sidecar: dict) -> None:
    """The four numbers of 'ToonParams' became fields of their own."""
    names = ("OutlineWidthScale", "RimScale", "SpecularScale", "ShadowScale")
    for rule in sidecar.get("Materials", []):
        for name, value in zip(names, rule.pop("ToonParams", []), strict=False):
            if value != 1.0:
                rule.setdefault(name, value)


# Values under these keys are maps whose keys are names a person chose (a state, a style, a bone), not fields.
MAPS_BY_CHOSEN_NAME = {
    "Actions",
    "Args",
    "Axes",
    "Bindings",
    "ButtonStyles",
    "CheckboxStyles",
    "Contexts",
    "HumanoidBones",
    "Palette",
    "PanelStyles",
    "ScrollBarStyles",
    "Shortcuts",
    "SliderStyles",
    "States",
    "TextInputStyles",
    "TextStyles",
    "UpperBodyLayers",
}
# A field of a struct inside a component is written with its struct: margin_left is Margin.Left.
STRUCT_FIELDS = re.compile(
    r"^(advanced|ao|asphalt|block|bloom|border|character|color_grading|concrete|default|dirt|fog|gi|glass|grass|gravel"
    r"|ice|margin|metal|motion_blur|padding|ramp_cloth|ramp_default|ramp_hair|ramp_metal|ramp_skin|rubber|sand"
    r"|screen_effects|screen_reflection|shading|simulation|tone_curve|water|wind|wood)_(.+)$"
)
PLAIN_FIELDS = {
    "bloom_diffusion_mips_rendered",
    "bloom_mip_capacity",
    "bloom_mips_rendered",
    "border_color",
    "border_pixels",
    "border_radius_pixels",
    "character_mass_kg",
    "color_grading_applied",
    "default_language",
    "default_scene",
    "motion_blur_rendered",
    "padding_pixels",
    "shading_model",
    "shading_shift",
    "simulation_paused",
    "water_flow_key",
    "water_surface",
    "water_velocity_mps",
    "wind_bend",
    "wind_flutter_m",
    "wind_scale",
    "wind_speed_mps",
    "wind_velocity_mps",
    "wind_yaw_deg",
}
# Components whose own fields begin like the name of a struct: fog_density_per_m of Weather is FogDensityPerM.
COMPONENTS_WITHOUT_STRUCTS = {"Environment", "Weather"}
WORDS = {"matcap": "MatCap", "tpose": "TPose"}
SNAKE_CASE = re.compile(r"[a-z][a-z0-9]*(_[a-z0-9]+)*")


def pascal_case(key: str, in_structs: bool = True) -> str:
    """mesh_asset_path is MeshAssetPath; a name that is not snake_case stays as it is."""
    if not SNAKE_CASE.fullmatch(key):
        return key
    grouped = STRUCT_FIELDS.match(key) if in_structs and key not in PLAIN_FIELDS else None
    parts = grouped.groups() if grouped is not None else [key]
    return ".".join("".join(WORDS.get(word, word.capitalize()) for word in part.split("_")) for part in parts)


def name_bound_field(source: str) -> str:
    """The two ends of a UI binding: Hud.panel_style is Hud.PanelStyle; the name of a text argument stays."""
    owner, dot, field = source.partition(".")
    if field.lower().startswith("args."):
        return f"{owner}.Args.{field[5:]}"
    return owner + dot + pascal_case(field) if dot else source


def name_keys_in_pascal_case(value: object, chosen_names: bool = False, in_structs: bool = True) -> object:
    """JSON keys are the field names in PascalCase: mesh_asset_path became MeshAssetPath."""
    if isinstance(value, list):
        return [name_keys_in_pascal_case(item, in_structs=in_structs) for item in value]
    if not isinstance(value, dict):
        return value
    named = {}
    for key, item in value.items():
        name = key if chosen_names else pascal_case(key, in_structs)
        if name in ("From", "To") and isinstance(item, str):
            item = name_bound_field(item)
        elif name == "Path" and isinstance(item, str) and item.startswith("/"):
            item = "/".join(pascal_case(part) for part in item.split("/"))
        named[name] = name_keys_in_pascal_case(
            item, name in MAPS_BY_CHOSEN_NAME, in_structs and name not in COMPONENTS_WITHOUT_STRUCTS
        )
    return named


MODEL_PART = r"/(?:mesh_|anim_|mat_|tex_|orm_mat_|skeleton|avatar)"


@functools.cache
def cooked_paths(content: Path, root: str) -> tuple[re.Pattern[str], dict[str, str]]:
    """A pattern of the old paths of the cooked files in `content`, which left the extension out, and the new ones."""
    renamed = {}
    models = set()
    for file in content.rglob("*"):
        relative = file.relative_to(content).as_posix()
        match = re.fullmatch(
            r"(.+?)(\.material\.json|\.water\.json|\.(?:gltf|glb|vrm|fbx|png|jpg|jpeg|tga|hdr|ies|mp4|mov|webm|mkv))",
            relative,
        )
        if match is None or relative.startswith(("local/", "cooked/")):
            continue
        old = match[1]
        folder, _, name = old.rpartition("/")
        if root == "engine://" and folder.startswith(("models/", "editor/models/", "skies/")):
            if folder.rpartition("/")[2] != name:
                continue
            old = folder
        renamed[root + old] = root + relative
        if match[2] in (".gltf", ".glb", ".vrm", ".fbx", ".water.json"):
            models.add(root + old)
    parts = [
        re.escape(old) + (f"(?={MODEL_PART}|/surface|(?![\\w./-]))" if old in models else r"(?![\w./-])")
        for old in sorted(renamed, key=len, reverse=True)
    ]
    return re.compile("|".join(parts) or r"(?!)"), renamed


def name_files_with_extension(value: object, contents: list[tuple[Path, str]]) -> object:
    """A cooked asset's path is its file's own path: engine://decals/arrow became engine://decals/arrow.png."""
    if isinstance(value, dict):
        return {key: name_files_with_extension(item, contents) for key, item in value.items()}
    if isinstance(value, list):
        return [name_files_with_extension(item, contents) for item in value]
    if isinstance(value, str):
        for content, root in contents:
            pattern, renamed = cooked_paths(content, root)
            value = pattern.sub(lambda match, names=renamed: names[match[0]], value)
    return value


NUMBERED_MESH = re.compile(r"((?:engine|game)://)([^\s\"']+)/mesh_([0-9]+)(?![\w./-])")


def name_meshes(value: object, contents: list[tuple[Path, str]]) -> object:
    """A mesh in a model is called by its name instead of its number: campfire.gltf/mesh_1 became mesh_wood."""
    if isinstance(value, dict):
        return {name_meshes(key, contents): name_meshes(item, contents) for key, item in value.items()}
    if isinstance(value, list):
        return [name_meshes(item, contents) for item in value]
    if not isinstance(value, str):
        return value

    def named(match: re.Match[str]) -> str:
        root, model, index = match[1], match[2], int(match[3])
        folders = [content for content, known_root in contents if known_root == root]
        parts = mesh_parts(folders[0] / model) if folders else []
        # A mesh that is itself named with a number has its new key already.
        if index >= len(parts) or f"mesh_{index}" in parts:
            return match[0]
        return f"{root}{model}/{parts[index]}"

    return NUMBERED_MESH.sub(named, value)


def contents_of(path: Path) -> list[tuple[Path, str]]:
    """The content folders the paths in the file name: the engine's, and the game's that holds the file."""
    found = [(ROOT / "engine/content", "engine://")]
    for folder in path.resolve().parents:
        if folder.name == "content" and folder != ROOT / "engine/content":
            found.append((folder, "game://"))
            break
    return found


def name_sidecar_after_its_file(sidecar: Path) -> Path | None:
    """The new path of a .cook.json that left out the extension of the model or image it describes."""
    described = sidecar.name.removesuffix(SIDECAR_SUFFIX)
    if (sidecar.parent / described).exists():
        return None
    files = [
        file for file in sidecar.parent.iterdir() if file.stem == described and file.suffix.lower() in SIDECAR_SOURCES
    ]
    if len(files) != 1:
        raise ValueError(f"it describes one of {sorted(file.name for file in files)}; name it <file>{SIDECAR_SUFFIX}")
    renamed = sidecar.with_name(files[0].name + SIDECAR_SUFFIX)
    if renamed.exists():
        raise ValueError(f"{renamed.name} is there already")
    return sidecar.rename(renamed)


STEPS = [
    check_schema_version,
    drop_removed_components,
    rename_components,
    rename_fields,
    rename_values,
    replace_cylinder_colliders,
]


CONTENT_FILES = re.compile(
    r"\.(animgraph|behavior|cook|material|particle|playtest|prefab|scene|sequence|soundcue|ui|variant|water)\.json$"
)
OTHER_CONTENT_FILES = ("styles.json", "default_styles.json", "plana_project.json", INPUT_BINDINGS_NAME)


SITUATIONS = ["Stand", "Start", "Go", "Turn", "TurnBack", "Stop"]
TURN_SITUATIONS = ["Start", "Turn", "TurnBack"]


def group_clips_by_situation(graph: dict) -> None:
    """Each clip of motion matching names the situations it plays in; one that names none plays in all of them."""
    matching = graph.get("MotionMatching", {})
    matching.pop("Variants", None)
    matching.pop("TurnClipMinDeg", None)
    aims, turns = matching.pop("AimClips", []), matching.pop("TurnClips", [])
    costs = matching.pop("ClipCosts", {})
    if not isinstance(matching.get("Clips"), list):
        return
    clips = {}
    for path in matching["Clips"]:
        situations = TURN_SITUATIONS if path in turns else SITUATIONS if path in aims else []
        clip = {"AimSituations": situations} if situations else {}
        if situations and path not in aims:
            clip["Situations"] = situations
        if costs.get(path):
            clip["Cost"] = costs[path]
        clips[path] = clip
    matching["Clips"] = clips


def list_mirrored_clips_once(graph: dict) -> None:
    """A clip of motion matching brings its mirror along. A graph that lists no mirror is already like that."""
    clips = graph.get("MotionMatching", {}).get("Clips", {})
    if not any(path.endswith("Mirror") for path in clips):
        return
    for path in [path for path in clips if not path.endswith("Mirror")]:
        mirror = clips.pop(f"{path}Mirror", None)
        if mirror is None:
            clips[path]["Mirrored"] = False
        elif mirror != clips[path]:
            raise ValueError(f"{path} and its mirror differ: make them alike in the file first")


def is_content_file(path: Path) -> bool:
    """A file whose keys are field names; not a string table, and no file of another program."""
    return (
        CONTENT_FILES.search(path.name) is not None
        or path.name in OTHER_CONTENT_FILES
        or (path.parent.name == "tuning")
    )


def migrate(path: Path, backup_directory: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    if path.name == INPUT_BINDINGS_NAME:
        migrate_input_bindings(scene)
    scene = name_keys_in_pascal_case(scene)
    if path.name.endswith((".scene.json", ".prefab.json")):
        for step in STEPS:
            step(scene)
    elif path.name.endswith(SIDECAR_SUFFIX):
        migrate_cook_sidecar(scene)
    elif path.name.endswith(".animgraph.json"):
        group_clips_by_situation(scene)
        list_mirrored_clips_once(scene)
    contents = contents_of(path)
    scene = name_meshes(name_files_with_extension(scene, contents), contents)
    if json.dumps(scene, sort_keys=True) == before:
        return False
    absolute = path.resolve()
    relative = absolute.relative_to(ROOT) if absolute.is_relative_to(ROOT) else Path(absolute.name)
    backup = backup_directory / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    path.write_text(to_canonical_text(scene), encoding="utf-8", newline="\n")
    return True


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2
    backup_directory = BACKUP_ROOT / time.strftime("%Y%m%d_%H%M%S")
    changed = 0
    for arg in argv:
        root = Path(arg)
        for sidecar in sorted(root.rglob(f"*{SIDECAR_SUFFIX}")):
            try:
                if renamed := name_sidecar_after_its_file(sidecar):
                    print(f"renamed {sidecar} to {renamed.name}")
            except (OSError, ValueError) as error:
                print(f"skipped {sidecar}: {error}", file=sys.stderr)
        files = sorted(path for path in root.rglob("*.json") if is_content_file(path)) if root.is_dir() else [root]
        for path in files:
            try:
                migrated = migrate(path, backup_directory)
                if migrated:
                    print(f"migrated {path}")
                    changed += 1
            except (OSError, ValueError) as error:
                print(f"skipped {path}: {error}", file=sys.stderr)
    if changed:
        print(f"{changed} file(s) migrated, originals in {backup_directory}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
