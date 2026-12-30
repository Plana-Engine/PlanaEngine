//! The command line of the cooker.

use clap::Parser;
use plana_asset::source_files::{
    MATERIAL_SUFFIX, SEA_SHORE_SUFFIX, TERRAIN_SUFFIX, WATER_FLOW_SUFFIX, has_suffix,
};
use plana_asset::source_files::{MODEL_EXTENSIONS, lower_extension};
use plana_core::logging::{self, History, Level};
use std::io::Read as _;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;

use crate::compression_cache::CompressionCache;
use crate::content::{self, ContentCook};
use crate::files::{self, CookedFile};
use crate::format::VideoHeader;
use crate::gltf_cook::{self, GltfCookOptions, GltfCookSummary};
use crate::packager::{self, GamePackageOptions};
use crate::texture::missing_file;
use crate::video_stills::{StillsWanted, read_stills};
use crate::vmd::VmdCookOptions;
use crate::{
    audio, far_mesh, fbx, level_files, material, sea_shore, terrain, texture, video, vmd,
    water_flow,
};
use plana_asset::far_mesh::FarMeshOrder;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::{bail, json_object};
use plana_platform::disk::path_text;

/// Cooks glTF 2.0, VRM and FBX models, images, light profiles, sounds, videos, VMD motions, materials, terrain, rivers
/// and beaches into the files that the engine loads.
#[derive(Clone, Debug, Default, PartialEq, Parser)]
#[command(name = "plana_cooker", no_binary_name = true)]
pub struct Options {
    /// Cook what changed since the last time in a whole content folder: the engine's content/ or a game's
    /// samples/<name>/content/
    #[arg(long, value_name = "DIR", conflicts_with = "input")]
    pub content: Option<PathBuf>,
    /// The file to cook, or a folder whose models are all cooked: .gltf .glb .vrm .fbx, .wav .flac .mp3 .ogg, .vmd,
    /// .png .jpg .tga .hdr, .ies, .mp4 .mov .webm .mkv (needs ffmpeg), .material.json, .water.json and .shore.json
    /// (over a cooked terrain model), .terrain.json (with its .terrain.heights.png and .terrain.layers.png)
    #[arg(
        short,
        long,
        value_name = "FILE|DIR",
        required_unless_present_any = ["content", "far_meshes"]
    )]
    pub input: Option<PathBuf>,
    /// Folder for the cooked files [default: cooked/ in the --content, else engine/content/cooked]
    #[arg(short, long, value_name = "DIR")]
    pub output: Option<PathBuf>,
    /// Key of the asset, or what the keys of a model start with [default: engine://<folder of its kind>/<file>]; for
    /// --content game:// or engine:// [default: game:// beside a .plana file]
    #[arg(long, value_name = "KEY")]
    pub prefix: Option<String>,
    /// The model of a .vmd, converted by scripts/content/convert_pmx_to_gltf.py
    #[arg(long, value_name = "GLTF")]
    pub model: Option<PathBuf>,
    /// The --prefix that this model was cooked with [default: engine://models/<model file>]
    #[arg(long, value_name = "KEY", requires = "model")]
    pub model_prefix: Option<String>,
    /// Cook again what is already cooked
    #[arg(long)]
    pub force: bool,
    /// Store textures as BC7 (BC5 normal maps), as games ship them; slow
    #[arg(long)]
    pub compress_textures: bool,
    /// Package the game in this folder, whose build is the --input, into the new folder --output: the program and
    /// Data/. `plana --package` makes that build and calls this
    #[arg(long, value_name = "DIR", requires_all = ["output", "engine_content"])]
    pub package: Option<PathBuf>,
    /// The engine's content folder, for --package
    #[arg(long, value_name = "DIR", requires = "package")]
    pub engine_content: Option<PathBuf>,
    /// Print as JSON the image files that an .fbx needs beside it, and cook nothing
    #[arg(long)]
    pub list_textures: bool,
    /// Print as JSON the content files that each scene of samples/<name>, the --input, has for itself
    #[arg(long)]
    pub list_level_files: bool,
    /// Print as JSON this many stills of the video --input, and cook nothing
    #[arg(long, value_name = "COUNT", requires = "largest_still")]
    pub list_stills: Option<u32>,
    /// The first second for --list-stills
    #[arg(long, value_name = "SEC", default_value_t = 0.0)]
    pub from_sec: f64,
    /// The last second for --list-stills [default: the end of the video]
    #[arg(long, value_name = "SEC", requires = "list_stills")]
    pub to_sec: Option<f64>,
    /// Make larger stills of --list-stills smaller, in pixels
    #[arg(long, num_args = 2, value_names = ["WIDTH", "HEIGHT"], requires = "list_stills")]
    pub largest_still: Vec<u32>,
    /// With --content, beside an engine that runs: leave the assets of deleted sources and of another build of the
    /// cooker
    #[arg(long, requires = "content")]
    pub while_running: bool,
    /// Merge the things of a level that are seen from far away into the folder --output, as the engine lists them in the
    /// standard input
    #[arg(long, requires = "output")]
    pub far_meshes: bool,
    /// Print a report of the cook as JSON
    #[arg(long)]
    pub json: bool,
}

