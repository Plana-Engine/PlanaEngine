//! What a built shader module reads: the binding groups and the immediates from the report of the Slang compiler, and
//! which of it each entry point uses from the SPIR-V itself.

use std::collections::{HashMap, HashSet};

use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ShaderStage {
    Vertex,
    Fragment,
    Compute,
}

impl ShaderStage {
    pub fn flags(self) -> wgpu::ShaderStages {
        match self {
            Self::Vertex => wgpu::ShaderStages::VERTEX,
            Self::Fragment => wgpu::ShaderStages::FRAGMENT,
            Self::Compute => wgpu::ShaderStages::COMPUTE,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BindingKind {
    Sampler,
    ComparisonSampler,
    Texture {
        dimension: wgpu::TextureViewDimension,
        sample_type: wgpu::TextureSampleType,
        /// Set for a table of textures.
        count: Option<std::num::NonZeroU32>,
    },
    /// A texture that a compute shader writes and does not read.
    WrittenTexture {
        format: wgpu::TextureFormat,
    },
    Buffer {
        writable: bool,
    },
    AccelerationStructure,
}

/// One field of a `ParameterBlock`. Its place in the block is its binding number.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Binding {
    pub name: String,
    pub kind: BindingKind,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct EntryPoint {
    pub name: String,
    pub stage: ShaderStage,
    pub group_size: (u32, u32, u32),
    /// Group and binding of everything it reads or writes.
    pub used: HashSet<(u32, u32)>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ModuleReflection {
    pub groups: HashMap<u32, Vec<Binding>>,
    pub immediate_bytes: u32,
    pub entry_points: Vec<EntryPoint>,
}

impl ModuleReflection {
    pub fn read(compiler_report: &[u8], spirv: &[u32]) -> Result<Self> {
        let report = Json::parse(compiler_report).context("The report of the Slang compiler")?;
        let mut reflection = Self::default();
        for parameter in report["parameters"].elements() {
            let name = parameter.str_or("name", "");
            let place = &parameter["binding"];
            let kind = &parameter["type"];
            match place.str_or("kind", "") {
                "pushConstantBuffer" => {
                    let bytes = &kind["elementVarLayout"]["binding"]["size"];
                    let bytes = bytes.as_u32().ok_or_else(|| no_answer(name, "size"))?;
                    reflection.immediate_bytes = reflection.immediate_bytes.max(bytes);
                }
                "subElementRegisterSpace" => {
                    let group = place["index"].as_u32();
                    let group = group.ok_or_else(|| no_answer(name, "index"))?;
                    let bindings = read_block(&kind["elementType"]).context(name)?;
                    reflection.groups.insert(group, bindings);
                }
                other => {
                    bail!("Shader parameter {name} must be in a ParameterBlock, not in a {other}.")
                }
            }
        }
        let mut used = find_used_bindings(spirv)?;
        for entry in report["entryPoints"].elements() {
            let name = entry.str_or("name", "").to_owned();
            let stage = match entry.str_or("stage", "") {
                "vertex" => ShaderStage::Vertex,
                "fragment" => ShaderStage::Fragment,
                "compute" => ShaderStage::Compute,
                other => bail!("Entry point {name} is of the unknown stage {other}."),
            };
            let size = |axis: usize| entry["threadGroupSize"][axis].as_u32().unwrap_or(1);
            reflection.entry_points.push(EntryPoint {
                used: used.remove(&name).unwrap_or_default(),
                name,
                stage,
                group_size: (size(0), size(1), size(2)),
            });
        }
        Ok(reflection)
    }
}

fn no_answer(parameter: &str, what: &str) -> Error {
    Error::invalid(format!(
        "The Slang compiler gave no {what} for the shader parameter {parameter}."
    ))
}

fn read_block(block: &Json) -> Result<Vec<Binding>> {
    let mut bindings = Vec::new();
    for field in block["fields"].elements() {
        let name = field.str_or("name", "").to_owned();
        let place = field["binding"]["index"].as_usize();
        if place != Some(bindings.len()) {
            bail!("Field {name} must hold exactly one texture, buffer or sampler.");
        }
        let is_written = field["type"].str_or("access", "") == "write";
        let kind = if is_written {
            let format = read_texel_format(field.str_or("format", ""));
            format.map(|format| BindingKind::WrittenTexture { format })
        } else {
            read_kind(&name, &field["type"])
        };
        let kind = kind.context(&name)?;
        bindings.push(Binding { name, kind });
    }
    Ok(bindings)
}

fn read_texel_format(name: &str) -> Result<wgpu::TextureFormat> {
    Ok(match name {
        "rgba16f" => wgpu::TextureFormat::Rgba16Float,
        "r32f" => wgpu::TextureFormat::R32Float,
        other => bail!("shaders cannot write a texture of the format '{other}'"),
    })
}

fn read_kind(name: &str, kind: &Json) -> Result<BindingKind> {
    use wgpu::TextureViewDimension as Dimension;
    if kind.str_or("kind", "") == "samplerState" {
        // The report does not tell the two kinds of sampler apart.
        return Ok(if name.ends_with("Compare") {
            BindingKind::ComparisonSampler
        } else {
            BindingKind::Sampler
        });
    }
    let (resource, count) = if kind.str_or("kind", "") == "array" {
        let count = kind["elementCount"]
            .as_u32()
            .and_then(std::num::NonZeroU32::new);
        let Some(count) = count else {
            bail!("a table of textures needs a size");
        };
        (&kind["elementType"], Some(count))
    } else {
        (kind, None)
    };
    let array = resource["array"].as_bool().unwrap_or(false);
    let dimension = match (resource.str_or("baseShape", ""), array) {
        ("structuredBuffer", _) => {
            return Ok(BindingKind::Buffer {
                writable: resource.str_or("access", "") == "readWrite",
            });
        }
        ("accelerationStructure", _) => return Ok(BindingKind::AccelerationStructure),
        ("texture2D", false) => Dimension::D2,
        ("texture2D", true) => Dimension::D2Array,
        ("texture3D", _) => Dimension::D3,
        ("textureCube", false) => Dimension::Cube,
        ("textureCube", true) => Dimension::CubeArray,
        (other, _) => bail!("shaders cannot read a {other}"),
    };
    let texel = &resource["resultType"];
    let scalar = match texel.str_or("kind", "") {
        "vector" => &texel["elementType"],
        _ => texel,
    };
    let sample_type = match scalar.str_or("scalarType", "") {
        "uint32" => wgpu::TextureSampleType::Uint,
        "int32" => wgpu::TextureSampleType::Sint,
        // Takes every format of numbers with a fraction and depth too. Which sampler reads it is not checked, as wgpu
        // does not look into SPIR-V.
        _ => wgpu::TextureSampleType::Float { filterable: false },
    };
    Ok(BindingKind::Texture {
        dimension,
        sample_type,
        count,
    })
}

/// Group and binding of the global variables that each entry point names in its interface.
fn find_used_bindings(spirv: &[u32]) -> Result<HashMap<String, HashSet<(u32, u32)>>> {
    const HEADER_WORDS: usize = 5;
    const OP_ENTRY_POINT: u32 = 15;
    const OP_FUNCTION: u32 = 54;
    const OP_DECORATE: u32 = 71;
    const DECORATION_BINDING: u32 = 33;
    const DECORATION_DESCRIPTOR_SET: u32 = 34;
    let mut entries: Vec<(String, Vec<u32>)> = Vec::new();
    let mut groups = HashMap::new();
    let mut bindings = HashMap::new();
    let mut rest = spirv.get(HEADER_WORDS..).unwrap_or_default();
    while let Some(&first) = rest.first() {
        let (length, operation) = ((first >> 16) as usize, first & 0xFFFF);
        if length == 0 || length > rest.len() {
            bail!("The SPIR-V of a shader ends in the middle of an instruction.");
        }
        let (instruction, after) = rest.split_at(length);
        rest = after;
        match (operation, instruction) {
            (OP_ENTRY_POINT, [_, _model, _function, text @ ..]) => {
                let bytes: &[u8] = bytemuck::cast_slice(text);
                let end = bytes.iter().position(|&byte| byte == 0);
                let end = end.unwrap_or(bytes.len());
                let name = String::from_utf8_lossy(&bytes[..end]).into_owned();
                let variables = text.get(end / 4 + 1..).unwrap_or_default();
                entries.push((name, variables.to_vec()));
            }
            (OP_DECORATE, &[_, variable, DECORATION_BINDING, binding]) => {
                bindings.insert(variable, binding);
            }
            (OP_DECORATE, &[_, variable, DECORATION_DESCRIPTOR_SET, group]) => {
                groups.insert(variable, group);
            }
            // The code itself starts here.
            (OP_FUNCTION, _) => break,
            _ => {}
        }
    }
    let place = |variable: &u32| Some((*groups.get(variable)?, *bindings.get(variable)?));
    Ok(entries
        .into_iter()
        .map(|(name, variables)| (name, variables.iter().filter_map(&place).collect()))
        .collect())
}
