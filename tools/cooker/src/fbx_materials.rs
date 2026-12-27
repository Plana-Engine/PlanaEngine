//! The materials and textures of an FBX file.

use std::collections::BTreeMap;
use std::path::Path;

use ufbx::{Material, MaterialMap, MaterialPbrMaps, SceneRoot, Texture, Vec3};

use crate::fbx::find_texture_file;
use crate::glb_writer::GlbWriter;
use crate::texture::{DecodedImage, Pixels, decode_image};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math;
use plana_platform::disk::{path_text, read_file};

/// The image a material map shows. A layered or procedural texture shows its first image.
fn image_of(map: &MaterialMap) -> Option<&Texture> {
    let texture = map.texture.as_deref().filter(|_| map.texture_enabled)?;
    if texture.has_file {
        return Some(texture);
    }
    texture.file_textures.first().map(|first| &**first)
}

fn show_same_image(left: Option<&Texture>, right: Option<&Texture>) -> bool {
    matches!((left, right), (Some(left), Some(right)) if left.file_index == right.file_index)
}

struct GrayImage {
    width: u32,
    height: u32,
    rgba: Vec<u8>,
}

/// Roughness and metalness come as two gray images; glTF wants them in the green and blue of one.
fn encode_roughness_metal_tga(roughness: Option<&GrayImage>, metal: Option<&GrayImage>) -> Vec<u8> {
    const UNCOMPRESSED_COLOR: u8 = 2;
    const BITS_PER_PIXEL: u8 = 24;
    const TOP_ROW_FIRST: u8 = 0x20;
    let width = roughness
        .map_or(1, |image| image.width)
        .max(metal.map_or(1, |image| image.width));
    let height = roughness
        .map_or(1, |image| image.height)
        .max(metal.map_or(1, |image| image.height));
    let sample = |image: Option<&GrayImage>, x: u32, y: u32| {
        let Some(image) = image else {
            return 255;
        };
        let column = x as usize * image.width as usize / width as usize;
        let row = y as usize * image.height as usize / height as usize;
        image.rgba[(row * image.width as usize + column) * 4]
    };
    let mut tga = vec![0, 0, UNCOMPRESSED_COLOR, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    tga.extend([
        (width & 0xFF) as u8,
        (width >> 8) as u8,
        (height & 0xFF) as u8,
        (height >> 8) as u8,
    ]);
    tga.extend([BITS_PER_PIXEL, TOP_ROW_FIRST]);
    tga.reserve(width as usize * height as usize * 3);
    for y in 0..height {
        for x in 0..width {
            tga.extend([sample(metal, x, y), sample(roughness, x, y), 255]);
        }
    }
    tga
}

fn mime_type_of(image: &[u8]) -> &'static str {
    if image.starts_with(b"\x89PNG") {
        "image/png"
    } else if image.starts_with(b"\xFF\xD8\xFF") {
        "image/jpeg"
    } else {
        "application/octet-stream"
    }
}

struct MaterialWriter<'a> {
    scene: &'a SceneRoot,
    fbx_file: &'a Path,
    glb: &'a mut GlbWriter,
    texture_of_file: BTreeMap<u32, Option<u32>>,
}

