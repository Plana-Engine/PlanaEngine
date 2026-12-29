//! The materials of a model and their textures. All materials are read first, so that all their textures are cooked at
//! the same time.

use rayon::prelude::*;
use std::borrow::Cow;
use std::collections::BTreeMap;
use std::path::Path;

use crate::cloth_folds::Garment;
use crate::face_shade::{draw_face_shade, mirror_painted_shade};
use crate::format::{
    AlphaMode, AssetKind, MaterialRecord, PartRole, ShadingModel, TextureSlot, toon_flag,
};
use crate::gltf::{GltfMaterial, ImageSource, TextureInfo};
use crate::gltf_cook::{GltfCookJob, WrittenCook, cloth_folds_key};
use crate::gltf_meshes::Face;
use crate::hair_shade::draw_hair_shade;
use crate::material::cook_material_data;
use crate::material_rule::apply_material_rule;
use crate::sidecar::{SIDECAR_TEXTURES, SidecarTexture};
use crate::texture::{
    DecodedImage, TextureSemantic, combine_orm_images, cook_decoded_texture, decode_image,
};
use crate::vrm::MaterialHint;
use plana_asset::material::Material;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::math::Vec3;
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};

enum TextureSource {
    /// An image of the glTF.
    Image(usize),
    Orm {
        occlusion: Option<usize>,
        metallic_roughness: Option<usize>,
    },
    /// An image file that the sidecar names.
    File(String),
    /// The same, for `TextureSlot::FaceSdf`.
    FaceSdfFile(String),
    /// A map that the cook has drawn.
    Drawn(DecodedImage),
}

struct TextureRequest {
    key: String,
    semantic: TextureSemantic,
    has_mipmaps: bool,
    source: TextureSource,
    error_context: String,
}

#[derive(Default)]
pub struct TextureRequests {
    requests: Vec<TextureRequest>,
    /// "material 0 ('Paint')" of the material being read, for the errors of what it asks for.
    material_being_read: String,
    /// Each image to decode, with what asked for it first.
    images: BTreeMap<usize, String>,
    of_gltf: BTreeMap<(usize, TextureSemantic), String>,
    /// By the file, how it is read, and whether it is a face shadow map.
    of_sidecar: BTreeMap<(String, TextureSemantic, bool), String>,
    decoded: BTreeMap<usize, DecodedImage>,
}

impl TextureRequests {
    fn add(
        &mut self,
        key: String,
        semantic: TextureSemantic,
        has_mipmaps: bool,
        source: TextureSource,
        what: &str,
    ) {
        let error_context = format!("{}: {what}", self.material_being_read);
        self.requests.push(TextureRequest {
            key,
            semantic,
            has_mipmaps,
            source,
            error_context,
        });
    }
}

pub struct CookedGltfMaterial {
    pub key: String,
    pub is_toon: bool,
    pub is_iris: bool,
    /// The base color alpha below which nothing is drawn. None when the material cuts nothing away.
    pub alpha_cutoff: Option<f32>,
}

/// A material with one of the words in its name gets the role; the first row that fits wins.
const PART_ROLES_BY_NAME: [(PartRole, &[&str]); 8] = [
    // Eyebrow / eyelash / eyeline overlays are tested before the generic eye & face keywords.
    (
        PartRole::Brow,
        &[
            "brow",
            "brows",
            "eyebrow",
            "eyebrows",
            "lash",
            "lashes",
            "eyelash",
            "eyelashes",
            "eyeline",
            "eyeliner",
        ],
    ),
    (PartRole::Eye, &["eye", "eyes", "iris", "pupil", "sclera"]),
    (PartRole::Hair, &["hair", "bangs", "ponytail"]),
    // VRoid: `F00_000_00_Face_00_SKIN` is the face skin, `F00_000_00_FaceMouth_00_FACE` the mouth interior.
    (PartRole::Skin, &["mouth", "teeth", "tongue"]),
    (PartRole::Face, &["face", "head"]),
    (PartRole::Skin, &["skin", "body"]),
    (PartRole::Metal, &["metal", "armor", "buckle", "zipper"]),
    (
        PartRole::Cloth,
        &[
            "cloth",
            "clothes",
            "clothing",
            "tops",
            "bottoms",
            "shoes",
            "onepiece",
            "accessory",
        ],
    ),
];

