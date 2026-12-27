//! What the shaders look up for the local lights and the decals.

use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, StorageBuffer};

use crate::camera::Camera;
use crate::decals::Decals;
use crate::gpu_types::{GpuDecal, GpuLocalLight, GpuLocalShadow, GpuSceneGlobals};
use crate::light_clusters::{ClusterGrid, Clusters};
use crate::local_lights::LocalLights;
use crate::textures::create_texture;

struct ClusterBuffers {
    clusters: Clusters,
    ranges: StorageBuffer<[u32; 2]>,
    items: StorageBuffer<u32>,
}

impl ClusterBuffers {
    fn new(gpu: &Gpu, ranges: &'static str, items: &'static str) -> Self {
        Self {
            clusters: Clusters::new(ClusterGrid::default()),
            ranges: StorageBuffer::new(gpu, ranges),
            items: StorageBuffer::new(gpu, items),
        }
    }

    fn write(&mut self, gpu: &Gpu) {
        self.ranges.write(gpu, &self.clusters.ranges);
        self.items.write(gpu, &self.clusters.items);
    }
}

pub struct LightBuffers {
    lights: StorageBuffer<GpuLocalLight>,
    shadows: StorageBuffer<GpuLocalShadow>,
    light_clusters: ClusterBuffers,
    decals: StorageBuffer<GpuDecal>,
    decal_clusters: ClusterBuffers,
    area_light_table: wgpu::TextureView,
}

impl LightBuffers {
    pub fn new(gpu: &Gpu) -> Self {
        Self {
            lights: StorageBuffer::new(gpu, "local lights"),
            shadows: StorageBuffer::new(gpu, "local shadows"),
            light_clusters: ClusterBuffers::new(gpu, "light clusters", "lights of clusters"),
            decals: StorageBuffer::new(gpu, "decals"),
            decal_clusters: ClusterBuffers::new(gpu, "decal clusters", "decals of clusters"),
            area_light_table: area_light_table(gpu),
        }
    }

    /// Fills in the globals that go with the buffers.
    pub fn write(
        &mut self,
        gpu: &Gpu,
        camera: &Camera,
        lights: &LocalLights,
        decals: &Decals,
        globals: &mut GpuSceneGlobals,
    ) {
        lights.fill_clusters(camera, &mut self.light_clusters.clusters);
        lights.fill_globals(globals, &self.light_clusters.clusters);
        self.lights.write(gpu, &lights.lights);
        self.shadows.write(gpu, &lights.shadows());
        self.light_clusters.write(gpu);
        decals.fill_clusters(camera, &mut self.decal_clusters.clusters);
        decals.fill_globals(globals);
        self.decals.write(gpu, &decals.decals);
        self.decal_clusters.write(gpu);
    }

    /// The lights that the most expensive pixels add up.
    pub fn most_lights_in_cluster(&self) -> u32 {
        let ranges = self.light_clusters.clusters.ranges.iter();
        ranges.map(|&[_, count]| count).max().unwrap_or(0)
    }

    /// Of the group with the scene.
    pub fn bindings(&self) -> [(&'static str, BindResource<'_>); 7] {
        [
            ("LocalLights", (&self.lights.buffer).into()),
            ("ClusterGrid", (&self.light_clusters.ranges.buffer).into()),
            (
                "ClusterLightIndices",
                (&self.light_clusters.items.buffer).into(),
            ),
            ("LocalShadows", (&self.shadows.buffer).into()),
            ("Decals", (&self.decals.buffer).into()),
            (
                "DecalClusterGrid",
                (&self.decal_clusters.ranges.buffer).into(),
            ),
            (
                "DecalClusterIndices",
                (&self.decal_clusters.items.buffer).into(),
            ),
        ]
    }

    pub fn area_light_table(&self) -> &wgpu::TextureView {
        &self.area_light_table
    }
}

/// How a surface of each roughness mirrors a light with an area, as AreaLights.slang reads it.
fn area_light_table(gpu: &Gpu) -> wgpu::TextureView {
    const HEADER_BYTES: usize = 148;
    let file = include_bytes!("../shaders/AreaLightGgx.dds");
    let texels = &file[HEADER_BYTES..];
    let format = wgpu::TextureFormat::Rgba16Float;
    create_texture(gpu, "area light table", (192, 64), format, &[texels])
        .create_view(&wgpu::TextureViewDescriptor::default())
}
