//! What moved since the last drawn frame.

use std::collections::HashMap;
use std::sync::Arc;

use plana_anim::runtime::MorphWeight;
use plana_core::math::Mat4;
use plana_render::scene::{BonePaletteList, BonePaletteSlice, Placement, Poses, SceneObject};
use plana_world::skinning::SkinningPalette;
use rayon::prelude::*;

/// An entity and a part of it.
type PartKey = (u64, u32);

/// Where the objects of a frame stood. Frames draw mostly the same objects in the same order, so the one that is asked
/// for next is mostly the next in the list.
#[derive(Default)]
struct DrawnPlacements {
    list: Vec<(PartKey, Placement)>,
    next: usize,
    /// Made once an object is not where it was expected.
    places: HashMap<PartKey, usize>,
}

impl DrawnPlacements {
    fn clear(&mut self) {
        self.list.clear();
        self.places.clear();
        self.next = 0;
    }

    fn find(&mut self, key: PartKey) -> Option<Placement> {
        /// So many objects can be gone before the list is searched in another way.
        const LOOK_AHEAD: usize = 8;
        let ahead = self.list.iter().enumerate().skip(self.next);
        let near = ahead.take(LOOK_AHEAD).find(|(_, (known, _))| *known == key);
        let place = match near {
            Some((place, _)) => place,
            None => self.search(key)?,
        };
        self.next = place + 1;
        Some(self.list[place].1)
    }

    fn search(&mut self, key: PartKey) -> Option<usize> {
        if self.places.is_empty() {
            let keys = self.list.iter().enumerate();
            self.places
                .extend(keys.map(|(place, (key, _))| (*key, place)));
        }
        self.places.get(&key).copied()
    }
}

#[derive(Default)]
struct DrawnFrame {
    placements: DrawnPlacements,
    morph_weights: HashMap<u64, Vec<MorphWeight>>,
    poses: Option<Poses>,
}

impl DrawnFrame {
    fn clear(&mut self) {
        self.placements.clear();
        self.morph_weights.clear();
        self.poses = None;
    }
}

struct SharedPalettes {
    made_from: Vec<(u64, SkinningPalette)>,
    list: Arc<BonePaletteList>,
}

#[derive(Default)]
pub struct MotionHistory {
    records: bool,
    previous: DrawnFrame,
    next: DrawnFrame,
    /// Scenes share these lists. One that no scene holds any more is filled again.
    palettes: Vec<SharedPalettes>,
}

impl MotionHistory {
    /// `records`: whether `commit` makes this extraction the last drawn frame.
    pub fn begin(&mut self, records: bool) {
        self.records = records;
        self.previous.placements.next = 0;
        self.next.clear();
    }

    pub fn commit(&mut self) {
        if self.records {
            std::mem::swap(&mut self.previous, &mut self.next);
            self.next.clear();
        }
    }

    pub fn clear(&mut self) {
        self.previous.clear();
        self.next.clear();
    }

    pub fn previous_object_count(&self) -> usize {
        self.previous.placements.list.len()
    }

    pub fn track(&mut self, object: &mut SceneObject, part: u32) {
        let key = (object.entity_id, part);
        object.previous_placement = self.previous.placements.find(key);
        if self.records {
            self.next.placements.list.push((key, object.placement));
        }
    }

    /// None before the first drawn frame with poses.
    pub fn previous_poses(&self) -> Option<&Poses> {
        self.previous.poses.as_ref()
    }
    pub fn record_poses(&mut self, poses: &Poses) {
        if self.records {
            self.next.poses = Some(poses.clone());
        }
    }

    /// None when the last frame did not draw the pose.
    pub fn previous_morph_weights(&self, pose_key: u64) -> Option<&[MorphWeight]> {
        self.previous
            .morph_weights
            .get(&pose_key)
            .map(Vec::as_slice)
    }
    pub fn record_morph_weights(&mut self, pose_key: u64, weights: &[MorphWeight]) {
        if self.records {
            self.next.morph_weights.insert(pose_key, weights.to_vec());
        }
    }

    /// One list of the palettes, which are sorted by their keys. The same poses give the same list: frames between the
    /// same ticks share it, and the poses a tick starts from are the list of the tick before.
    pub fn share_palettes(
        &mut self,
        palettes: Vec<(u64, SkinningPalette)>,
    ) -> Arc<BonePaletteList> {
        let has_same_poses =
            |shared: &&SharedPalettes| {
                shared.made_from.len() == palettes.len()
                    && shared.made_from.iter().zip(&palettes).all(
                        |((old_key, old), (key, palette))| {
                            old_key == key && old.is_same_pose(palette)
                        },
                    )
            };
        if let Some(shared) = self.palettes.iter().find(has_same_poses) {
            return shared.list.clone();
        }
        let free = self
            .palettes
            .iter_mut()
            .position(|shared| Arc::get_mut(&mut shared.list).is_some());
        let mut list = free.map_or_else(Arc::default, |free| self.palettes.swap_remove(free).list);
        fill_palettes(Arc::make_mut(&mut list), &palettes);
        self.palettes.push(SharedPalettes {
            made_from: palettes,
            list: list.clone(),
        });
        list
    }
}

fn fill_palettes(list: &mut BonePaletteList, palettes: &[(u64, SkinningPalette)]) {
    const MIN_POSES_PER_JOB: usize = 32;
    list.slices.clear();
    let mut offset = 0;
    for (pose_key, palette) in palettes {
        let count = palette.matrices().len() as u32;
        list.slices.push(BonePaletteSlice {
            pose_key: *pose_key,
            offset,
            count,
        });
        offset += count;
    }
    list.matrices.resize(offset as usize, Mat4::IDENTITY);
    let mut left = list.matrices.as_mut_slice();
    let mut copies = Vec::with_capacity(palettes.len());
    for (_, palette) in palettes {
        let (to, rest) = left.split_at_mut(palette.matrices().len());
        copies.push((to, palette.matrices()));
        left = rest;
    }
    copies
        .into_par_iter()
        .with_min_len(MIN_POSES_PER_JOB)
        .for_each(|(to, from)| to.copy_from_slice(from));
}
