//! Pipelines that draw meshes with the surface code of the engine or of a game.

use std::collections::{HashMap, HashSet};
use std::sync::Arc;

use plana_core::error::{Result, ResultContext};
use plana_core::files::Files;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, ShaderName, wgpu};
use wgpu::{
    BlendState, ColorTargetState, CompareFunction, Face, StencilFaceState, StencilOperation,
    StencilState, TextureFormat,
};

use crate::background::{Background, finish, make_all};
use crate::geometry::SURFACE_VERTICES;

pub const HDR_FORMAT: TextureFormat = TextureFormat::Rgba16Float;
pub const VELOCITY_FORMAT: TextureFormat = TextureFormat::Rg16Float;
/// How far a transparent surface moves on its own, which the anti-aliasing over time needs to know.
pub const REACTIVE_FORMAT: TextureFormat = TextureFormat::R8Unorm;
pub const NORMAL_ROUGHNESS_FORMAT: TextureFormat = TextureFormat::Rgba16Float;
pub const DEPTH_FORMAT: TextureFormat = TextureFormat::Depth32FloatStencil8;

pub const fn color_target(format: TextureFormat, blend: Option<BlendState>) -> ColorTargetState {
    ColorTargetState {
        format,
        blend,
        write_mask: wgpu::ColorWrites::ALL,
    }
}

pub const LIT_TARGETS: [Option<ColorTargetState>; 2] = [
    Some(color_target(HDR_FORMAT, None)),
    Some(color_target(VELOCITY_FORMAT, None)),
];

const NORMAL_ROUGHNESS_TARGETS: [Option<ColorTargetState>; 1] =
    [Some(color_target(NORMAL_ROUGHNESS_FORMAT, None))];

const BLENDED_TARGETS: [Option<ColorTargetState>; 2] = [
    Some(color_target(HDR_FORMAT, Some(BlendState::ALPHA_BLENDING))),
    Some(color_target(
        REACTIVE_FORMAT,
        Some(BlendState::ALPHA_BLENDING),
    )),
];

pub fn depth_state(write: bool) -> wgpu::DepthStencilState {
    wgpu::DepthStencilState {
        format: DEPTH_FORMAT,
        depth_write_enabled: Some(write),
        depth_compare: Some(CompareFunction::LessEqual),
        stencil: wgpu::StencilState::default(),
        bias: wgpu::DepthBiasState::default(),
    }
}

/// In the stencil where hair is the nearest surface.
pub const HAIR_MARK: u32 = 1;

pub fn stencil(
    compare: CompareFunction,
    pass_op: StencilOperation,
    write_mask: u32,
) -> StencilState {
    let side = StencilFaceState {
        compare,
        fail_op: StencilOperation::Keep,
        depth_fail_op: StencilOperation::Keep,
        pass_op,
    };
    StencilState {
        front: side,
        back: side,
        read_mask: 0xff,
        write_mask,
    }
}

/// What surface code is run for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SurfaceUse {
    /// Depth of surfaces with holes.
    Depth,
    Lit,
    /// For what is never shaded as a toon, which the shader need not ask then.
    LitWithoutToon,
    /// Its direction and roughness, for passes that work on the picture.
    NormalRoughness,
    /// The same of transparent surfaces, which others then lie behind.
    GlassNormalRoughness,
    Transparent,
}

impl SurfaceUse {
    const ALL: [Self; 6] = [
        Self::Depth,
        Self::Lit,
        Self::LitWithoutToon,
        Self::NormalRoughness,
        Self::GlassNormalRoughness,
        Self::Transparent,
    ];

    pub fn lit(is_toon: bool) -> Self {
        if is_toon {
            Self::Lit
        } else {
            Self::LitWithoutToon
        }
    }

    pub fn recipe(self, shader: &ShaderName) -> RenderRecipe<'static> {
        let (entry, targets, write_depth): (_, &[_], _) = match self {
            Self::Depth => ("FragmentMainDepthOnly", &[], true),
            Self::Lit => ("FragmentMain", &LIT_TARGETS, false),
            Self::LitWithoutToon => ("FragmentMainWithoutToon", &LIT_TARGETS, false),
            Self::NormalRoughness => (
                "FragmentMainNormalRoughness",
                &NORMAL_ROUGHNESS_TARGETS,
                false,
            ),
            Self::GlassNormalRoughness => (
                "FragmentMainGlassNormalRoughness",
                &NORMAL_ROUGHNESS_TARGETS,
                true,
            ),
            Self::Transparent => ("FragmentMainTransparent", &BLENDED_TARGETS, false),
        };
        RenderRecipe {
            vertex: ShaderEntry::new("PbrLit", "VertexMain"),
            fragment: Some(ShaderEntry {
                shader: shader.clone(),
                name: entry,
            }),
            vertex_buffers: &[Some(SURFACE_VERTICES)],
            targets,
            depth: Some(depth_state(write_depth)),
            primitive: wgpu::PrimitiveState::default(),
        }
    }
}