impl MaterialWriter<'_> {
    fn write(&mut self, material: &Material) {
        let pbr = &material.pbr;
        let base_image = image_of(&pbr.base_color);
        let mut surface = self.write_roughness_metal(pbr);
        // A connected texture replaces the color beside it.
        let mut base_color = [1.0_f32; 4];
        if let Some(texture) = self.texture_for(base_image) {
            surface.set("baseColorTexture", json_object! { "index": texture });
        } else if pbr.base_color.has_value {
            let strength = if pbr.base_factor.has_value {
                pbr.base_factor.value_vec4.x
            } else {
                1.0
            } as f32;
            let color = pbr.base_color.value_vec4;
            base_color = [
                color.x as f32 * strength,
                color.y as f32 * strength,
                color.z as f32 * strength,
                1.0,
            ];
        }

        let mut out = json_object! { "name": &*material.element.name, "doubleSided": material.features.double_sided.enabled };
        write_opacity(material, base_image, &mut base_color, &mut out);
        surface.set("baseColorFactor", base_color.to_vec());
        out.set("pbrMetallicRoughness", surface);
        self.write_emission(pbr, &mut out);
        // 3ds Max writes a normal map as a bump map.
        let normal_image = image_of(&pbr.normal_map).or_else(|| image_of(&material.fbx.bump));
        if let Some(normal) = self.texture_for(normal_image) {
            out.set("normalTexture", json_object! { "index": normal });
        }
        if let Some(occlusion) = self.texture_for(image_of(&pbr.ambient_occlusion)) {
            out.set("occlusionTexture", json_object! { "index": occlusion });
        }
        self.glb.append("materials", out);
    }

    fn write_emission(&mut self, pbr: &MaterialPbrMaps, out: &mut Json) {
        let texture = self.texture_for(image_of(&pbr.emission_color));
        let mut color = if pbr.emission_color.has_value {
            let color = pbr.emission_color.value_vec4;
            Vec3 {
                x: color.x,
                y: color.y,
                z: color.z,
            }
        } else {
            Vec3::default()
        };
        if let Some(texture) = texture {
            color = Vec3 {
                x: 1.0,
                y: 1.0,
                z: 1.0,
            };
            out.set("emissiveTexture", json_object! { "index": texture });
        }
        let factor = if pbr.emission_factor.has_value {
            pbr.emission_factor.value_vec4.x
        } else {
            1.0
        };
        // glTF holds the color within 1 and its strength apart.
        let brightest = math::max(math::max(math::max(color.x, color.y), color.z), 1.0);
        out.set(
            "emissiveFactor",
            vec![
                color.x / brightest,
                color.y / brightest,
                color.z / brightest,
            ],
        );
        let strength = factor * brightest;
        if strength != 1.0 {
            let extension = json_object! { "emissiveStrength": math::max(strength, 0.0) };
            out.set(
                "extensions",
                json_object! { "KHR_materials_emissive_strength": extension },
            );
        }
    }

    fn write_roughness_metal(&mut self, pbr: &MaterialPbrMaps) -> Json {
        let roughness_image = image_of(&pbr.roughness);
        let metal_image = image_of(&pbr.metalness);
        let value_of = |map: &MaterialMap, missing| {
            if map.has_value {
                map.value_vec4.x.clamp(0.0, 1.0)
            } else {
                missing
            }
        };
        let mut surface = json_object! {
            "roughnessFactor": if roughness_image.is_some() { 1.0 } else { value_of(&pbr.roughness, 1.0) },
            "metallicFactor": if metal_image.is_some() { 1.0 } else { value_of(&pbr.metalness, 0.0) },
        };
        let texture = if show_same_image(roughness_image, metal_image) {
            self.texture_for(roughness_image)
        } else {
            self.merged_roughness_metal(roughness_image, metal_image)
        };
        if let Some(texture) = texture {
            surface.set(
                "metallicRoughnessTexture",
                json_object! { "index": texture },
            );
        }
        surface
    }

    fn merged_roughness_metal(
        &mut self,
        roughness: Option<&Texture>,
        metal: Option<&Texture>,
    ) -> Option<u32> {
        let roughness = self.decode(roughness);
        let metal = self.decode(metal);
        if roughness.is_none() && metal.is_none() {
            return None;
        }
        Some(self.add_texture(&encode_roughness_metal_tga(
            roughness.as_ref(),
            metal.as_ref(),
        )))
    }

    fn decode(&self, image: Option<&Texture>) -> Option<GrayImage> {
        let image = image?;
        let encoded = self.read(image)?;
        if let Ok(DecodedImage {
            width,
            height,
            pixels: Pixels::Rgba8(rgba),
        }) = decode_image(&encoded)
        {
            return Some(GrayImage {
                width,
                height,
                rgba,
            });
        }
        log::warn!(
            "Texture '{}' is left out: it is not an 8-bit image",
            &*image.filename
        );
        None
    }

    fn read(&self, image: &Texture) -> Option<Vec<u8>> {
        let file = &self.scene.texture_files[image.file_index as usize];
        if !file.content.is_empty() {
            return Some(file.content.to_vec());
        }
        let Some(on_disk) = find_texture_file(file, self.fbx_file) else {
            let (name, fbx) = (&*file.filename, path_text(self.fbx_file));
            log::warn!("Texture '{name}' of '{fbx}' is not found");
            return None;
        };
        read_file(&on_disk)
            .inspect_err(|error| {
                log::warn!("Texture '{}' cannot be read: {error}", path_text(&on_disk));
            })
            .ok()
    }

    fn texture_for(&mut self, image: Option<&Texture>) -> Option<u32> {
        let image = image?;
        if let Some(&found) = self.texture_of_file.get(&image.file_index) {
            return found;
        }
        let texture = self.read(image).map(|encoded| self.add_texture(&encoded));
        self.texture_of_file.insert(image.file_index, texture);
        texture
    }

    fn add_texture(&mut self, encoded: &[u8]) -> u32 {
        let view = self.glb.add_buffer_view(encoded);
        let image = self.glb.append(
            "images",
            json_object! { "bufferView": view, "mimeType": mime_type_of(encoded) },
        );
        self.glb
            .append("textures", json_object! { "source": image })
    }
}

/// FBX's older materials know transparency in ways that programs fill in differently, so only what is clear counts: the
/// base color's own alpha, or an opacity number of a physically based material.
fn write_opacity(
    material: &Material,
    base_image: Option<&Texture>,
    base_color: &mut [f32; 4],
    out: &mut Json,
) {
    let opacity = &material.pbr.opacity;
    let fbx = &material.fbx;
    let images = [
        image_of(opacity),
        image_of(&fbx.transparency_color),
        image_of(&fbx.transparency_factor),
    ];
    if images
        .iter()
        .any(|&image| show_same_image(image, base_image))
    {
        out.set("alphaMode", "MASK");
        return;
    }
    if images.iter().any(Option::is_some) {
        log::warn!(
            "Material '{}': its opacity image is not cooked; put it into the alpha of the base color image",
            &*material.element.name
        );
        return;
    }
    if opacity.has_value && opacity.value_vec4.x < 1.0 {
        base_color[3] = opacity.value_vec4.x as f32;
        out.set("alphaMode", "BLEND");
    }
}

pub fn write_materials(scene: &SceneRoot, fbx_file: &Path, glb: &mut GlbWriter) {
    let mut writer = MaterialWriter {
        scene,
        fbx_file,
        glb,
        texture_of_file: BTreeMap::new(),
    };
    for material in &scene.materials {
        writer.write(material);
    }
    if !scene.materials.is_empty() {
        glb.root
            .set("extensionsUsed", vec!["KHR_materials_emissive_strength"]);
    }
}
