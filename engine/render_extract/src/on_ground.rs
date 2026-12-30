//! What lies and grows on the ground.

use plana_render::scene::RenderScene;

use crate::frame::AssetAccess;
use crate::ground::{GroundMeshes, Grounds};
use crate::ground_cover::{Covers, DrawnCovers, GrowingThings, ThingsAround};
use crate::snow_ground::SnowSquares;

#[derive(Default)]
pub(crate) struct OnGround {
    grounds: Grounds,
    covers: DrawnCovers,
    snow: SnowSquares,
}

impl OnGround {
    /// Lays the snow; the plants are asked for with the meshes that they are copies of.
    pub fn follow<'a, 'w>(
        &'a mut self,
        meshes: &GroundMeshes,
        covers: &'a Covers<'w>,
        assets: &AssetAccess,
        scene: &mut RenderScene,
    ) -> GrowingThings<'a, 'w> {
        self.grounds.update(meshes, assets);
        self.snow.lay_snow(&self.grounds, scene);
        self.covers.forget_removed(covers);
        GrowingThings {
            drawn: &mut self.covers,
            around: ThingsAround {
                covers,
                grounds: &self.grounds,
                camera: scene.camera.world_origin,
                wait: assets.wait,
            },
        }
    }
}
