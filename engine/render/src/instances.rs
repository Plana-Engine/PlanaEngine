//! What the shaders need to know about each object of a scene.

use plana_core::math::{Mat3, Mat4, Vec3, Vec4, WorldPosition};

use crate::draw_lists::SurfaceKind;
use crate::geometry::{Geometry, MeshPart, Winding};
use crate::gpu_types::{
    GpuInstanceData, INSTANCE_FLAG_ALPHA_BLEND, INSTANCE_FLAG_ALPHA_MASK,
    INSTANCE_FLAG_CAST_SHADOW, INSTANCE_FLAG_CASTER_NEEDS_FRAGMENT, INSTANCE_FLAG_DOUBLE_SIDED,
    INSTANCE_FLAG_LIGHT_SOURCE, INSTANCE_FLAG_OVERRIDE_SHADING, INSTANCE_OVERRIDE_MODEL_SHIFT,
    MATERIAL_FLAG_ALPHA_BLEND, MATERIAL_FLAG_ALPHA_MASK, MATERIAL_FLAG_DOUBLE_SIDED,
    SHADING_MODEL_LIT_PBR, SHADING_MODEL_TOON, SHADING_MODEL_UNLIT, columns,
};
use crate::materials::{BuiltinMaterial, MaterialTable};
use crate::scene::{ObjectShape, RenderScene, SceneObject, ShadingOverride};

fn largest_scale(model: &Mat4) -> f32 {
    let length = |c: usize| model.0[c].xyz().length();
    length(0).max(length(1)).max(length(2)).max(0.001)
}

/// How an object stands before the camera, the same for all parts of its mesh.
struct ObjectFrame {
    model: Mat4,
    previous_model: Mat4,
    largest_scale: f32,
    winding: Winding,
}

impl ObjectFrame {
    fn new(object: &SceneObject, camera: WorldPosition, previous_camera: WorldPosition) -> Self {
        let model = object.camera_relative_model(camera);
        let mirrored = Mat3::from_mat4(&model).determinant() < 0.0;
        Self {
            previous_model: object.previous_camera_relative_model(previous_camera),
            largest_scale: largest_scale(&model),
            winding: if mirrored {
                Winding::Reversed
            } else {
                Winding::AsCooked
            },
            model,
        }
    }

    fn root(&self) -> Vec3 {
        self.model.0[3].xyz()
    }
}

fn bounding_sphere(object: &SceneObject, part: &MeshPart, frame: &ObjectFrame) -> Vec4 {
    let center = frame.model.transform_point(part.center);
    let radius = part.radius_m * frame.largest_scale;
    if let Some(wanted) = object.bounds_radius_m {
        return frame
            .root()
            .extend(wanted.max((center - frame.root()).length() + radius));
    }
    center.extend(radius)
}

fn overridden_shading_flags(shading: ShadingOverride) -> u32 {
    let model = match shading {
        ShadingOverride::FromMaterial => return 0,
        ShadingOverride::LitPbr => SHADING_MODEL_LIT_PBR,
        ShadingOverride::Unlit => SHADING_MODEL_UNLIT,
        ShadingOverride::Toon => SHADING_MODEL_TOON,
    };
    INSTANCE_FLAG_OVERRIDE_SHADING | model << INSTANCE_OVERRIDE_MODEL_SHIFT
}

fn material_flags(flags: u32) -> u32 {
    let mut instance = 0;
    for (material, meaning) in [
        (MATERIAL_FLAG_DOUBLE_SIDED, INSTANCE_FLAG_DOUBLE_SIDED),
        (MATERIAL_FLAG_ALPHA_BLEND, INSTANCE_FLAG_ALPHA_BLEND),
        (
            MATERIAL_FLAG_ALPHA_MASK,
            INSTANCE_FLAG_ALPHA_MASK | INSTANCE_FLAG_CASTER_NEEDS_FRAGMENT,
        ),
    ] {
        if flags & material != 0 {
            instance |= meaning;
        }
    }
    instance
}

/// The instances of a frame.
#[derive(Default)]
pub struct Instances {
    pub data: Vec<GpuInstanceData>,
    /// Which kinds of surfaces the main view has, by `SurfaceKind::index`.
    pub has_kind: [bool; SurfaceKind::COUNT],
    /// The places in `data` of what is selected in the tools.
    pub selected: Vec<u32>,
}

impl Instances {
    pub fn of_scene(
        scene: &RenderScene,
        previous_camera: WorldPosition,
        geometry: &Geometry,
        materials: &MaterialTable,
    ) -> Self {
        let mut instances = Self::default();
        for object in &scene.objects {
            let first = instances.data.len() as u32;
            let frame = ObjectFrame::new(object, scene.camera.world_origin, previous_camera);
            if let ObjectShape::Builtin { mesh, checker } = object.shape {
                let part = geometry.builtin(mesh, frame.winding);
                let material = if checker {
                    BuiltinMaterial::Checker
                } else {
                    BuiltinMaterial::Solid
                };
                instances.add(object, &frame, &part, material as u32, materials);
            }
            if scene.selected_entity_ids.contains(&object.entity_id) {
                instances
                    .selected
                    .extend(first..instances.data.len() as u32);
            }
        }
        instances
    }

    fn add(
        &mut self,
        object: &SceneObject,
        frame: &ObjectFrame,
        part: &MeshPart,
        material_index: u32,
        materials: &MaterialTable,
    ) {
        let material = materials.get(material_index);
        let mut flags = overridden_shading_flags(object.shading)
            | material.map_or(0, |material| material_flags(material.material_flags));
        if object.cast_shadows {
            flags |= INSTANCE_FLAG_CAST_SHADOW;
        }
        if object.source_of_light.is_some() {
            flags |= INSTANCE_FLAG_LIGHT_SOURCE;
        }
        if flags & INSTANCE_FLAG_ALPHA_BLEND == 0 {
            self.has_kind[SurfaceKind::of_instance(flags).index() as usize] = true;
        }
        let default = GpuInstanceData::default();
        self.data.push(GpuInstanceData {
            camera_relative_model: columns(&frame.model),
            previous_camera_relative_model: columns(&frame.previous_model),
            bounding_sphere: bounding_sphere(object, part, frame).to_array(),
            tint_color: object.tint_color.to_array(),
            shader_params: object.shader_params.to_array(),
            uv_scale: object.uv_scale.to_array(),
            emission_scale: object.emission_scale.to_array(),
            source_of_light: object.source_of_light.unwrap_or(default.source_of_light),
            first_index: part.first_index,
            index_count: part.index_count,
            base_vertex: part.base_vertex,
            material_index,
            flags,
            ..default
        });
    }
}