impl Options {
    fn output(&self) -> PathBuf {
        let given = self.output.clone();
        given.unwrap_or_else(|| match &self.content {
            Some(content) => content.join("cooked"),
            None => "engine/content/cooked".into(),
        })
    }
}

static LOGGED: LazyLock<History> = LazyLock::new(|| History::new(History::DEFAULT_CAPACITY));

fn print_report(mut report: Json) {
    let logged = LOGGED.read(0, Level::Warn, usize::MAX).entries;
    report.set(
        "warnings",
        logged
            .into_iter()
            .map(|warning| warning.text)
            .collect::<Vec<_>>(),
    );
    print!("{}", report.to_canonical_text());
}

fn cached(file: &CookedFile) -> &'static str {
    if file.skipped_up_to_date {
        ", cached"
    } else {
        ""
    }
}

fn cook_image(options: &Options, file: &Path, key: Option<&str>) -> Result<()> {
    let image = texture::cook_image_file(
        file,
        &options.output(),
        key,
        options.force,
        options.compress_textures,
    )?;
    if options.json {
        print_report(json_object! {
            "ok": true,
            "texture_key": image.key,
            "cooked_path": image.file.cooked_path,
            "width": image.width,
            "height": image.height,
            "skipped_up_to_date": image.file.skipped_up_to_date,
            "manifest_path": image.file.manifest_path,
        });
    } else {
        let (key, path, width, height) = (
            &image.key,
            &image.file.cooked_path,
            image.width,
            image.height,
        );
        log::info!(
            "Cooked texture '{key}' -> {path} ({width}x{height}{})",
            cached(&image.file)
        );
    }
    Ok(())
}

fn cook_audio(options: &Options, file: &Path, key: Option<&str>) -> Result<()> {
    let sound = audio::cook_audio_file(
        file,
        &options.output(),
        key,
        audio::DEFAULT_BITRATE_KBPS,
        options.force,
    )?;
    if options.json {
        print_report(json_object! {
            "ok": true,
            "audio_key": sound.key,
            "cooked_path": sound.file.cooked_path,
            "total_frames": sound.total_frames,
            "channels": sound.channels,
            "skipped_up_to_date": sound.file.skipped_up_to_date,
            "manifest_path": sound.file.manifest_path,
        });
    } else {
        let (key, path, frames, channels) = (
            &sound.key,
            &sound.file.cooked_path,
            sound.total_frames,
            sound.channels,
        );
        log::info!(
            "Cooked audio '{key}' -> {path} ({frames} frames, {channels} ch{})",
            cached(&sound.file)
        );
    }
    Ok(())
}

