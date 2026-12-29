//! Changed shaders while the renderer runs, and a renderer that has only cooked shaders.

use std::path::Path;
use std::sync::Arc;
use std::time::{Duration, Instant};

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::MaterialRecord;
use plana_core::math::{Vec3, WorldPosition};
use plana_platform::file_system::{Access, FileSystem};
use plana_render::scene::RenderScene;
use plana_render::{Picture, Renderer, cook_shaders};
use plana_rhi::ShaderSource;

use crate::pictures::{
    MadeMaterial, assert_no_complaints, largest_difference, make_renderer_with, shader_compiler,
    sunlit_shapes,
};

const SIZE: (u32, u32) = (96, 64);

pub fn paint(color: &str) -> String {
    format!(
        "import SurfaceMaterial;
public struct CustomSurface : ISurfaceMaterial {{
    public __init() {{}}
    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {{
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = {color};
        return Out;
    }}
}};
"
    )
}

struct Game {
    /// Another one for each test, as they share the folder with built shaders.
    path: &'static str,
    folder: tempfile::TempDir,
    assets: AssetManager,
    _material: MadeMaterial,
    scene: RenderScene,
}

impl Game {
    fn new(path: &'static str) -> Self {
        let folder = tempfile::tempdir().unwrap();
        std::fs::create_dir(folder.path().join("shaders")).unwrap();
        let mut files = FileSystem::default();
        files.mount_folder("game", folder.path(), 0, Access::ReadOnly);
        let assets = AssetManager::new(Arc::new(files));
        let record = MaterialRecord::default();
        let material = MadeMaterial::with_code(&assets, record, Some(path.to_owned()));
        let mut scene = sunlit_shapes();
        let size = Vec3::splat(1.5);
        scene
            .objects
            .push(material.solid_box(WorldPosition::new(0.0, 0.7, 1.0), size));
        Self {
            path,
            folder,
            assets,
            _material: material,
            scene,
        }
    }
    fn write(&self, code: &str) {
        std::fs::write(self.folder.path().join(&self.path["game://".len()..]), code).unwrap();
    }
    fn draw(&self, renderer: &mut Renderer) -> Picture {
        renderer.draw(&self.scene, &self.assets, SIZE).unwrap();
        renderer.read_picture().unwrap()
    }
    /// The error when the shaders could not be used.
    fn reload(&self, renderer: &mut Renderer) -> Option<String> {
        renderer.reload_surface_code(self.path.to_owned());
        self.finish_reload(renderer)
    }
    fn reload_all(&self, renderer: &mut Renderer) -> Option<String> {
        renderer.reload_shaders();
        self.finish_reload(renderer)
    }
    fn finish_reload(&self, renderer: &mut Renderer) -> Option<String> {
        renderer
            .finish_passes(self.assets.files().as_ref())
            .unwrap();
        let reloaded = renderer.take_reloaded_shaders().expect("it was reloaded");
        reloaded.err().map(|error| error.message)
    }
}

/// Red, green and blue in the middle, where the box is.
fn middle(picture: &Picture) -> [u8; 3] {
    let first = ((SIZE.1 / 2 * SIZE.0 + SIZE.0 / 2) * 4) as usize;
    [0, 1, 2].map(|channel| picture.rgba8[first + channel])
}

#[test]
fn changed_code_draws_after_a_reload_and_code_with_a_mistake_changes_nothing() {
    let Some(compiler) = shader_compiler() else {
        return;
    };
    let game = Game::new("game://shaders/Changed.slang");
    game.write(&paint("float4(0.8, 0.0, 0.0, 1.0)"));
    let mut renderer = make_renderer_with(compiler.into());
    let [red, green, _] = middle(&game.draw(&mut renderer));
    assert!(red > green);
    assert_eq!(
        renderer.surface_code_paths().collect::<Vec<_>>(),
        [game.path]
    );

    game.write(&paint("float4(0.0, 0.8, 0.0, 1.0)"));
    let [red, green, _] = middle(&game.draw(&mut renderer));
    assert!(red > green, "nobody asked for a reload");
    assert_eq!(game.reload(&mut renderer), None);
    let changed = game.draw(&mut renderer);
    let [red, green, _] = middle(&changed);
    assert!(green > red);

    game.write(&paint("no_color"));
    for reload in [Game::reload, Game::reload_all] {
        let problem = reload(&game, &mut renderer).expect("the code has a mistake");
        assert!(problem.contains(game.path) && problem.contains("no_color"));
        renderer.forget_last_frame();
        let is_same = game.draw(&mut renderer) == changed;
        assert!(is_same, "the old code draws");
    }

    game.write(&paint("float4(0.0, 0.0, 0.8, 1.0)"));
    assert_eq!(game.reload_all(&mut renderer), None);
    let [_, green, blue] = middle(&game.draw(&mut renderer));
    assert!(blue > green);
    assert_no_complaints();
}

#[test]
fn cooked_shaders_draw_the_same_without_a_compiler() {
    let Some(compiler) = shader_compiler() else {
        return;
    };
    let mut game = Game::new("game://shaders/Cooked.slang");
    let code = paint("float4(0.2, 0.3, 0.8, 1.0)");
    game.write(&code);
    let cooked = game.folder.path().join("cooked");
    // Names that would be one file if a path were only shortened.
    let others = [
        "engine://shaders/water.slang",
        "game://shaders/water.slang",
        "game://shaders/물.slang",
        "game://shaders/불.slang",
        "game://shaders/a/b.slang",
        "game://shaders/a_b.slang",
    ];
    let others = others.iter().enumerate();
    let mut shaders: Vec<_> = others
        .map(|(green, path)| {
            (
                (*path).to_owned(),
                paint(&format!("float4(0.0, 0.{green}, 0.0, 1.0)")),
            )
        })
        .collect();
    shaders.push((game.path.to_owned(), code));
    let count = cook_shaders(&compiler, &shaders, &cooked).unwrap();
    let files = std::fs::read_dir(&cooked).unwrap().count();
    assert_eq!(files, count * 2, "code and report of each");

    let mut renderer = make_renderer_with(compiler.into());
    let built = game.draw(&mut renderer);
    drop(renderer);
    let read = move |name: &str| {
        let bytes = std::fs::read(Path::new(&cooked).join(name));
        bytes.map_err(|error| plana_core::error::Error::invalid(error.to_string()))
    };
    let mut renderer = make_renderer_with(ShaderSource::Cooked(Box::new(read)));
    // The scene does not wait for this box, so its own look comes in a later frame.
    game.scene.wait_for_assets = false;
    let started = Instant::now();
    loop {
        renderer.draw(&game.scene, &game.assets, SIZE).unwrap();
        if !renderer.has_assets_left() {
            break;
        }
        // Only ends a wait without end: a slow machine that runs many tests needs more than a minute.
        assert!(started.elapsed() < Duration::from_mins(10));
        std::thread::sleep(Duration::from_millis(5));
    }
    renderer.forget_last_frame();
    // Only cooked shaders are optimized, which may round the last bit of a color otherwise.
    let drawn = game.draw(&mut renderer);
    let difference = largest_difference(&drawn, &built);
    assert!(difference <= 1, "a color is {difference} of 255 apart");
    assert_no_complaints();
}
