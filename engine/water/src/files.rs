//! The baked files of rivers and beaches, each read once.

use std::collections::BTreeMap;
use std::rc::Rc;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::sea_shore::SeaShoreMap;
use plana_asset::water_flow::WaterFlowMap;
use plana_core::asset_path::{AssetPath, PathKind};
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::files::Files;
use plana_world::query::Query;
use plana_world::world::Service;
use plana_world::world::params::SrvMut;

use crate::WaterKey;
use crate::components::{River, RiverFlow, RiverRuntime, SeaShore, SeaShoreRuntime};

pub struct WaterFiles {
    files: Rc<dyn Files>,
    assets: Arc<AssetManager>,
    manifest_revision: u64,
    rivers: BTreeMap<String, Option<Arc<RiverFlow>>>,
    shores: BTreeMap<String, Option<Arc<SeaShoreMap>>>,
}

impl Service for WaterFiles {
    const SERVICE_NAME: &'static str = "WaterService";
    type Key = WaterKey;
    type Saved = ();
    fn capture(&self) -> Result<()> {
        Ok(())
    }
    fn restore(&mut self, (): &()) -> Result<()> {
        Ok(())
    }
}

impl WaterFiles {
    pub fn new(files: Rc<dyn Files>, assets: Arc<AssetManager>) -> Self {
        Self {
            files,
            assets,
            manifest_revision: 0,
            rivers: BTreeMap::new(),
            shores: BTreeMap::new(),
        }
    }

    fn forget_old_files(&mut self) {
        let revision = self.assets.manifest_revision();
        if revision != self.manifest_revision {
            self.manifest_revision = revision;
            self.rivers.clear();
            self.shores.clear();
        }
    }

    fn read_cooked(&self, path: &str) -> Result<Vec<u8>> {
        let not_cooked = || Error::new(ErrorCode::NotFound, "it is not cooked");
        self.files
            .read(&self.assets.cooked_path(path).ok_or_else(not_cooked)?)
    }

    fn river(&mut self, path: &str) -> Option<Arc<RiverFlow>> {
        if let Some(known) = self.rivers.get(path) {
            return known.clone();
        }
        let map = self.read_cooked(path);
        let flow = map.and_then(|bytes| WaterFlowMap::read(&bytes)).map(|map| {
            let banks = map.find_banks().map(Arc::new);
            Arc::new(RiverFlow { map, banks })
        });
        let flow = flow.inspect_err(|error| {
            log::error!("The water flow '{path}' could not be loaded: {error}");
        });
        self.rivers.insert(path.to_owned(), flow.ok());
        self.rivers[path].clone()
    }

    fn shore(&mut self, path: &str) -> Option<Arc<SeaShoreMap>> {
        if let Some(known) = self.shores.get(path) {
            return known.clone();
        }
        let map = self.read_cooked(path);
        let map = map
            .and_then(|bytes| SeaShoreMap::read(&bytes))
            .map(Arc::new);
        let map = map.inspect_err(|error| {
            log::error!("The sea shore '{path}' could not be loaded: {error}");
        });
        self.shores.insert(path.to_owned(), map.ok());
        self.shores[path].clone()
    }
}

fn set_path<K: PathKind>(path: &AssetPath<K>) -> Option<&str> {
    path.is_set().then(|| path.as_str())
}

pub(crate) fn load_flows(
    mut files: SrvMut<WaterFiles>,
    mut rivers: Query<(&River, &mut RiverRuntime)>,
    mut beaches: Query<(&SeaShore, &mut SeaShoreRuntime)>,
) {
    files.forget_old_files();
    for (river, loaded) in &mut rivers {
        loaded.flow = set_path(&river.flow).and_then(|path| files.river(path));
    }
    for (beach, loaded) in &mut beaches {
        loaded.map = set_path(&beach.shore).and_then(|path| files.shore(path));
    }
}