fn cook_material(options: &Options, file: &Path, key: Option<&str>) -> Result<Vec<String>> {
    let cooked = material::cook_material_file(file, &options.output(), key, options.force)?;
    if options.json {
        print_report(json_object! {
            "ok": true,
            "material_key": cooked.key,
            "cooked_path": cooked.file.cooked_path,
            "custom_shader_path": cooked.custom_shader,
            "skipped_up_to_date": cooked.file.skipped_up_to_date,
            "manifest_path": cooked.file.manifest_path,
        });
    } else if cooked.file.skipped_up_to_date {
        log::info!(
            "Material '{}' is already cooked from this source",
            cooked.key
        );
    } else {
        log::info!(
            "Cooked material '{}' -> {}",
            cooked.key,
            cooked.file.cooked_path
        );
    }
    Ok(cooked.read_files)
}

fn cook_vmd(options: &Options, file: &Path, key: Option<&str>) -> Result<()> {
    let Some(model) = &options.model else {
        bail!("a .vmd needs --model <GLTF>");
    };
    let vmd_options = VmdCookOptions {
        key: key.map(str::to_owned),
        model_prefix: options.model_prefix.clone(),
        force: options.force,
        ..VmdCookOptions::default()
    };
    let motion = vmd::cook_vmd_file(file, model, &options.output(), &vmd_options)?;
    let stats = motion.stats;
    if options.json {
        print_report(json_object! {
            "ok": true,
            "motion_key": motion.key,
            "cooked_path": motion.file.cooked_path,
            "duration_sec": motion.duration_sec,
            "cut_times": motion.cut_times,
            "bone_channels": stats.bone_channels,
            "ik_channels": stats.ik_channels,
            "camera_keys": stats.camera_keys,
            "light_keys": stats.light_keys,
            "unmatched_bones_cp932_hex": stats.unmatched_bones,
            "unmatched_morphs_cp932_hex": stats.unmatched_morphs,
            "baked_samples": stats.baked_samples,
            "kept_samples": stats.kept_samples,
            "skipped_up_to_date": motion.file.skipped_up_to_date,
            "manifest_path": motion.file.manifest_path,
        });
    } else {
        log::info!(
            "Cooked motion '{}' -> {} ({:.2} s, {} bone channels, {} cuts, {} unmatched bones, {} unmatched morphs{})",
            motion.key,
            motion.file.cooked_path,
            motion.duration_sec,
            stats.bone_channels,
            motion.cut_times.len(),
            stats.unmatched_bones.len(),
            stats.unmatched_morphs.len(),
            cached(&motion.file)
        );
    }
    Ok(())
}

fn cook_video(options: &Options, file: &Path, key: Option<&str>) -> Result<()> {
    let cooked = video::cook_video_file(file, &options.output(), key, options.force)?;
    let (key, path) = (&cooked.key, &cooked.cooked_path);
    if options.json {
        let mut report = json_object! {
            "ok": true,
            "video_key": key.clone(),
            "cooked_path": path.clone(),
            "skipped_up_to_date": cooked.fresh.is_none(),
            "manifest_path": cooked.manifest_path,
        };
        if let Some(fresh) = cooked.fresh {
            report.set("width", fresh.header.width);
            report.set("height", fresh.header.height);
            report.set("frame_count", fresh.frame_count);
            report.set("duration_us", fresh.header.duration_us);
        }
        print_report(report);
    } else if let Some(fresh) = cooked.fresh {
        let VideoHeader {
            width,
            height,
            duration_us,
        } = fresh.header;
        let seconds = duration_us as f64 / 1e6;
        let frames = fresh.frame_count;
        log::info!(
            "Cooked video '{key}' -> {path} ({width}x{height}, {frames} frames, {seconds:.2} s)"
        );
    } else {
        log::info!("Video '{key}' is already cooked from this source");
    }
    Ok(())
}

fn cook_terrain(options: &Options, file: &Path, key: Option<&str>) -> Result<Vec<String>> {
    let cooked = terrain::cook_terrain_file(file, &options.output(), key, options.force)?;
    let (count_x, count_z) = (cooked.header.sample_count_x, cooked.header.sample_count_z);
    if options.json {
        print_report(json_object! {
            "ok": true,
            "terrain_key": cooked.key,
            "cooked_path": cooked.file.cooked_path,
            "skipped_up_to_date": cooked.file.skipped_up_to_date,
            "manifest_path": cooked.file.manifest_path,
            "sample_count_x": count_x,
            "sample_count_z": count_z,
        });
    } else {
        log::info!(
            "Cooked terrain '{}' -> {} ({count_x} x {count_z} heights)",
            cooked.key,
            cooked.file.cooked_path
        );
    }
    Ok(cooked.companion_files)
}

