//! The only place that talks to Vulkan. wgpu cannot turn on `scalarBlockLayout`, which gives the shaders the memory
//! layout of Rust's `repr(C)`, and takes SPIR-V as it is only on the caller's word.
#![allow(unsafe_code)]

use std::borrow::Cow;

use ash::vk;
use plana_core::error::{Error, ErrorCode, Result};
use wgpu::hal::api::Vulkan;

use crate::reflection::EntryPoint;

fn device_lost(error: impl std::fmt::Display) -> Error {
    Error::new(
        ErrorCode::DeviceLost,
        format!("The graphics device could not be opened: {error}"),
    )
}

pub fn open_device(
    adapter: &wgpu::Adapter,
    mut description: wgpu::DeviceDescriptor<'_>,
) -> Result<(wgpu::Device, wgpu::Queue)> {
    let mut layout =
        vk::PhysicalDeviceScalarBlockLayoutFeatures::default().scalar_block_layout(true);
    // SAFETY: the callback only adds a feature, which every desktop driver has supported since Vulkan 1.2, and the
    // device goes to the adapter that opened it, with the same features and limits. Ray queries, the one experimental
    // feature, only run on structures that wgpu or this file has built.
    unsafe {
        description.experimental_features = wgpu::ExperimentalFeatures::enabled();
        let opened = adapter
            .as_hal::<Vulkan>()
            .ok_or_else(|| device_lost("it is not a Vulkan device"))?
            .open_with_callback(
                description.required_features,
                &description.required_limits,
                &description.memory_hints,
                Some(Box::new(|arguments| {
                    *arguments.create_info = arguments.create_info.push_next(&mut layout);
                })),
            )
            .map_err(device_lost)?;
        adapter
            .create_device_from_hal(opened, &description)
            .map_err(device_lost)
    }
}

pub fn create_shader_module(
    device: &wgpu::Device,
    label: &str,
    spirv: &[u32],
    entry_points: &[EntryPoint],
) -> wgpu::ShaderModule {
    let entry_points: Vec<_> = entry_points
        .iter()
        .map(|entry| wgpu::PassthroughShaderEntryPoint {
            name: Cow::Borrowed(entry.name.as_str()),
            workgroup_size: entry.group_size,
        })
        .collect();
    // SAFETY: the words come from the Slang compiler, and `pipelines` makes the layouts from the same build.
    unsafe {
        device.create_shader_module_passthrough(wgpu::ShaderModuleDescriptorPassthrough {
            label: Some(label),
            entry_points: entry_points.into(),
            spirv: Some(Cow::Borrowed(spirv)),
            ..Default::default()
        })
    }
}
