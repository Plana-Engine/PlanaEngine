//! Where releases come from.

use std::path::Path;
use std::sync::atomic::AtomicBool;

use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::download::{download, fetch_text};

use crate::manifest::ReleaseAsset;
use crate::signature::{RELEASE_PUBLIC_KEY, is_signature_valid};

/// GitHub answers with a redirect to its file host.
const RELEASES: &str = "https://github.com/Plana-Engine/PlanaEngine/releases";

/// GitHub in the launcher, a folder in tests. Called on the session's worker thread.
pub trait ReleaseSource: Send + Sync {
    /// The text of the newest release's `manifest.json`, once its signature proves that we made it. `NotFound` when
    /// the releases cannot be reached, `Unsupported` without that proof.
    fn fetch_latest_manifest(&self, stop: &AtomicBool) -> Result<String>;

    /// Appends what `target` lacks of `asset`. `on_bytes` gets the size of each piece as it arrives. `Cancelled` once
    /// `stop` is set, which leaves the partial file to continue from.
    fn download(
        &self,
        asset: &ReleaseAsset,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()>;
}

pub struct GitHubReleases;

impl ReleaseSource for GitHubReleases {
    fn fetch_latest_manifest(&self, stop: &AtomicBool) -> Result<String> {
        let url = format!("{RELEASES}/latest/download/manifest.json");
        let manifest = fetch_text(&url, stop)?;
        let signature = fetch_text(&format!("{url}.sig"), stop)?;
        if !is_signature_valid(&manifest, &signature, RELEASE_PUBLIC_KEY) {
            return Err(Error::new(
                ErrorCode::Unsupported,
                "the newest release is not signed with our key",
            ));
        }
        Ok(manifest)
    }

    fn download(
        &self,
        asset: &ReleaseAsset,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()> {
        let (tag, name) = (&asset.release_tag, &asset.file_name);
        let url = format!("{RELEASES}/download/{tag}/{name}");
        download(&url, target, stop, on_bytes)
    }
}