fn cook_sea_shore(options: &Options, file: &Path, key: Option<&str>) -> Result<()> {
    let cooked = sea_shore::cook_sea_shore_file(file, &options.output(), key, options.force)?;
    let (key, path) = (&cooked.key, &cooked.cooked_path);
    if options.json {
        let mut report = json_object! {
            "ok": true,
            "sea_shore_key": key.clone(),
            "cooked_path": path.clone(),
            "skipped_up_to_date": cooked.fresh.is_none(),
            "manifest_path": cooked.manifest_path,
        };
        if let Some(fresh) = cooked.fresh {
            report.set("cell_count_x", fresh.cell_count_x);
            report.set("cell_count_z", fresh.cell_count_z);
            report.set("level_count", fresh.level_count);
        }
        print_report(report);
    } else if let Some(fresh) = cooked.fresh {
        log::info!(
            "Cooked sea shore '{key}' -> {path} ({} x {} cells, {} levels)",
            fresh.cell_count_x,
            fresh.cell_count_z,
            fresh.level_count
        );
    } else {
        log::info!("Sea shore '{key}' is already cooked from this source");
    }
    Ok(())
}

fn cook_water_flow(options: &Options, file: &Path, key: Option<&str>) -> Result<()> {
    let cooked = water_flow::cook_water_flow_file(file, &options.output(), key, options.force)?;
    let (key, path) = (&cooked.key, &cooked.cooked_path);
    if options.json {
        let mut report = json_object! {
            "ok": true,
            "water_flow_key": key.clone(),
            "surface_mesh_key": cooked.surface_mesh_key,
            "cooked_path": path.clone(),
            "skipped_up_to_date": cooked.fresh.is_none(),
            "manifest_path": cooked.manifest_path,
        };
        if let Some(fresh) = cooked.fresh {
            report.set("cell_count_x", fresh.cell_count_x);
            report.set("cell_count_z", fresh.cell_count_z);
            report.set("simulated_sec", fresh.simulated_sec);
        }
        print_report(report);
    } else if let Some(fresh) = cooked.fresh {
        let (count_x, count_z, seconds) =
            (fresh.cell_count_x, fresh.cell_count_z, fresh.simulated_sec);
        log::info!(
            "Cooked water flow '{key}' -> {path} ({count_x} x {count_z} cells, settled within {seconds:.0} s)"
        );
    } else {
        log::info!("Water flow '{key}' is already cooked from this source");
    }
    Ok(())
}

struct ModelSource {
    file: PathBuf,
    key: Option<String>,
}

fn find_model_sources(directory: &Path, prefix: Option<&str>) -> Result<Vec<ModelSource>> {
    fn add_files(folder: &Path, found: &mut Vec<PathBuf>) -> std::io::Result<()> {
        for entry in std::fs::read_dir(folder)? {
            let entry = entry?;
            let path = entry.path();
            if entry.file_type()?.is_dir() {
                add_files(&path, found)?;
            } else if path.is_file() && MODEL_EXTENSIONS.contains(&lower_extension(&path).as_str())
            {
                found.push(path);
            }
        }
        Ok(())
    }
    let base = prefix.unwrap_or("engine://models");
    let mut found = Vec::new();
    if let Err(error) = add_files(directory, &mut found) {
        bail!("cannot list the files in {}: {error}", path_text(directory));
    }
    found.sort();
    Ok(found
        .into_iter()
        .map(|file| {
            let name = path_text(file.strip_prefix(directory).unwrap_or(&file));
            ModelSource {
                key: Some(format!("{base}/{name}")),
                file,
            }
        })
        .collect())
}

