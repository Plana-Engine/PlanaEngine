//! Pictures of files for tiles. A program of its own renders each one, which is kept in the capture folder under the
//! name and the content of the file.

mod seen_content;

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Arc;
use std::time::{Duration, Instant};

use log::warn;
use plana_agent::own_program::content_arguments;
use plana_asset::format::{PixelFormat, TextureHeader, content_hash};
use plana_asset::texture::{Mip, Texture};
use plana_core::asset_path::PREFAB_SUFFIX;
use plana_core::error::Result;
use plana_core::files::Files as _;
use plana_core::hash::hash_string64;
use plana_core::json_object;
use plana_core::names::file_name;
use plana_core::string_id::StringId;
use plana_pictures::file::read_png;
use plana_platform::disk::path_text;
use plana_platform::file_system::FileSystem;
use plana_platform::process::ChildProcess;
use plana_runtime::runtime::Runtime;

use crate::content_kind::describe_file_name;
use crate::context::EditorContext;
use crate::names::PARTICLE_EFFECT_SUFFIX;
use crate::shell::Shell;

pub use seen_content::SeenContent;

const FOLDER: &str = "capture/thumbnails";
const PREFAB_STAGE: &str = "engine://editor/scenes/prefab_thumbnail.scene.json";

/// One file with a picture.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ThumbnailSource {
    pub path: String,
    /// The game that the path is of, when it is not the open one.
    pub other_game: Option<String>,
    /// Another number when the picture may look different. `None` for a file without a picture.
    pub content_hash: Option<u64>,
}

impl ThumbnailSource {
    /// Tells the files of all games apart.
    pub fn name(&self) -> String {
        match &self.other_game {
            Some(game) => format!("{game}: {}", self.path),
            None => self.path.clone(),
        }
    }

    /// The scene to open, and the command that writes the picture then.
    fn describe_render(&self, files: &FileSystem, picture: &str) -> (&str, String) {
        let path = &self.path;
        let (scene, command, params) = if path.ends_with(PREFAB_SUFFIX) {
            let params = json_object! { "prefab": path.as_str(), "path": picture };
            (PREFAB_STAGE, "prefab_thumbnail", params)
        } else if path.ends_with(PARTICLE_EFFECT_SUFFIX) {
            let params = json_object! {
                "path": picture, "duration_sec": find_best_moment_sec(files, path), "still_count": 1,
            };
            (path.as_str(), "render_record", params)
        } else {
            let params = json_object! { "path": picture };
            (path.as_str(), "render_capture", params)
        };
        let request = json_object! {
            "jsonrpc": "2.0", "id": 1, "method": command, "params": params,
        };
        (scene, request.to_compact_text())
    }
}

/// Half the life of the particles that end first, when every emitter of the effect shows some.
fn find_best_moment_sec(files: &FileSystem, effect: &str) -> f64 {
    const LATEST_SEC: f64 = 2.0;
    let effect = files.read_json(effect).unwrap_or_default();
    let modules = effect["emitters"].elements().iter();
    let modules = modules.flat_map(|emitter| emitter["init"].elements());
    let lives = modules.filter(|module| module["type"].as_str() == Some("Lifetime"));
    let longest_sec = lives.filter_map(|life| {
        let life = &life["sec"];
        let random = life["random"].elements().get(1);
        random.unwrap_or(life).as_f64()
    });
    longest_sec.fold(LATEST_SEC, |least, sec| least.min(sec * 0.5))
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum Step {
    /// The saved pictures were not looked through yet.
    #[default]
    New,
    Missing,
    Rendering,
    Ready,
    Failed,
}

struct Thumbnail {
    source: ThumbnailSource,
    /// `None` when there is nothing to render.
    file: Option<PathBuf>,
    step: Step,
    /// A picture that was just rendered and cannot be read is not rendered again.
    was_rendered: bool,
    /// The one of an earlier content until there is one of this.
    image: Option<Arc<Texture>>,
}

struct Render {
    process: ChildProcess,
    started_at: Instant,
    name: String,
    file: PathBuf,
}

/// What a tile shows.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ShownThumbnail {
    /// Of the shell. Empty while there is no picture.
    pub texture: String,
    /// In place of the picture: "?" waits, "..." is being rendered, "!" cannot be.
    pub mark: &'static str,
}

