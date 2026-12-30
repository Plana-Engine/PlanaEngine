//! Brings assets to the GPU, a limited amount in each frame so that none takes long.

use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::lease::{Lease, LoadState};
use plana_rhi::Gpu;

/// What a frame uploads for: how much it takes at most, unless a single asset is larger.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(usize)]
pub enum UploadPace {
    /// Writing more than this takes milliseconds of a frame that people see move.
    Playing = 4 << 20,
    /// Behind a loading screen.
    Loading = 16 << 20,
}

#[derive(Debug)]
pub struct UploadBudget {
    pace: UploadPace,
    pub frame_bytes: usize,
    /// Something that this frame needs is still loading, or has to wait for the next frame.
    pub has_assets_left: bool,
    /// In all frames.
    pub upload_count: u64,
}

impl Default for UploadBudget {
    fn default() -> Self {
        Self {
            pace: UploadPace::Playing,
            frame_bytes: 0,
            has_assets_left: false,
            upload_count: 0,
        }
    }
}

impl UploadBudget {
    pub fn begin_frame(&mut self, pace: UploadPace) {
        self.pace = pace;
        self.frame_bytes = 0;
        self.has_assets_left = false;
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Urgency {
    /// What is not there yet is drawn in a later frame.
    WhenReady,
    /// The frame waits for it.
    Now,
}

/// When something was last looked up, and how.
#[derive(Clone, Copy, Debug, Default)]
pub struct LookedUp(Option<(u64, Urgency)>);

impl LookedUp {
    pub fn at(frame: u64, urgency: Urgency) -> Self {
        Self(Some((frame, urgency)))
    }
    pub fn is_enough_for(self, frame: u64, urgency: Urgency) -> bool {
        self.0
            .is_some_and(|(last, how)| last == frame && (how == Urgency::Now || how == urgency))
    }
}

/// What it takes to upload assets.
pub struct Uploads<'a> {
    pub gpu: &'a Gpu,
    pub assets: &'a AssetManager,
    pub budget: &'a mut UploadBudget,
    pub urgency: Urgency,
}

/// An asset and whether the GPU has it.
pub struct AssetInUse<T: LoadedAsset> {
    lease: Lease<T>,
    pub is_uploaded: bool,
}

impl<T: LoadedAsset> AssetInUse<T> {
    pub fn new(assets: &AssetManager, key: &str) -> Self {
        Self {
            lease: assets.load(key),
            is_uploaded: false,
        }
    }

    /// Moves on to the new asset when a changed one took the place of the old one.
    pub fn update(&mut self, uploads: &mut Uploads<'_>, key: &str) {
        if self.lease.state() == LoadState::Unloaded {
            *self = Self::new(uploads.assets, key);
        }
        if uploads.urgency == Urgency::Now {
            self.lease.wait();
        }
        uploads.budget.has_assets_left |= self.lease.state() == LoadState::Loading;
    }

    pub fn get(&self) -> Option<&std::sync::Arc<T>> {
        self.lease.get()
    }
}

impl Uploads<'_> {
    /// Counts the bytes when this frame may upload them.
    pub fn take(&mut self, bytes: usize) -> bool {
        let budget = &mut *self.budget;
        let fits = budget.frame_bytes == 0 || budget.frame_bytes + bytes <= budget.pace as usize;
        if fits || self.urgency == Urgency::Now {
            budget.frame_bytes += bytes;
            budget.upload_count += 1;
            return true;
        }
        budget.has_assets_left = true;
        false
    }
}