/// Returns the files that it read.
fn cook_models(options: &Options, sources: &[ModelSource]) -> Result<Vec<String>> {
    let mut read_files = Vec::new();
    let mut total = GltfCookSummary::default();
    let mut humanoids = Json::array();
    for source in sources {
        let gltf_options = GltfCookOptions {
            force: options.force,
            compress_textures: options.compress_textures,
            key: source.key.clone(),
        };
        let cooked = gltf_cook::cook_gltf_file(&source.file, &options.output(), &gltf_options)
            .context(path_text(&source.file))?;
        read_files.push(path_text(&source.file));
        read_files.extend(cooked.companion_files);
        total.meshes += cooked.meshes;
        total.textures += cooked.textures;
        total.materials += cooked.materials;
        total.skeletons += cooked.skeletons;
        total.animations += cooked.animations;
        total.skipped_up_to_date += cooked.skipped_up_to_date;
        total.manifest_path = cooked.manifest_path;
        if let Some(humanoid) = cooked.humanoid {
            humanoids.push(json_object! {
                "model": humanoid.model,
                "mapped_bones": humanoid.mapped_bones,
                "missing_required_bones": humanoid.missing_required_bones,
            });
        }
    }
    if options.json {
        print_report(json_object! {
            "ok": true,
            "files_processed": sources.len() as u64,
            "meshes_cooked": total.meshes,
            "textures_cooked": total.textures,
            "materials_cooked": total.materials,
            "skeletons_cooked": total.skeletons,
            "animations_cooked": total.animations,
            "humanoids": humanoids,
            "skipped_up_to_date": total.skipped_up_to_date,
            "manifest_path": total.manifest_path,
        });
        return Ok(read_files);
    }
    log::info!(
        "Cooked {} glTF file(s): {} meshes, {} textures, {} materials, {} skeletons, {} animations ({} cached)",
        sources.len(),
        total.meshes,
        total.textures,
        total.materials,
        total.skeletons,
        total.animations,
        total.skipped_up_to_date
    );
    Ok(read_files)
}

/// Cooks one source file and returns the other files that it read.
pub fn cook_file(options: &Options, file: &Path, key: Option<&str>) -> Result<Vec<String>> {
    let extension = lower_extension(file);
    let name = files::file_name_text(file);
    let nothing_else = |()| Vec::new();
    let cooked = match extension.as_str() {
        ".wav" | ".flac" | ".mp3" | ".ogg" => cook_audio(options, file, key).map(nothing_else),
        ".png" | ".jpg" | ".jpeg" | ".tga" | ".hdr" | ".ies" => {
            cook_image(options, file, key).map(nothing_else)
        }
        _ if video::is_video_extension(&extension) => {
            cook_video(options, file, key).map(nothing_else)
        }
        ".vmd" => cook_vmd(options, file, key).map(nothing_else),
        _ if has_suffix(&name, MATERIAL_SUFFIX) => cook_material(options, file, key),
        _ if has_suffix(&name, TERRAIN_SUFFIX) => cook_terrain(options, file, key),
        _ if has_suffix(&name, WATER_FLOW_SUFFIX) => {
            cook_water_flow(options, file, key).map(nothing_else)
        }
        _ if has_suffix(&name, SEA_SHORE_SUFFIX) => {
            cook_sea_shore(options, file, key).map(nothing_else)
        }
        _ => {
            let source = ModelSource {
                file: file.to_path_buf(),
                key: key.map(str::to_owned),
            };
            return cook_models(options, &[source]);
        }
    };
    cooked.context(path_text(file))
}

fn list_textures(model: &Path) -> Result<()> {
    let textures = fbx::list_texture_files(model)?;
    let found: Vec<_> = textures.found.iter().map(|file| path_text(file)).collect();
    let report = json_object! { "found": found, "missing": textures.missing };
    print!("{}", report.to_canonical_text());
    Ok(())
}

fn list_stills(video: &Path, wanted: &StillsWanted) -> Result<()> {
    print!("{}", read_stills(video, wanted)?.to_canonical_text());
    Ok(())
}

fn list_level_files(game: &Path) -> Result<()> {
    let mut report = Json::object();
    for (level, files) in level_files::find_level_files(game)? {
        report.set(&level, files);
    }
    print!("{}", report.to_canonical_text());
    Ok(())
}