/// One for meshes that are seen from the front only, and one for both sides.
pub struct SidedPipelines([RenderPipeline; 2]);

impl SidedPipelines {
    pub fn new(gpu: &Gpu, recipe: &RenderRecipe<'_>) -> Result<Self> {
        let pipeline = |cull_mode| {
            gpu.render_pipeline(&RenderRecipe {
                primitive: wgpu::PrimitiveState {
                    cull_mode,
                    ..recipe.primitive
                },
                ..recipe.clone()
            })
        };
        let [one_sided, two_sided] = make_all([Some(Face::Back), None], pipeline);
        Ok(Self([one_sided?, two_sided?]))
    }

    pub fn get(&self, is_double_sided: bool) -> &RenderPipeline {
        &self.0[usize::from(is_double_sided)]
    }
}

/// Everything that one piece of surface code is run for, by `SurfaceUse`.
pub struct SurfacePipelines(Vec<SidedPipelines>);

impl SurfacePipelines {
    fn new(gpu: &Gpu, shader: &ShaderName) -> Result<Self> {
        let made = make_all(SurfaceUse::ALL, |wanted| {
            SidedPipelines::new(gpu, &wanted.recipe(shader))
        });
        Ok(Self(made.into_iter().collect::<Result<_>>()?))
    }

    pub fn get(&self, wanted: SurfaceUse) -> &SidedPipelines {
        &self.0[wanted as usize]
    }
}

/// A `.slang` file of a game, by its content path.
#[derive(Clone)]
pub struct SurfaceCode {
    path: Arc<str>,
    code: Result<Vec<u8>>,
    /// Its pipelines worked before, so it fails the reload when they do not any more.
    has_worked: bool,
}

impl SurfaceCode {
    fn read(files: &dyn Files, path: &Arc<str>, has_worked: bool) -> Self {
        Self {
            path: Arc::clone(path),
            code: files.read(path),
            has_worked,
        }
    }

    pub fn path(&self) -> &str {
        &self.path
    }

    pub fn write(&self, gpu: &Gpu, define: Option<&'static str>) -> Result<ShaderName> {
        let code = self.code.as_ref().map_err(Clone::clone)?;
        let module = surface_module(&self.path, &String::from_utf8_lossy(code));
        Ok(ShaderName {
            define,
            ..gpu.write_shader(&self.path, &module)?
        })
    }
}

/// The pipelines of the surface code at a content path.
pub type MadeCode = (Arc<str>, SurfacePipelines);

/// All side by side.
pub fn make_code(
    gpu: &Gpu,
    code: Vec<SurfaceCode>,
    define: Option<&'static str>,
) -> Vec<(Arc<str>, Result<SurfacePipelines>)> {
    std::thread::scope(|scope| {
        let start = |code: SurfaceCode| {
            let path = Arc::clone(&code.path);
            (path, scope.spawn(move || build_custom(gpu, &code, define)))
        };
        let making: Vec<_> = code.into_iter().map(start).collect();
        let finished = making.into_iter().map(|(path, made)| (path, finish(made)));
        finished.collect()
    })
}

enum CustomPipelines {
    Making(Background<Result<SurfacePipelines>>),
    Made(SurfacePipelines),
    /// The error was reported.
    Broken,
}

impl CustomPipelines {
    fn of(made: Result<SurfacePipelines>) -> Self {
        match made {
            Ok(pipelines) => Self::Made(pipelines),
            Err(error) => {
                log::error!("{error}");
                Self::Broken
            }
        }
    }
}

/// The surface code of the games. A piece that cannot be used is drawn as an ordinary surface.
pub struct SurfaceShaders {
    /// For all shaders here.
    define: Option<&'static str>,
    pub ordinary: SurfacePipelines,
    /// Where the stencil has `HAIR_MARK`, whatever the depth.
    pub through_hair: SidedPipelines,
    custom: HashMap<Arc<str>, CustomPipelines>,
}

