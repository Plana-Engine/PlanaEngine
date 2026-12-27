//! Safe access to the ufbx library, which reads FBX files.

use std::ffi::{CStr, c_char};
use std::ops::Deref;
use std::ptr::NonNull;

use crate::ufbx_sys as sys;
pub use crate::ufbx_sys::{
    ufbx_anim as Anim, ufbx_anim_stack as AnimStack, ufbx_blend_channel as BlendChannel,
    ufbx_blend_deformer as BlendDeformer, ufbx_blend_shape as BlendShape, ufbx_face as Face,
    ufbx_material as Material, ufbx_material_fbx_maps__bindgen_ty_1__bindgen_ty_1 as FbxMaps,
    ufbx_material_map as MaterialMap,
    ufbx_material_pbr_maps__bindgen_ty_1__bindgen_ty_1 as PbrMaps, ufbx_mesh as Mesh,
    ufbx_mesh_part as MeshPart, ufbx_node as Node, ufbx_pose as Pose,
    ufbx_skin_cluster as SkinCluster, ufbx_skin_deformer as SkinDeformer, ufbx_texture as Texture,
    ufbx_texture_file as TextureFile,
};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec2 {
    pub x: f64,
    pub y: f64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec3 {
    pub x: f64,
    pub y: f64,
    pub z: f64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec4 {
    pub x: f64,
    pub y: f64,
    pub z: f64,
    pub w: f64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Quat {
    pub x: f64,
    pub y: f64,
    pub z: f64,
    pub w: f64,
}

/// Three axes and the position.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Matrix {
    pub columns: [Vec3; 4],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Transform {
    pub translation: Vec3,
    pub rotation: Quat,
    pub scale: Vec3,
}

impl Vec3 {
    pub fn to_array(self) -> [f64; 3] {
        [self.x, self.y, self.z]
    }
    pub fn scaled(self, by: f64) -> Self {
        Self {
            x: self.x * by,
            y: self.y * by,
            z: self.z * by,
        }
    }
    pub fn normalized(self) -> Self {
        // SAFETY: a plain calculation.
        unsafe { sys::ufbx_vec3_normalize(self) }
    }
}

impl Quat {
    pub fn to_array(self) -> [f64; 4] {
        [self.x, self.y, self.z, self.w]
    }
    /// This rotation or its negative, whichever is nearer to `reference`.
    pub fn nearest_to(self, reference: Self) -> Self {
        // SAFETY: a plain calculation.
        unsafe { sys::ufbx_quat_fix_antipodal(self, reference) }
    }
}

impl Transform {
    pub const IDENTITY: Self = Self {
        translation: Vec3 {
            x: 0.0,
            y: 0.0,
            z: 0.0,
        },
        rotation: Quat {
            x: 0.0,
            y: 0.0,
            z: 0.0,
            w: 1.0,
        },
        scale: Vec3 {
            x: 1.0,
            y: 1.0,
            z: 1.0,
        },
    };
}

// SAFETY of the calls below: each reads one matrix behind a reference and returns a value.
impl Matrix {
    pub fn multiply(&self, right: &Self) -> Self {
        unsafe { sys::ufbx_matrix_mul(self, right) }
    }
    pub fn inverse(&self) -> Self {
        unsafe { sys::ufbx_matrix_invert(self) }
    }
    pub fn determinant(&self) -> f64 {
        unsafe { sys::ufbx_matrix_determinant(self) }
    }
    pub fn for_normals(&self) -> Self {
        unsafe { sys::ufbx_matrix_for_normals(self) }
    }
    pub fn to_transform(&self) -> Transform {
        unsafe { sys::ufbx_matrix_to_transform(self) }
    }
    pub fn transform_position(&self, position: Vec3) -> Vec3 {
        unsafe { sys::ufbx_transform_position(self, position) }
    }
    pub fn transform_direction(&self, direction: Vec3) -> Vec3 {
        unsafe { sys::ufbx_transform_direction(self, direction) }
    }
}

macro_rules! value_lists {
    ($($list:ident => $item:ty),* $(,)?) => {
        $(impl Deref for sys::$list {
            type Target = [$item];
            fn deref(&self) -> &[$item] {
                // SAFETY: ufbx fills `count` items that live as long as the scene, which this list is borrowed from.
                if self.count == 0 { &[] } else { unsafe { std::slice::from_raw_parts(self.data, self.count) } }
            }
        })*
    };
}
value_lists! {
    ufbx_uint32_list => u32,
    ufbx_real_list => f64,
    ufbx_vec2_list => Vec2,
    ufbx_vec3_list => Vec3,
    ufbx_vec4_list => Vec4,
    ufbx_face_list => Face,
    ufbx_uv_set_list => sys::ufbx_uv_set,
    ufbx_mesh_part_list => MeshPart,
    ufbx_bone_pose_list => sys::ufbx_bone_pose,
    ufbx_skin_vertex_list => sys::ufbx_skin_vertex,
    ufbx_skin_weight_list => sys::ufbx_skin_weight,
    ufbx_texture_file_list => TextureFile,
}

/// The objects a list points at.
macro_rules! object_lists {
    ($($list:ident => $item:ty),* $(,)?) => {
        $(impl Deref for sys::$list {
            type Target = [Option<&'static $item>];
            fn deref(&self) -> &Self::Target {
                // SAFETY: as above, and `Option<&T>` has the layout of a pointer that may be null. The 'static inside
                // never leaves this module: `objects` shortens it to the borrow of the list.
                if self.count == 0 { &[] } else { unsafe { std::slice::from_raw_parts(self.data.cast(), self.count) } }
            }
        }
        impl sys::$list {
            pub fn objects(&self) -> impl DoubleEndedIterator<Item = &$item> + ExactSizeIterator {
                self.iter().map(|object| object.expect("ufbx leaves out objects that are not there"))
            }
            pub fn object(&self, index: usize) -> &$item {
                self[index].expect("ufbx leaves out objects that are not there")
            }
        })*
    };
}
object_lists! {
    ufbx_node_list => Node,
    ufbx_skin_cluster_list => SkinCluster,
    ufbx_skin_deformer_list => SkinDeformer,
    ufbx_blend_deformer_list => BlendDeformer,
    ufbx_blend_channel_list => BlendChannel,
    ufbx_pose_list => Pose,
    ufbx_material_list => Material,
    ufbx_texture_list => Texture,
    ufbx_anim_stack_list => AnimStack,
}

fn borrowed<'a, T>(pointer: *mut T) -> Option<&'a T> {
    // SAFETY: ufbx's pointers are null or valid while the scene lives; every caller returns the reference with the
    // lifetime of the object that holds the pointer.
    unsafe { pointer.as_ref() }
}

pub trait Element {
    fn element(&self) -> &sys::ufbx_element;
    fn name(&self) -> String {
        text(&self.element().name)
    }
    /// The object's place in the scene's list of its type.
    fn id(&self) -> u32 {
        self.element().typed_id
    }
}
macro_rules! elements {
    ($($object:ty),* $(,)?) => {
        $(impl Element for $object {
            fn element(&self) -> &sys::ufbx_element {
                // SAFETY: every one of these C structs starts with its ufbx_element.
                unsafe { &*std::ptr::from_ref(self).cast() }
            }
        })*
    };
}
elements!(Node, Mesh, Material, AnimStack, BlendChannel);

impl Node {
    pub fn parent(&self) -> Option<&Node> {
        borrowed(self.parent)
    }
    pub fn mesh(&self) -> Option<&Mesh> {
        borrowed(self.mesh)
    }
    pub fn has_bone(&self) -> bool {
        !self.bone.is_null()
    }
}

impl SkinCluster {
    /// ufbx.h marks this pointer as one that can be null.
    pub fn bone_node(&self) -> Option<&Node> {
        borrowed(self.bone_node)
    }
}

impl sys::ufbx_bone_pose {
    pub fn bone_node(&self) -> &Node {
        borrowed(self.bone_node).expect("ufbx never leaves this one null")
    }
}

impl BlendChannel {
    pub fn target_shape(&self) -> Option<&BlendShape> {
        borrowed(self.target_shape)
    }
}

impl BlendShape {
    /// The place of the vertex in the shape's lists.
    pub fn offset_index(&self, vertex: u32) -> Option<usize> {
        // SAFETY: reads this shape only.
        let index = unsafe { sys::ufbx_get_blend_shape_offset_index(self, vertex as usize) };
        (index != u32::MAX).then_some(index as usize)
    }
}

impl MaterialMap {
    pub fn texture(&self) -> Option<&Texture> {
        borrowed(self.texture)
    }
    // SAFETY of these two: the union holds four numbers under any name.
    pub fn color(&self) -> Vec3 {
        unsafe { *self.__bindgen_anon_1.value_vec3.as_ref() }
    }
    pub fn real(&self) -> f64 {
        unsafe { *self.__bindgen_anon_1.value_real.as_ref() }
    }
}

// SAFETY of these three: the union holds the maps under any name.
impl Material {
    pub fn is_double_sided(&self) -> bool {
        unsafe {
            self.features
                .__bindgen_anon_1
                .__bindgen_anon_1
                .double_sided
                .enabled
        }
    }
}

impl sys::ufbx_material_pbr_maps {
    pub fn maps(&self) -> &PbrMaps {
        unsafe { self.__bindgen_anon_1.__bindgen_anon_1.as_ref() }
    }
}

impl sys::ufbx_material_fbx_maps {
    pub fn maps(&self) -> &FbxMaps {
        unsafe { self.__bindgen_anon_1.__bindgen_anon_1.as_ref() }
    }
}

impl AnimStack {
    fn anim(&self) -> &Anim {
        borrowed(self.anim).expect("ufbx never leaves this one null")
    }
    /// A node's transform under its parent.
    pub fn transform_at(&self, node: &Node, time_sec: f64) -> Transform {
        // SAFETY: both belong to the same scene, which stays borrowed.
        unsafe { sys::ufbx_evaluate_transform(self.anim(), node, time_sec) }
    }
    pub fn blend_weight_at(&self, channel: &BlendChannel, time_sec: f64) -> f64 {
        // SAFETY: as above.
        unsafe { sys::ufbx_evaluate_blend_weight(self.anim(), channel, time_sec) }
    }
}

impl TextureFile {
    pub fn embedded(&self) -> &[u8] {
        let content = &self.content;
        // SAFETY: ufbx points at `size` bytes that live as long as the scene.
        if content.size == 0 {
            &[]
        } else {
            unsafe { std::slice::from_raw_parts(content.data.cast(), content.size) }
        }
    }
}

macro_rules! vertex_values {
    ($($values:ident => $item:ty),* $(,)?) => {
        $(impl sys::$values {
            /// The value of a mesh corner; zero where the file has none.
            pub fn at(&self, corner: u32) -> $item {
                usize::try_from(self.indices[corner as usize] as i32).map_or_else(|_| <$item>::default(), |at| self.values[at])
            }
        })*
    };
}
vertex_values! { ufbx_vertex_vec2 => Vec2, ufbx_vertex_vec3 => Vec3, ufbx_vertex_vec4 => Vec4 }

impl Mesh {
    /// Writes the corners of the face's triangles and returns them.
    pub fn triangulate<'a>(&self, face: u32, corners: &'a mut [u32]) -> &'a [u32] {
        let face = self.faces[face as usize];
        // SAFETY: ufbx writes no more than the length it is given.
        let triangles =
            unsafe { sys::ufbx_triangulate_face(corners.as_mut_ptr(), corners.len(), self, face) };
        &corners[..triangles as usize * 3]
    }
}

/// Joins vertices whose bytes are the same: `vertices` keeps one of each, and the result says which one each was.
pub fn generate_indices<V: bytemuck::Pod>(vertices: &mut Vec<V>) -> Vec<u32> {
    let mut indices = vec![0_u32; vertices.len()];
    let stream = sys::ufbx_vertex_stream {
        data: vertices.as_mut_ptr().cast(),
        vertex_count: vertices.len(),
        vertex_size: size_of::<V>(),
    };
    // SAFETY: the stream names all of `vertices`, which ufbx reorders in place; `indices` has one place for each.
    let count = unsafe {
        sys::ufbx_generate_indices(
            &raw const stream,
            1,
            indices.as_mut_ptr(),
            indices.len(),
            std::ptr::null(),
            std::ptr::null_mut(),
        )
    };
    vertices.truncate(count);
    indices
}

pub fn text(string: &sys::ufbx_string) -> String {
    if string.length == 0 {
        return String::new();
    }
    // SAFETY: ufbx points at `length` bytes that live as long as the scene.
    let bytes = unsafe { std::slice::from_raw_parts(string.data.cast::<u8>(), string.length) };
    String::from_utf8_lossy(bytes).into_owned()
}

pub struct Scene(NonNull<sys::ufbx_scene>);

impl Drop for Scene {
    fn drop(&mut self) {
        // SAFETY: this value owns the scene.
        unsafe { sys::ufbx_free_scene(self.0.as_ptr()) }
    }
}

impl Scene {
    /// Turns the file's axes and units into glTF's. Fails with ufbx's description of the fault.
    pub fn load(bytes: &[u8]) -> Result<Self, String> {
        // SAFETY: all-zero options are ufbx's defaults, and the scene keeps no pointer into `bytes`.
        unsafe {
            let mut options: sys::ufbx_load_opts = std::mem::zeroed();
            options.target_axes = sys::ufbx_axes_right_handed_y_up;
            options.target_unit_meters = 1.0;
            options.space_conversion =
                sys::ufbx_space_conversion::UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
            options.geometry_transform_handling =
                sys::ufbx_geometry_transform_handling::UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
            options.inherit_mode_handling =
                sys::ufbx_inherit_mode_handling::UFBX_INHERIT_MODE_HANDLING_COMPENSATE;
            options.use_blender_pbr_material = true;
            options.generate_missing_normals = true;
            options.normalize_normals = true;
            options.clean_skin_weights = true;
            let mut error: sys::ufbx_error = std::mem::zeroed();
            let scene = sys::ufbx_load_memory(
                bytes.as_ptr().cast(),
                bytes.len(),
                &raw const options,
                &raw mut error,
            );
            NonNull::new(scene).map(Self).ok_or_else(|| {
                let mut message = [0 as c_char; 512];
                sys::ufbx_format_error(message.as_mut_ptr(), message.len(), &raw const error);
                CStr::from_ptr(message.as_ptr())
                    .to_string_lossy()
                    .into_owned()
            })
        }
    }
    fn get(&self) -> &sys::ufbx_scene {
        // SAFETY: the scene lives until this value is dropped.
        unsafe { self.0.as_ref() }
    }
    fn lists(&self) -> &sys::ufbx_scene__bindgen_ty_1__bindgen_ty_1 {
        // SAFETY: the union holds the lists by type under any name.
        unsafe { &self.get().__bindgen_anon_1.__bindgen_anon_1 }
    }
    pub fn nodes(&self) -> &sys::ufbx_node_list {
        &self.lists().nodes
    }
    pub fn mesh_count(&self) -> usize {
        self.lists().meshes.count
    }
    pub fn skin_clusters(&self) -> &sys::ufbx_skin_cluster_list {
        &self.lists().skin_clusters
    }
    pub fn poses(&self) -> &sys::ufbx_pose_list {
        &self.lists().poses
    }
    pub fn materials(&self) -> &sys::ufbx_material_list {
        &self.lists().materials
    }
    pub fn anim_stacks(&self) -> &sys::ufbx_anim_stack_list {
        &self.lists().anim_stacks
    }
    pub fn texture_files(&self) -> &[TextureFile] {
        &self.get().texture_files
    }
    pub fn frames_per_second(&self) -> f64 {
        self.get().settings.frames_per_second
    }
}