fn package(game: &Path, engine_content: &Path, build: &Path, output: &Path) -> Result<()> {
    let packaged = packager::package_game(&GamePackageOptions {
        game,
        engine_content,
        build,
        output,
    })?;
    log::info!(
        "Packaged {} into {} ({} files in {})",
        path_text(game),
        path_text(output),
        packaged.packed_file_count,
        path_text(&packaged.pak_path)
    );
    Ok(())
}

fn cook_folder(options: &Options, content: &Path) -> Result<()> {
    let folder = ContentCook {
        content,
        key_start: options
            .prefix
            .as_deref()
            .unwrap_or_else(|| content::key_start_of(content)),
        output: &options.output(),
        compress_textures: options.compress_textures,
        force: options.force,
        while_running: options.while_running,
    };
    let for_a_file = Options {
        json: false,
        ..options.clone()
    };
    let cook = |file: &Path, key: &str| cook_file(&for_a_file, file, Some(key));
    let summary = content::cook_content(&folder, cook)?;
    if options.json {
        let mut failed = Json::object();
        for (key, error) in &summary.failed {
            failed.set(key, error.as_str());
        }
        print_report(json_object! {
            "ok": summary.failed.is_empty(),
            "cooked": summary.cooked,
            "unchanged": summary.unchanged as u64,
            "failed": failed,
            "deleted": summary.deleted,
        });
        return Ok(());
    }
    if !summary.cooked.is_empty() {
        log::info!(
            "{}: {} files cooked, {} unchanged",
            path_text(content),
            summary.cooked.len(),
            summary.unchanged
        );
    }
    summary.check()
}

fn run_options(options: &Options) -> Result<()> {
    if let Some(content) = &options.content {
        return cook_folder(options, content);
    }
    if options.far_meshes {
        let mut order = Vec::new();
        std::io::stdin()
            .read_to_end(&mut order)
            .map_err(|error| Error::invalid(format!("the order cannot be read: {error}")))?;
        let order = FarMeshOrder::parse(&Json::parse(&order)?)?;
        let count = far_mesh::cook_far_meshes(&order, &options.output())?;
        print_report(json_object! { "ok": true, "far_meshes": count as u64 });
        return Ok(());
    }
    let Some(input) = &options.input else {
        bail!("there is nothing to cook");
    };
    if !input.exists() {
        return Err(missing_file(input));
    }
    let key = options.prefix.as_deref();
    if options.list_level_files {
        list_level_files(input)
    } else if options.list_textures {
        list_textures(input)
    } else if let (Some(count), &[width, height]) =
        (options.list_stills, &options.largest_still[..])
    {
        list_stills(
            input,
            &StillsWanted {
                count,
                from_sec: options.from_sec,
                to_sec: options.to_sec,
                largest: (width, height),
            },
        )
    } else if let (Some(game), Some(content)) = (&options.package, &options.engine_content) {
        package(game, content, input, &options.output()).context(path_text(game))
    } else if input.is_dir() {
        let sources = find_model_sources(input, key)?;
        if sources.is_empty() {
            bail!("{} holds no .gltf, .glb, .vrm or .fbx", path_text(input));
        }
        cook_models(options, &sources).map(drop)
    } else {
        cook_file(options, input, key).map(drop)
    }
}

/// `args` come without the name of the program. Returns the exit code: 1 for a failed cook, 2 for bad options.
pub fn run(args: &[String]) -> u8 {
    logging::start();
    LazyLock::force(&LOGGED);
    let options = match Options::try_parse_from(args) {
        Ok(options) => options,
        Err(answer) => {
            // A console that is gone cannot show it either way.
            let _ = answer.print();
            return answer.exit_code() as u8;
        }
    };
    let done = run_options(&options);
    if options.compress_textures
        && let Some(cache) = CompressionCache::of_this_person()
    {
        cache.remove_oldest();
    }
    match done {
        Ok(()) => 0,
        Err(error) => {
            eprintln!("Error: {error}");
            1
        }
    }
}