impl SurfaceShaders {
    pub fn new(
        gpu: &Gpu,
        define: Option<&'static str>,
        surface_code: Vec<SurfaceCode>,
    ) -> Result<Self> {
        let ordinary = ShaderName {
            define,
            ..ShaderName::from("PbrLit")
        };
        let transparent = SurfaceUse::Transparent.recipe(&ordinary);
        let where_marked = transparent
            .depth
            .clone()
            .map(|state| wgpu::DepthStencilState {
                depth_compare: Some(CompareFunction::Always),
                stencil: stencil(CompareFunction::Equal, StencilOperation::Keep, 0),
                ..state
            });
        let through_hair = RenderRecipe {
            depth: where_marked,
            ..transparent
        };
        let worked = surface_code.iter().filter(|code| code.has_worked);
        let worked: HashSet<_> = worked.map(|code| Arc::clone(&code.path)).collect();
        std::thread::scope(|scope| {
            let made_code = scope.spawn(|| make_code(gpu, surface_code, define));
            let through_hair = scope.spawn(|| SidedPipelines::new(gpu, &through_hair));
            let ordinary = scope.spawn(|| SurfacePipelines::new(gpu, &ordinary));
            let mut custom = HashMap::new();
            for (path, made) in finish(made_code) {
                if worked.contains(&path)
                    && let Err(error) = made
                {
                    return Err(error);
                }
                custom.insert(path, CustomPipelines::of(made));
            }
            Ok(Self {
                define,
                through_hair: finish(through_hair)?,
                ordinary: finish(ordinary)?,
                custom,
            })
        })
    }

    /// Makes the pipelines of the code at these content paths where it is not known yet. Returns whether they are ready,
    /// which they always are for whoever `waits`.
    pub fn prepare<'a>(
        &mut self,
        gpu: &Arc<Gpu>,
        files: &dyn Files,
        paths: impl Iterator<Item = &'a Arc<str>>,
        waits: bool,
    ) -> bool {
        // All are started at once, also behind one that is not ready.
        let mut is_ready = true;
        for path in paths {
            is_ready &= self.prepare_one(gpu, files, path, waits);
        }
        is_ready
    }

    fn prepare_one(
        &mut self,
        gpu: &Arc<Gpu>,
        files: &dyn Files,
        path: &Arc<str>,
        waits: bool,
    ) -> bool {
        let define = self.define;
        let custom = self.custom.entry(Arc::clone(path)).or_insert_with(|| {
            let code = SurfaceCode::read(files, path, false);
            let gpu = Arc::clone(gpu);
            CustomPipelines::Making(Background::start("surface shader", move || {
                build_custom(&gpu, &code, define)
            }))
        });
        if let CustomPipelines::Making(making) = custom {
            if !waits && !making.is_finished() {
                return false;
            }
            if let CustomPipelines::Making(made) =
                std::mem::replace(custom, CustomPipelines::Broken)
            {
                *custom = CustomPipelines::of(made.finish());
            }
        }
        true
    }

    /// For the shaders that take the place of these.
    pub fn read_code_again(&self, files: &dyn Files) -> Vec<SurfaceCode> {
        let read = |(path, custom): (&Arc<str>, &CustomPipelines)| {
            SurfaceCode::read(files, path, matches!(custom, CustomPipelines::Made(_)))
        };
        self.custom.iter().map(read).collect()
    }

    pub fn replace_code(&mut self, made: Vec<MadeCode>) {
        let made = made.into_iter();
        self.custom
            .extend(made.map(|(path, pipelines)| (path, CustomPipelines::Made(pipelines))));
    }

    /// The code at this path is read and made when something shows it again.
    pub fn forget_code(&mut self, path: &str) {
        self.custom.remove(path);
    }

    pub fn code_paths(&self) -> impl Iterator<Item = &str> {
        self.custom.keys().map(|path| &**path)
    }

    pub fn find(&self, path: Option<&str>) -> &SurfacePipelines {
        match path.and_then(|path| self.custom.get(path)) {
            Some(CustomPipelines::Made(pipelines)) => pipelines,
            _ => &self.ordinary,
        }
    }
}

fn build_custom(
    gpu: &Gpu,
    code: &SurfaceCode,
    define: Option<&'static str>,
) -> Result<SurfacePipelines> {
    let shader = code.write(gpu, define)?;
    SurfacePipelines::new(gpu, &shader)
        .context(format_args!("The surface shader '{}'", code.path()))
}

/// The module that surface code becomes.
pub fn surface_module(path: &str, code: &str) -> String {
    format!("import PbrLit;\n#line 1 \"{path}\"\n{code}\n{CUSTOM_ENTRY_POINTS}")
}

/// Put behind the surface code of a game, which names its type `CustomSurface`.
const CUSTOM_ENTRY_POINTS: &str = r#"
[shader("fragment")]
PbrFragmentOutput FragmentMain(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<CustomSurface, true, false>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
PbrFragmentOutput FragmentMainWithoutToon(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<CustomSurface, false, true>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
PbrTransparentOutput FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrTransparentWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
void FragmentMainDepthOnly(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    CutHolesWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
float4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    return EvaluateOpaqueNormalRoughnessWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
float4 FragmentMainGlassNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    return EvaluateGlassNormalRoughnessWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
"#;