/// The lowercase words of a name such as F00_FaceMouth_01 or eyebrow012: runs of letters, and parts in camel case.
fn words_of_name(name: &str) -> Vec<String> {
    let mut words = vec![String::new()];
    let mut before = '\0';
    for character in name.chars() {
        let is_letter = character.is_ascii_alphabetic();
        if !is_letter || (character.is_ascii_uppercase() && before.is_ascii_lowercase()) {
            words.push(String::new());
        }
        if is_letter {
            let word = words.last_mut().expect("starts with one word");
            word.push(character.to_ascii_lowercase());
        }
        before = character;
    }
    words
}

/// Which part of a toon character a material name says it is.
pub fn infer_part_role(material_name: &str) -> PartRole {
    let words = words_of_name(material_name);
    let fits = |wanted: &[&str]| words.iter().any(|word| wanted.contains(&word.as_str()));
    PART_ROLES_BY_NAME
        .iter()
        .find(|(_, wanted)| fits(wanted))
        .map_or(PartRole::None, |&(role, _)| role)
}

fn read_factors(source: &GltfMaterial) -> MaterialRecord {
    let mut out = MaterialRecord {
        base_color: source.base_color,
        metallic: source.metallic,
        roughness: source.roughness,
        emissive_nits: source
            .emissive
            .map(|channel| channel * source.emissive_strength),
        alpha_mode: source.alpha_mode,
        alpha_cutoff: source.alpha_cutoff,
        double_sided: u8::from(source.double_sided),
        shading_model: if source.unlit {
            ShadingModel::Unlit
        } else {
            ShadingModel::LitPbr
        },
        ior: source.ior,
        ..MaterialRecord::default()
    };
    if let Some((factor, color)) = source.specular {
        out.specular_factor = factor;
        out.specular_color = color;
    }
    if let Some(clearcoat) = source.clearcoat {
        out.clearcoat = clearcoat;
    }
    if let Some(normal) = source.normal_texture {
        out.normal_scale = normal.amount;
    }
    if let Some(occlusion) = source.occlusion_texture {
        out.occlusion_strength = occlusion.amount;
    }
    out
}

fn set_toon_part_role(material_name: &str, material: &mut MaterialRecord) {
    material.part_role = infer_part_role(material_name);
    let lower = material_name.to_ascii_lowercase();
    if material.part_role == PartRole::Eye && (lower.contains("iris") || lower.contains("pupil")) {
        material.toon_flags |= toon_flag::EYE_PARALLAX;
    }
}

fn warn_about_uvs_not_applied(material: &GltfMaterial) {
    let checks = [
        (material.base_color_texture, "base color"),
        (material.metallic_roughness_texture, "metallic roughness"),
        (material.normal_texture, "normal"),
        (material.occlusion_texture, "occlusion"),
        (material.emissive_texture, "emissive"),
    ];
    for (texture, slot) in checks {
        if texture.is_some_and(|texture: TextureInfo| texture.uv_set != 0 || texture.has_transform)
        {
            log::warn!(
                "Material '{}': the {slot} texture uses another UV set or KHR_texture_transform, which are not cooked; \
                 bake it into the first UV set",
                material.name
            );
        }
    }
}