pub struct Thumbnails {
    size_pixels: (u32, u32),
    all: BTreeMap<String, Thumbnail>,
    render: Option<Render>,
}

/// How the saved pictures of a file start, whatever the file held.
fn picture_prefix(name: &str) -> String {
    let label = describe_file_name(name);
    format!("{label}-{:016x}-", hash_string64(name))
}

/// The saved pictures of what the file held before.
fn list_older_pictures(picture: &Path, name: &str) -> Vec<PathBuf> {
    let prefix = picture_prefix(name);
    let folder = picture.parent().and_then(|folder| folder.read_dir().ok());
    let pictures = folder.into_iter().flatten().flatten();
    pictures
        .filter(|entry| entry.file_name().to_string_lossy().starts_with(&prefix))
        .map(|entry| entry.path())
        .filter(|path| path != picture)
        .collect()
}

fn read_image(file: &Path) -> Result<Arc<Texture>> {
    let picture = read_png(file)?;
    let (width, height) = (picture.width, picture.height);
    Ok(Arc::new(Texture {
        logical_path: path_text(file),
        content_hash: Some(content_hash(&picture.rgba8)),
        header: TextureHeader {
            width,
            height,
            array_layers: 1,
            mip_levels: 1,
            pixel_format: PixelFormat::Rgba8Unorm,
            is_cubemap: 0,
            is_normal_map: 0,
            is_srgb: 0,
            is_opaque: 0,
            reserved: [0; 2],
        },
        mips: vec![Mip {
            level: 0,
            layer: 0,
            width,
            height,
            pixels: picture.rgba8,
        }],
    }))
}

impl Thumbnail {
    /// `image` shows until there is one of what the file holds now.
    fn new(
        files: &FileSystem,
        name: &str,
        source: ThumbnailSource,
        image: Option<Arc<Texture>>,
    ) -> Self {
        let file = source.content_hash.and_then(|content| {
            let prefix = picture_prefix(name);
            files.resolve_mounted_write_path(&format!("{FOLDER}/{prefix}{content:016x}.png"))
        });
        Self {
            source,
            step: if file.is_some() {
                Step::New
            } else {
                Step::Failed
            },
            image: image.filter(|_| file.is_some()),
            file,
            was_rendered: false,
        }
    }

    fn look_for_saved_picture(&mut self, name: &str) {
        let Some(file) = &self.file else {
            return;
        };
        if file.is_file() {
            match read_image(file) {
                Ok(image) => {
                    self.image = Some(image);
                    self.step = Step::Ready;
                }
                // One left half written by an Editor that was stopped is made again.
                Err(_) if !self.was_rendered && std::fs::remove_file(file).is_ok() => {
                    self.step = Step::Missing;
                }
                Err(error) => {
                    warn!("Thumbnail: {}", error.message);
                    self.step = Step::Failed;
                }
            }
            return;
        }
        self.step = Step::Missing;
        if self.image.is_none() {
            let older = list_older_pictures(file, name);
            self.image = older.iter().find_map(|file| read_image(file).ok());
        }
    }
}

impl Thumbnails {
    pub fn new(size_pixels: (u32, u32)) -> Self {
        Self {
            size_pixels,
            all: BTreeMap::new(),
            render: None,
        }
    }

    /// The files with a picture and what they hold now. Forgets all others.
    pub fn set_sources(&mut self, files: &FileSystem, sources: Vec<ThumbnailSource>) {
        let mut before = std::mem::take(&mut self.all);
        for source in sources {
            let name = source.name();
            let thumbnail = match before.remove(&name) {
                Some(known) if known.source == source => known,
                known => {
                    let image = known.and_then(|known| known.image);
                    Thumbnail::new(files, &name, source, image)
                }
            };
            self.all.insert(name, thumbnail);
        }
    }

    /// Renders again what could not be, for a person who removed the cause.
    pub fn retry_failed(&mut self) {
        for thumbnail in self.all.values_mut() {
            if thumbnail.step == Step::Failed && thumbnail.file.is_some() {
                thumbnail.step = Step::New;
                thumbnail.was_rendered = false;
            }
        }
    }

