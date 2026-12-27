//! The joints of a model, its hanging cloth and its MMD rig.

use crate::format::{
    AssetKind, ClothUnderlay, ClothVertex, Container, MAX_SKELETON_JOINTS, SkeletonHeader,
    SkeletonJointRecord, SkinnedVertex, chunk,
};
use crate::metadata::{all_finite, name_at};
use crate::mmd_rig::MmdRig;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Mat4, Quat, Vec3, safe_normalize_quat};
use plana_core::uuid::Uuid;

#[derive(Clone, Debug)]
pub struct Joint {
    pub name: String,
    /// Always before the joint itself.
    pub parent: Option<u32>,
    pub bind_translation: Vec3,
    pub bind_rotation: Quat,
    pub bind_scale: Vec3,
    pub inverse_bind_matrix: Mat4,
}

impl Default for Joint {
    fn default() -> Self {
        Self {
            name: String::new(),
            parent: None,
            bind_translation: Vec3::ZERO,
            bind_rotation: Quat::IDENTITY,
            bind_scale: Vec3::splat(1.0),
            inverse_bind_matrix: Mat4::IDENTITY,
        }
    }
}

/// The hanging cloth of a model. Its vertices move the drawn mesh as joints that stand after the skeleton's own.
#[derive(Clone, Debug, Default)]
pub struct Cloth {
    pub vertices: Vec<ClothVertex>,
    pub indices: Vec<u32>,
    pub underlay: Vec<ClothUnderlay>,
}

impl Cloth {
    fn read(container: &Container, joint_count: u32) -> Result<Self> {
        let cloth = Self {
            vertices: container.optional_array(chunk::CLOTH_VERTICES)?,
            indices: container.optional_array(chunk::CLOTH_INDICES)?,
            underlay: container.optional_array(chunk::CLOTH_UNDERLAY)?,
        };
        let is_on_skeleton = |skin: &SkinnedVertex| {
            skin.joints
                .iter()
                .all(|&joint| u32::from(joint) < joint_count)
        };
        if !cloth
            .vertices
            .iter()
            .all(|vertex| is_on_skeleton(&vertex.skin))
            || !cloth
                .underlay
                .iter()
                .all(|point| is_on_skeleton(&point.skin))
        {
            bail!("a cloth point names a joint past the skeleton");
        }
        if !cloth.indices.len().is_multiple_of(3)
            || cloth
                .indices
                .iter()
                .any(|&index| index as usize >= cloth.vertices.len())
        {
            bail!("the cloth triangles are malformed");
        }
        Ok(cloth)
    }

    pub fn is_empty(&self) -> bool {
        self.vertices.is_empty()
    }
}

#[derive(Clone, Debug, Default)]
pub struct Skeleton {
    pub logical_path: String,
    pub content_hash: Uuid,
    pub root_joint_index: u32,
    pub joints: Vec<Joint>,
    pub mmd_rig: MmdRig,
    pub cloth: Cloth,
}

impl Joint {
    fn from_record(record: &SkeletonJointRecord, index: usize, names: &[u8]) -> Result<Self> {
        let parent = u32::try_from(record.parent_index).ok();
        if record.parent_index < -1 || parent.is_some_and(|parent| parent as usize >= index) {
            bail!(
                "joint {index} has parent {}, but a parent comes before its children",
                record.parent_index
            );
        }
        if !all_finite(&record.bind_translation)
            || !all_finite(&record.bind_rotation_xyzw)
            || !all_finite(&record.bind_scale)
            || !all_finite(&record.inverse_bind_column_major)
        {
            bail!("joint {index} has a bind pose that is not finite");
        }
        Ok(Self {
            name: name_at(names, record.name_offset, record.name_length),
            parent,
            bind_translation: record.bind_translation.into(),
            bind_rotation: safe_normalize_quat(Quat::from_array(record.bind_rotation_xyzw)),
            bind_scale: record.bind_scale.into(),
            inverse_bind_matrix: Mat4::from_cols_array(&record.inverse_bind_column_major),
        })
    }
}

impl Skeleton {
    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Skeleton])?;
        let header: SkeletonHeader = container.record(chunk::SKELETON_HEADER)?;
        let joint_count = header.joint_count;
        if joint_count == 0 || joint_count as usize > MAX_SKELETON_JOINTS {
            bail!("the joint count is out of range");
        }
        let records: Vec<SkeletonJointRecord> =
            container.array(chunk::SKELETON_JOINTS, joint_count.into())?;
        let names = container.chunk(chunk::SKELETON_NAMES).unwrap_or_default();
        let cloth = Cloth::read(&container, joint_count)?;
        let joints = records
            .iter()
            .enumerate()
            .map(|(index, record)| Joint::from_record(record, index, names));
        let rig = container
            .chunk(chunk::SKELETON_MMD_RIG)
            .filter(|bytes| !bytes.is_empty());
        Ok(Self {
            logical_path: logical_path.to_owned(),
            content_hash: container.content_hash(),
            root_joint_index: header.root_joint_index.min(joint_count - 1),
            joints: joints.collect::<Result<_>>()?,
            mmd_rig: rig.map_or_else(
                || Ok(MmdRig::default()),
                |text| MmdRig::from_json_text(text, joint_count),
            )?,
            cloth,
        })
    }

    pub fn find_joint(&self, name: &str) -> Option<u32> {
        self.joints
            .iter()
            .position(|joint| joint.name == name)
            .map(|index| index as u32)
    }

    /// The joint with that name, or for an empty name the index it already had.
    pub(crate) fn resolve_joint(&self, name: &str, index: Option<u32>) -> Option<u32> {
        if name.is_empty() {
            index.filter(|&index| (index as usize) < self.joints.len())
        } else {
            self.find_joint(name)
        }
    }

    pub fn bind_model_matrices(&self) -> Vec<Mat4> {
        let mut matrices: Vec<Mat4> = Vec::with_capacity(self.joints.len());
        for joint in &self.joints {
            let local = Mat4::from_scale_rotation_translation(
                joint.bind_scale,
                joint.bind_rotation,
                joint.bind_translation,
            );
            matrices.push(
                joint
                    .parent
                    .map_or(local, |parent| matrices[parent as usize] * local),
            );
        }
        matrices
    }
}