impl GltfCookJob<'_> {
    /// None for a texture without an image of its own (one that only an unread extension gives), which is left out.
    fn find_texture_image(&self, texture: usize) -> Result<Option<usize>> {
        let textures = &self.gltf.textures;
        let Some(image) = textures.get(texture) else {
            bail!(
                "texture {texture} is named, but the file has {}",
                textures.len()
            );
        };
        if image.is_none() {
            log::warn!(
                "Texture {texture} of '{}' is left out: it has no PNG or JPEG image, only one that an extension adds",
                self.prefix
            );
        }
        Ok(*image)
    }

    fn describe_image(&self, image: usize) -> String {
        let uri = self.json["images"][image].str_or("uri", "");
        if uri.is_empty() || uri.starts_with("data:") {
            format!("image {image}")
        } else {
            format!("image '{uri}'")
        }
    }

    fn read_encoded_image(&self, image: usize) -> Result<&[u8]> {
        let bytes = match self.gltf.images.get(image) {
            None => bail!("it does not exist"),
            Some(ImageSource::Bytes(bytes)) => bytes.as_slice(),
            Some(&ImageSource::View(view)) => self.gltf.find_view_bytes(view)?,
            Some(ImageSource::Foreign) => {
                let text = "'' is not a file in the model's folder";
                return Err(Error::new(plana_core::error::ErrorCode::Refused, text));
            }
        };
        if bytes.is_empty() {
            bail!("it holds no data");
        }
        Ok(bytes)
    }

    fn request_image(&mut self, texture: usize, role: &str) -> Result<Option<usize>> {
        let image = self
            .find_texture_image(texture)
            .context(format_args!("{role} texture"))?;
        if let Some(image) = image {
            let context = format!("{}: {role} texture", self.textures.material_being_read);
            self.textures.images.entry(image).or_insert(context);
        }
        Ok(image)
    }

    /// The key of the cooked texture; none for a texture that is left out.
    fn request_texture(
        &mut self,
        texture: usize,
        semantic: TextureSemantic,
        role: &str,
    ) -> Result<Option<String>> {
        if let Some(key) = self.textures.of_gltf.get(&(texture, semantic)) {
            return Ok(Some(key.clone()));
        }
        let Some(image) = self.request_image(texture, role)? else {
            return Ok(None);
        };
        let key = format!("{}/tex_{texture}_{role}", self.prefix);
        self.textures.add(
            key.clone(),
            semantic,
            true,
            TextureSource::Image(image),
            &format!("{role} texture"),
        );
        self.textures
            .of_gltf
            .insert((texture, semantic), key.clone());
        Ok(Some(key))
    }

    fn request_orm_texture(
        &mut self,
        source: &GltfMaterial,
        index: usize,
    ) -> Result<Option<String>> {
        let mut request = |texture: Option<TextureInfo>, role: &str| match texture {
            Some(texture) => self.request_image(texture.texture, role),
            None => Ok(None),
        };
        let metallic_roughness = request(source.metallic_roughness_texture, "metallic roughness")?;
        let occlusion = request(source.occlusion_texture, "occlusion")?;
        if metallic_roughness.is_none() && occlusion.is_none() {
            return Ok(None);
        }
        let key = format!("{}/orm_mat_{index}", self.prefix);
        self.textures.add(
            key.clone(),
            TextureSemantic::LinearData,
            true,
            TextureSource::Orm {
                occlusion,
                metallic_roughness,
            },
            "occlusion, roughness and metallic texture",
        );
        Ok(Some(key))
    }

    fn request_sidecar_texture(
        &mut self,
        file: &str,
        &SidecarTexture {
            slot,
            semantic,
            has_mipmaps,
        }: &SidecarTexture,
    ) -> String {
        let is_face_sdf = slot == TextureSlot::FaceSdf;
        let request = (file.to_owned(), semantic, is_face_sdf);
        if let Some(key) = self.textures.of_sidecar.get(&request) {
            return key.clone();
        }
        let path = path_text(&self.directory.join(file));
        self.summary.companion_files.push(path.clone());
        let stem = Path::new(file)
            .file_stem()
            .map_or(Cow::Borrowed(""), |stem| stem.to_string_lossy());
        let stem: String = stem
            .bytes()
            .map(|byte| {
                if byte.is_ascii_alphanumeric() {
                    char::from(byte)
                } else {
                    '_'
                }
            })
            .collect();
        let hash = (Uuid::from_name(file).high >> 32) as u32;
        let key = format!(
            "{}/tex_side_{stem}_{hash:08x}_{}{}",
            self.prefix,
            semantic as u32,
            if is_face_sdf { "_face" } else { "" }
        );
        let source = if is_face_sdf {
            TextureSource::FaceSdfFile(path)
        } else {
            TextureSource::File(path)
        };
        self.textures.add(
            key.clone(),
            semantic,
            has_mipmaps,
            source,
            &format!("sidecar texture '{file}'"),
        );
        self.textures.of_sidecar.insert(request, key.clone());
        key
    }

    fn decode_requested_images(&mut self) -> Result<()> {
        let images: Vec<(&usize, &String)> = self.textures.images.iter().collect();
        let decode = |&(&image, error_context): &(&usize, &String)| {
            let decoded = self.read_encoded_image(image).and_then(decode_image);
            decoded
                .context(self.describe_image(image))
                .context(error_context)
                .map(|decoded| (image, decoded))
        };
        self.textures.decoded = images
            .par_iter()
            .map(decode)
            .collect::<Vec<_>>()
            .into_iter()
            .collect::<Result<_>>()?;
        Ok(())
    }

    /// None for a texture without an image of its own.
    pub fn find_decoded_image(&self, texture: usize) -> Result<Option<&DecodedImage>> {
        Ok(self
            .find_texture_image(texture)?
            .map(|image| &self.textures.decoded[&image]))
    }

    fn cook_requested_texture(&self, request: &TextureRequest) -> Result<WrittenCook> {
        let find = |image: Option<usize>| image.map(|image| &self.textures.decoded[&image]);
        let own;
        let image = match &request.source {
            TextureSource::Image(image) => &self.textures.decoded[image],
            TextureSource::Drawn(image) => image,
            &TextureSource::Orm {
                occlusion,
                metallic_roughness,
            } => {
                own = combine_orm_images(find(occlusion), find(metallic_roughness));
                &own
            }
            TextureSource::File(file) => {
                let encoded = read_file(Path::new(file))?;
                own = decode_image(&encoded).context(file)?;
                &own
            }
            TextureSource::FaceSdfFile(file) => {
                let encoded = read_file(Path::new(file))?;
                let mut map = decode_image(&encoded).context(file)?;
                mirror_painted_shade(&mut map);
                own = map;
                &own
            }
        };
        // No source hash: two textures of the same texels are one file, whichever is written first.
        let compress = self.options.compress_textures;
        let cooked = cook_decoded_texture(
            image,
            request.semantic,
            Uuid::NIL,
            request.has_mipmaps,
            compress,
        )?;
        self.write_container(&cooked.cooked)
    }

    fn cook_requested_textures(&mut self) -> Result<()> {
        let requests = std::mem::take(&mut self.textures.requests);
        let written = requests
            .par_iter()
            .map(|request| self.cook_requested_texture(request))
            .collect::<Vec<_>>();
        for (request, written) in requests.iter().zip(written) {
            let written = written.context(&request.error_context)?;
            self.record_artifact(&request.key, AssetKind::Texture, &written);
            self.summary.textures += 1;
        }
        Ok(())
    }

    fn request_drawn_map(&mut self, map: DecodedImage, name: &str, index: usize) -> String {
        let key = format!("{}/tex_{name}_{index}", self.prefix);
        let source = TextureSource::Drawn(map);
        self.textures.add(
            key.clone(),
            TextureSemantic::LinearData,
            false,
            source,
            name,
        );
        key
    }

    fn apply_sidecar(&mut self, material: &mut Material) -> Result<()> {
        let rules = std::mem::take(&mut self.sidecar.materials);
        for rule in rules.iter().filter(|rule| rule.fits(&material.source_name)) {
            material.record = apply_material_rule(&rule.look_fields, &material.record, "")
                .context("sidecar rule")?;
            for texture in &SIDECAR_TEXTURES {
                if let Some(file) = rule.texture_files.get(&texture.slot) {
                    let key = self.request_sidecar_texture(file, texture);
                    material.textures[texture.slot] = Some(key);
                }
            }
            if let Some(fabric) = rule.fabric {
                let garment = Garment {
                    fabric,
                    triangles: Vec::new(),
                };
                self.garments.insert(material.logical_path.clone(), garment);
                material.cloth_folds = Some(cloth_folds_key(&material.logical_path));
            }
        }
        self.sidecar.materials = rules;
        Ok(())
    }

    /// By the name of the material, unless the sidecar gives one.
    pub fn read_part_role(&self, index: usize) -> Result<PartRole> {
        let name = &self.gltf.materials[index].name;
        let mut record = MaterialRecord {
            part_role: infer_part_role(name),
            ..MaterialRecord::default()
        };
        for rule in self.sidecar.materials.iter().filter(|rule| rule.fits(name)) {
            record = apply_material_rule(&rule.look_fields, &record, "").context("sidecar rule")?;
        }
        Ok(record.part_role)
    }

    /// The `MToon` extension wins over the `KHR_materials_unlit` fallback that VRM files carry next to it.
    fn apply_vrm_hint(
        &mut self,
        hint: &MaterialHint,
        base_color_texture: Option<usize>,
        material: &mut Material,
    ) -> Result<()> {
        let record = &mut material.record;
        if hint.is_mtoon {
            record.shading_model = ShadingModel::Toon;
            record.shading_shift = hint.shading_shift;
            // White over the picture of the lit side is a shade that nobody chose: the ramp of the part gives one.
            let is_chosen = |color: &Vec3| {
                *color != Vec3::ONE || hint.shade_multiply_texture != base_color_texture
            };
            if let Some(color) = hint.shade_color.filter(is_chosen) {
                record.shade_color = [color.x, color.y, color.z, 1.0];
                record.toon_flags |= toon_flag::HAS_SHADE_COLOR;
            }
            if let Some(texture) = hint.shade_multiply_texture
                && let Some(key) =
                    self.request_texture(texture, TextureSemantic::BaseColorSrgb, "shade")?
            {
                material.textures[TextureSlot::Custom] = Some(key);
            }
        }
        if let Some(alpha_mode) = hint.alpha_mode {
            record.alpha_mode = alpha_mode;
            record.alpha_cutoff = hint.alpha_cutoff;
        }
        if let Some(double_sided) = hint.double_sided {
            record.double_sided = u8::from(double_sided);
        }
        Ok(())
    }

    fn read_material(&mut self, index: usize, face: Option<&Face>) -> Result<Material> {
        let source = &self.gltf.materials[index];
        warn_about_uvs_not_applied(source);
        let mut material = Material {
            logical_path: format!("{}/mat_{index}", self.prefix),
            source_name: source.name.clone(),
            record: read_factors(source),
            ..Material::default()
        };
        if let Some(hint) = self.vrm.material_hints.get(index).cloned() {
            let base_color_texture = source.base_color_texture.map(|texture| texture.texture);
            self.apply_vrm_hint(&hint, base_color_texture, &mut material)?;
        }
        let textures = [
            (
                source.base_color_texture,
                TextureSemantic::BaseColorSrgb,
                "albedo",
                TextureSlot::Albedo,
            ),
            (
                source.normal_texture,
                TextureSemantic::NormalMapLinear,
                "normal",
                TextureSlot::Normal,
            ),
            (
                source.emissive_texture,
                TextureSemantic::EmissiveSrgb,
                "emissive",
                TextureSlot::Emissive,
            ),
        ];
        for (texture, semantic, role, slot) in textures {
            let Some(texture) = texture else { continue };
            if let Some(key) = self.request_texture(texture.texture, semantic, role)? {
                material.textures[slot] = Some(key);
            }
        }
        if let Some(key) = self.request_orm_texture(source, index)? {
            material.textures[TextureSlot::Orm] = Some(key);
        }
        if material.record.shading_model == ShadingModel::Toon {
            set_toon_part_role(&material.source_name, &mut material.record);
        }
        if face.is_some_and(|face| face.material == index) {
            material.record.part_role = PartRole::Face;
        }
        self.apply_sidecar(&mut material)?;
        let is_toon = material.record.shading_model == ShadingModel::Toon;
        if is_toon
            && material.record.part_role == PartRole::Hair
            && material.textures[TextureSlot::ToonControl].is_none()
        {
            let map = draw_hair_shade(&self.read_uv_triangles(index));
            let key = self.request_drawn_map(map, "hair_shade", index);
            material.textures[TextureSlot::ToonControl] = Some(key);
        }
        if let Some(face) = face
            && is_toon
            && material.record.part_role == PartRole::Face
            && material.textures[TextureSlot::FaceSdf].is_none()
        {
            match draw_face_shade(face.landmarks, &self.read_uv_triangles(index)) {
                Ok(map) => {
                    let key = self.request_drawn_map(map, "face_shade", index);
                    material.textures[TextureSlot::FaceSdf] = Some(key);
                }
                Err(error) => log::warn!(
                    "Material '{}' gets no face shade: {error}",
                    material.source_name
                ),
            }
        }
        Ok(material)
    }

    fn save_material(&mut self, material: &Material) -> Result<()> {
        let cooked = cook_material_data(material, Uuid::from_name(&material.logical_path))?;
        self.save(&material.logical_path, AssetKind::Material, &cooked)?;
        self.summary.materials += 1;
        Ok(())
    }

    pub fn cook_materials(&mut self) -> Result<()> {
        let face = self.find_face()?;
        let mut materials = Vec::with_capacity(self.gltf.materials.len());
        for (index, source) in self.gltf.materials.iter().enumerate() {
            let name = format!("material {index} ('{}')", source.name);
            self.textures.material_being_read.clone_from(&name);
            materials.push(self.read_material(index, face.as_ref()).context(name)?);
        }
        let has_toon = materials
            .iter()
            .any(|material| material.record.shading_model == ShadingModel::Toon);
        if face.is_none() && has_toon && !self.gltf.skins.is_empty() {
            log::warn!(
                "'{}' gets no face shade: no eyes in front of a face were found; give their material the role Eye in \
                 the cook sidecar",
                self.prefix
            );
        }
        self.decode_requested_images()?;
        self.cook_requested_textures()?;
        for material in &materials {
            self.save_material(material)
                .context(format_args!("material '{}'", material.source_name))?;
            let cuts = material.record.alpha_mode == AlphaMode::Mask;
            self.materials.push(CookedGltfMaterial {
                key: material.logical_path.clone(),
                is_toon: material.record.shading_model == ShadingModel::Toon,
                is_iris: material.record.toon_flags & toon_flag::EYE_PARALLAX != 0,
                alpha_cutoff: cuts.then_some(material.record.alpha_cutoff),
            });
        }
        if self.materials.is_empty() {
            let key = self.ensure_default_material()?;
            self.materials.push(CookedGltfMaterial {
                key,
                is_toon: false,
                is_iris: false,
                alpha_cutoff: None,
            });
        }
        Ok(())
    }

    pub fn ensure_default_material(&mut self) -> Result<String> {
        if self.default_material.is_empty() {
            let material = Material {
                logical_path: format!("{}/mat_default", self.prefix),
                ..Material::default()
            };
            self.save_material(&material).context("default material")?;
            self.default_material = material.logical_path;
        }
        Ok(self.default_material.clone())
    }
}