    /// In every frame. Loads the saved pictures of these files and renders the first one that has none, one at a time.
    pub fn update<'a>(
        &mut self,
        cx: &EditorContext,
        shown: impl IntoIterator<Item = &'a str>,
        may_render: bool,
    ) {
        self.look_at_render();
        for name in shown {
            let Some(thumbnail) = self.all.get_mut(name) else {
                continue;
            };
            if thumbnail.step == Step::New {
                thumbnail.look_for_saved_picture(name);
            }
            if thumbnail.step == Step::Missing && self.render.is_none() && may_render {
                self.render = start_render(cx, name, thumbnail, self.size_pixels);
            }
        }
    }

    fn look_at_render(&mut self) {
        // One that hangs must not keep the pictures after it from being made.
        const LONGEST: Duration = Duration::from_secs(180);
        let Some(render) = &mut self.render else {
            return;
        };
        let exit_code = render.process.exit_code();
        if exit_code.is_none() && render.started_at.elapsed() < LONGEST {
            return;
        }
        let errors = render.process.take_error_lines();
        let Some(Render { name, file, .. }) = self.render.take() else {
            return;
        };
        // A file that changed meanwhile has another picture to render.
        let thumbnail = self.all.get_mut(&name);
        let is_still_wanted = |thumbnail: &&mut Thumbnail| thumbnail.file.as_ref() == Some(&file);
        let Some(thumbnail) = thumbnail.filter(is_still_wanted) else {
            return;
        };
        if exit_code == Some(0) && file.is_file() {
            for older in list_older_pictures(&file, &name) {
                // One that stays is replaced by the next picture.
                _ = std::fs::remove_file(older);
            }
            thumbnail.step = Step::New;
            return;
        }
        thumbnail.step = Step::Failed;
        let end = exit_code.map_or_else(
            || "it took too long".to_owned(),
            |code| format!("exit code {code}"),
        );
        let reason = errors.last().map_or("no error output", String::as_str);
        warn!("The thumbnail of '{name}' was not rendered ({end}): {reason}");
    }

    pub fn show(&self, runtime: &Runtime, shell: &mut Shell, name: &str) -> ShownThumbnail {
        let thumbnail = self.all.get(name);
        if let Some(image) = thumbnail.and_then(|thumbnail| thumbnail.image.as_ref()) {
            let texture = format!("thumbnail:{name}");
            let image = runtime.ui_images().show(&texture, image);
            shell.ui_mut().set_texture(StringId::new(&texture), image);
            return ShownThumbnail { texture, mark: "" };
        }
        let mark = match thumbnail.map(|thumbnail| thumbnail.step) {
            Some(Step::Rendering) => "...",
            Some(Step::Failed) => "!",
            _ => "?",
        };
        ShownThumbnail {
            texture: String::new(),
            mark,
        }
    }
}

/// `None` when no program can render it now, or when it did not start.
fn start_render(
    cx: &EditorContext,
    name: &str,
    thumbnail: &mut Thumbnail,
    (width, height): (u32, u32),
) -> Option<Render> {
    let runtime = cx.runtime();
    let start = cx.program_start.filter(|_| runtime.has_graphics())?;
    let file = thumbnail.file.clone()?;
    let folder = file.parent()?;
    let picture = format!("capture/{}", file_name(&path_text(&file)));
    let source = &thumbnail.source;
    let (scene, request) = source.describe_render(runtime.files(), &picture);
    let mut command = Command::new(&start.program);
    command
        .args(["--render", "--no-hot-reload", "--scene", scene])
        .args(["--width", &width.to_string()])
        .args(["--height", &height.to_string()])
        .arg("--capture-dir")
        .arg(folder)
        .args(["--rpc", &request])
        .args(content_arguments(runtime, source.other_game.as_deref()));
    // The program says so when it cannot write there.
    _ = std::fs::create_dir_all(folder);
    match ChildProcess::start(command) {
        Ok(mut process) => {
            process.close_input();
            thumbnail.step = Step::Rendering;
            thumbnail.was_rendered = true;
            Some(Render {
                process,
                started_at: Instant::now(),
                name: name.to_owned(),
                file,
            })
        }
        Err(error) => {
            warn!("The thumbnail of '{name}' was not rendered: {error}");
            thumbnail.step = Step::Failed;
            None
        }
    }
}
