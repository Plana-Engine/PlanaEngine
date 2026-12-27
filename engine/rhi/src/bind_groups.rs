//! Binding groups that frames share, because making one takes longer than recording the draw call that needs it.

use std::collections::HashMap;

/// A resource of a group. Two are equal when they are the same one on the graphics card.
#[derive(Clone, PartialEq, Eq, Hash)]
enum Bound {
    View(wgpu::TextureView),
    Buffer(wgpu::Buffer),
    Sampler(wgpu::Sampler),
}

impl Bound {
    /// `None` for what is long or changes in every frame: groups with it are made anew.
    fn of(resource: &wgpu::BindingResource<'_>) -> Option<Self> {
        match resource {
            wgpu::BindingResource::TextureView(view) => Some(Self::View((*view).clone())),
            wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                buffer,
                offset: 0,
                size: None,
            }) => Some(Self::Buffer((*buffer).clone())),
            wgpu::BindingResource::Sampler(sampler) => Some(Self::Sampler((*sampler).clone())),
            _ => None,
        }
    }
}

struct SharedGroup {
    group: wgpu::BindGroup,
    last_used: u64,
}

#[derive(Default)]
pub(crate) struct BindGroups {
    groups: HashMap<(wgpu::BindGroupLayout, Vec<Bound>), SharedGroup>,
    frame: u64,
}

impl BindGroups {
    /// Passes with a picture for each of the last frames come back to the same group only after some frames.
    const UNUSED_FRAMES: u64 = 4;

    /// The entries fill the bindings of the layout in their order.
    pub fn get(
        &mut self,
        device: &wgpu::Device,
        label: &str,
        layout: &wgpu::BindGroupLayout,
        entries: &[wgpu::BindGroupEntry<'_>],
    ) -> wgpu::BindGroup {
        let make = || {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some(label),
                layout,
                entries,
            })
        };
        let bound = entries.iter().map(|entry| Bound::of(&entry.resource));
        let Some(bound) = bound.collect::<Option<Vec<_>>>() else {
            return make();
        };
        let shared = self
            .groups
            .entry((layout.clone(), bound))
            .or_insert_with(|| SharedGroup {
                group: make(),
                last_used: 0,
            });
        shared.last_used = self.frame;
        shared.group.clone()
    }

    /// Lets go of groups, and so of their textures and buffers, that no frame used lately.
    pub fn end_frame(&mut self) {
        self.frame += 1;
        let oldest = self.frame.saturating_sub(Self::UNUSED_FRAMES);
        self.groups.retain(|_, shared| shared.last_used >= oldest);
    }
}
