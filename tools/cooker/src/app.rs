//! The command line of the cooker.

use plana_asset::source_files::{MODEL_EXTENSIONS, lower_extension};
use plana_core::logging::{self, History, Level};
use std::path::{Path, PathBuf};
use std::sync::LazyLock;

use crate::content::{self, ContentCook};
use crate::files::{self, CookedFile};
use crate::format::VideoHeader;
use crate::gltf_cook::{self, GltfCookOptions, GltfCookSummary};
use crate::packager::{self, GamePackageOptions};
use crate::used_assets::{self, GameFolders};
use crate::vmd::VmdCookOptions;
use crate::{
    audio, fbx, level_files, material, sea_shore, terrain, texture, video, vmd, water_flow,
};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::{bail, json_object};
use plana_platform::disk::path_text;

pub const USAGE: &str = include_str!("usage.txt");

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Options {
    pub input: String,
    pub output: String,
    pub content: Option<String>,
    /// Empty for the default of the kind of file.
    pub prefix: String,
    pub model: Option<String>,
    /// Empty for the default of the model.
    pub model_prefix: String,
    /// The games/<name> to package.
    pub package: Option<String>,
    pub checked_game: Option<String>,
    pub checked_engine: Option<String>,
    pub show_help: bool,
    pub force: bool,
    pub compress_textures: bool,
    pub list_textures: bool,
    pub list_level_files: bool,
    pub print_json: bool,
}

pub fn parse_args(args: &[String]) -> Result<Options> {
    let mut options = Options::default();
    let [mut input, mut output, mut prefix, mut model_prefix] = [const { None }; 4];
    let mut rest = args.iter();
    while let Some(arg) = rest.next() {
        let set: &mut Option<String> = match arg.as_str() {
            "-h" | "--help" => {
                options.show_help = true;
                return Ok(options);
            }
            "--force" => {
                options.force = true;
                continue;
            }
            "--compress-textures" => {
                options.compress_textures = true;
                continue;
            }
            "--list-textures" => {
                options.list_textures = true;
                continue;
            }
            "--list-level-files" => {
                options.list_level_files = true;
                continue;
            }
            "--json" => {
                options.print_json = true;
                continue;
            }
            "--input" | "-i" => &mut input,
            "--output" | "-o" => &mut output,
            "--prefix" => &mut prefix,
            "--content" => &mut options.content,
            "--model" => &mut options.model,
            "--model-prefix" => &mut model_prefix,
            "--package" => &mut options.package,
            "--check-game" => &mut options.checked_game,
            "--check-engine" => &mut options.checked_engine,
            _ => bail!("Unknown option: '{arg}'"),
        };
        let Some(value) = rest.next() else {
            bail!("Missing value for '{arg}'");
        };
        *set = Some(value.clone()).filter(|value| !value.is_empty());
    }
    match (input, &options.content) {
        (Some(input), None) => options.input = input,
        (None, Some(content)) => {
            options.output = output.unwrap_or_else(|| format!("{content}/cooked"));
            return Ok(options);
        }
        (None, None) => bail!("--input <FILE|DIR> or --content <DIR> is required"),
        (Some(_), Some(_)) => {
            bail!("--content <DIR> already names what is cooked, without --input")
        }
    }
    options.prefix = prefix.unwrap_or_default();
    options.model_prefix = model_prefix.unwrap_or_default();
    if options.package.is_some() && output.is_none() {
        bail!("--package needs --output <DIR>, the package folder");
    }
    options.output = output.unwrap_or_else(|| "content/cooked".to_owned());
    Ok(options)
}

static LOGGED: LazyLock<History> = LazyLock::new(|| History::new(History::DEFAULT_CAPACITY));

fn print_report(mut report: Json) {
    let logged = LOGGED.read(0, Level::Warn, usize::MAX).entries;
    report.set(
        "Warnings",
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

fn cook_image(options: &Options, file: &Path) -> Result<()> {
    let image = texture::cook_image_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
        options.compress_textures,
    )?;
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "TextureKey": image.key,
            "CookedPath": image.file.cooked_path,
            "Width": image.width,
            "Height": image.height,
            "SkippedUpToDate": image.file.skipped_up_to_date,
            "ManifestPath": image.file.manifest_path,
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

fn cook_audio(options: &Options, file: &Path) -> Result<()> {
    let sound = audio::cook_audio_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        audio::DEFAULT_BITRATE_KBPS,
        options.force,
    )?;
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "AudioKey": sound.key,
            "CookedPath": sound.file.cooked_path,
            "TotalFrames": sound.total_frames,
            "Channels": sound.channels,
            "SkippedUpToDate": sound.file.skipped_up_to_date,
            "ManifestPath": sound.file.manifest_path,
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

fn cook_material(options: &Options, file: &Path) -> Result<Vec<String>> {
    let cooked = material::cook_material_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
    )?;
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "MaterialKey": cooked.key,
            "CookedPath": cooked.file.cooked_path,
            "CustomShaderPath": cooked.custom_shader.unwrap_or_default(),
            "SkippedUpToDate": cooked.file.skipped_up_to_date,
            "ManifestPath": cooked.file.manifest_path,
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
    Ok(cooked.parent_files)
}

fn cook_vmd(options: &Options, file: &Path) -> std::result::Result<(), String> {
    let Some(model) = &options.model else {
        return Err("Error: --model <GLTF> is required for .vmd input".to_owned());
    };
    let vmd_options = VmdCookOptions {
        key: options.prefix.clone(),
        model_prefix: options.model_prefix.clone(),
        force: options.force,
        ..VmdCookOptions::default()
    };
    let motion = vmd::cook_vmd_file(
        file,
        Path::new(model),
        Path::new(&options.output),
        &vmd_options,
    )
    .map_err(|error| cook_failure(file, &error))?;
    let stats = motion.stats;
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "MotionKey": motion.key,
            "CookedPath": motion.file.cooked_path,
            "DurationSec": motion.duration_sec,
            "CutTimes": motion.cut_times,
            "BoneChannels": stats.bone_channels,
            "IkChannels": stats.ik_channels,
            "CameraKeys": stats.camera_keys,
            "LightKeys": stats.light_keys,
            "UnmatchedBonesCp932Hex": stats.unmatched_bones,
            "UnmatchedMorphsCp932Hex": stats.unmatched_morphs,
            "BakedSamples": stats.baked_samples,
            "KeptSamples": stats.kept_samples,
            "SkippedUpToDate": motion.file.skipped_up_to_date,
            "ManifestPath": motion.file.manifest_path,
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

fn cook_video(options: &Options, file: &Path) -> Result<()> {
    let cooked = video::cook_video_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
    )?;
    let (key, path) = (&cooked.key, &cooked.cooked_path);
    if options.print_json {
        let mut report = json_object! {
            "Ok": true,
            "VideoKey": key.clone(),
            "CookedPath": path.clone(),
            "SkippedUpToDate": cooked.fresh.is_none(),
            "ManifestPath": cooked.manifest_path,
        };
        if let Some(fresh) = cooked.fresh {
            report.set("Width", fresh.header.width);
            report.set("Height", fresh.header.height);
            report.set("FrameCount", fresh.frame_count);
            report.set("DurationUs", fresh.header.duration_us);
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

fn cook_terrain(options: &Options, file: &Path) -> Result<Vec<String>> {
    let cooked = terrain::cook_terrain_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
    )?;
    let (count_x, count_z) = (cooked.header.sample_count_x, cooked.header.sample_count_z);
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "TerrainKey": cooked.key,
            "CookedPath": cooked.file.cooked_path,
            "SkippedUpToDate": cooked.file.skipped_up_to_date,
            "ManifestPath": cooked.file.manifest_path,
            "SampleCountX": count_x,
            "SampleCountZ": count_z,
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

fn cook_sea_shore(options: &Options, file: &Path) -> Result<()> {
    let cooked = sea_shore::cook_sea_shore_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
    )?;
    let header = &cooked.header;
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "SeaShoreKey": cooked.key,
            "CookedPath": cooked.file.cooked_path,
            "ManifestPath": cooked.file.manifest_path,
            "CellCountX": header.cell_count_x,
            "CellCountZ": header.cell_count_z,
            "LevelCount": header.level_count,
        });
    } else {
        log::info!(
            "Cooked sea shore '{}' -> {} ({} x {} cells, {} levels)",
            cooked.key,
            cooked.file.cooked_path,
            header.cell_count_x,
            header.cell_count_z,
            header.level_count
        );
    }
    Ok(())
}

fn cook_water_flow(options: &Options, file: &Path) -> Result<()> {
    let cooked = water_flow::cook_water_flow_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
    )?;
    let (key, path) = (&cooked.key, &cooked.cooked_path);
    if options.print_json {
        let mut report = json_object! {
            "Ok": true,
            "WaterFlowKey": key.clone(),
            "SurfaceMeshKey": cooked.surface_mesh_key,
            "CookedPath": path.clone(),
            "SkippedUpToDate": cooked.fresh.is_none(),
            "ManifestPath": cooked.manifest_path,
        };
        if let Some(fresh) = cooked.fresh {
            report.set("CellCountX", fresh.cell_count_x);
            report.set("CellCountZ", fresh.cell_count_z);
            report.set("SimulatedSec", fresh.simulated_sec);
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
    prefix: String,
}

fn find_model_sources(directory: &Path, prefix: &str) -> Result<Vec<ModelSource>> {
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
    let base = if prefix.is_empty() {
        "engine://models"
    } else {
        prefix
    };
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
                prefix: format!("{base}/{name}"),
                file,
            }
        })
        .collect())
}

fn cook_models(
    options: &Options,
    sources: &[ModelSource],
) -> std::result::Result<Vec<String>, String> {
    if sources.is_empty() {
        return Err(format!(
            "Error: No .gltf, .glb, .vrm or .fbx files found in {}",
            options.input
        ));
    }
    let mut read_files = Vec::new();
    let mut total = GltfCookSummary::default();
    let mut humanoids = Json::array();
    for source in sources {
        let gltf_options = GltfCookOptions {
            force: options.force,
            compress_textures: options.compress_textures,
            key: source.prefix.clone(),
        };
        let cooked =
            gltf_cook::cook_gltf_file(&source.file, Path::new(&options.output), &gltf_options)
                .map_err(|error| cook_failure(&source.file, &error))?;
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
                "Model": humanoid.model,
                "MappedBones": humanoid.mapped_bones,
                "MissingRequiredBones": humanoid.missing_required_bones,
            });
        }
    }
    if options.print_json {
        print_report(json_object! {
            "Ok": true,
            "FilesProcessed": sources.len() as u64,
            "MeshesCooked": total.meshes,
            "TexturesCooked": total.textures,
            "MaterialsCooked": total.materials,
            "SkeletonsCooked": total.skeletons,
            "AnimationsCooked": total.animations,
            "Humanoids": humanoids,
            "SkippedUpToDate": total.skipped_up_to_date,
            "ManifestPath": total.manifest_path,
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

fn cook_failure(file: &Path, error: &plana_core::error::Error) -> String {
    format!("Error cooking '{}': {error}", path_text(file))
}

/// Cooks one source file and returns the other files that it read.
pub fn cook_file(options: &Options, file: &Path) -> std::result::Result<Vec<String>, String> {
    let extension = lower_extension(file);
    let name = files::file_name_text(file);
    let cooked = match extension.as_str() {
        ".wav" | ".flac" | ".mp3" | ".ogg" => cook_audio(options, file).map(|()| Vec::new()),
        ".png" | ".jpg" | ".jpeg" | ".tga" | ".hdr" | ".ies" => {
            cook_image(options, file).map(|()| Vec::new())
        }
        _ if video::is_video_extension(&extension) => {
            cook_video(options, file).map(|()| Vec::new())
        }
        ".vmd" => return cook_vmd(options, file).map(|()| Vec::new()),
        _ if options.list_textures => {
            let textures =
                fbx::list_texture_files(file).map_err(|error| format!("Error: {error}"))?;
            let found: Vec<String> = textures
                .found
                .iter()
                .map(|texture| path_text(texture))
                .collect();
            print!(
                "{}",
                json_object! { "Found": found, "Missing": textures.missing }.to_canonical_text()
            );
            return Ok(Vec::new());
        }
        _ if material::is_material_file_name(&name) => cook_material(options, file),
        _ if terrain::is_terrain_file_name(&name) => cook_terrain(options, file),
        _ if water_flow::is_water_flow_file_name(&name) => {
            cook_water_flow(options, file).map(|()| Vec::new())
        }
        _ if sea_shore::is_sea_shore_file_name(&name) => {
            cook_sea_shore(options, file).map(|()| Vec::new())
        }
        _ => {
            let source = ModelSource {
                file: file.to_path_buf(),
                prefix: options.prefix.clone(),
            };
            return cook_models(options, &[source]);
        }
    };
    cooked.map_err(|error| cook_failure(file, &error))
}

fn package(options: &Options, game: &Path) -> Result<()> {
    let packaged = packager::package_game(&GamePackageOptions {
        game,
        build: Path::new(&options.input),
        output: Path::new(&options.output),
    })?;
    log::info!(
        "Packaged {} into {} ({} files in {})",
        path_text(game),
        options.output,
        packaged.packed_file_count,
        path_text(&packaged.pak_path)
    );
    Ok(())
}

fn check_game(content: &Path, game: &Path) -> Result<()> {
    used_assets::check_engine_names(&GameFolders {
        engine_content: content,
        cooked_engine: &content.join("cooked"),
        game,
    })
}

fn cook_folder(options: &Options, content: &str) -> std::result::Result<(), String> {
    let cooked = content::cook_content(
        &ContentCook {
            content: Path::new(content),
            output: Path::new(&options.output),
            compress_textures: options.compress_textures,
            force: options.force,
        },
        |file, key| {
            let options = Options {
                prefix: key.to_owned(),
                ..options.clone()
            };
            cook_file(&options, file)
        },
    );
    let summary = cooked.map_err(|error| format!("Error: {error}"))?;
    if summary.cooked > 0 {
        log::info!(
            "{content}: {} files cooked, {} unchanged",
            summary.cooked,
            summary.unchanged
        );
    }
    Ok(())
}

fn run_options(options: &Options) -> std::result::Result<(), String> {
    if let Some(content) = &options.content {
        return cook_folder(options, content);
    }
    let input = Path::new(&options.input);
    if !input.exists() {
        return Err(format!("Error: Input path not found: {}", path_text(input)));
    }
    if let Some(game) = &options.checked_game {
        return check_game(input, Path::new(game)).map_err(|error| format!("Error: {error}"));
    }
    if let Some(engine) = &options.checked_engine {
        return used_assets::check_engine_code(input, Path::new(engine))
            .map_err(|error| format!("Error: {error}"));
    }
    if options.list_level_files {
        let levels =
            level_files::find_level_files(input).map_err(|error| format!("Error: {error}"))?;
        let mut report = Json::object();
        for (level, files) in levels {
            report.set(&level, files);
        }
        print!("{}", report.to_canonical_text());
        return Ok(());
    }
    if let Some(game) = &options.package {
        return package(options, Path::new(game))
            .map_err(|error| format!("Error packaging '{game}': {error}"));
    }
    if input.is_dir() {
        let sources = find_model_sources(input, &options.prefix)
            .map_err(|error| format!("Error: {error}"))?;
        cook_models(options, &sources).map(drop)
    } else {
        cook_file(options, input).map(drop)
    }
}

/// Returns the exit code.
pub fn run(args: &[String]) -> u8 {
    logging::start();
    LazyLock::force(&LOGGED);
    let options = match parse_args(args) {
        Ok(options) => options,
        Err(error) => {
            eprint!("Error: {error}\n\n{USAGE}");
            return 1;
        }
    };
    if options.show_help {
        print!("{USAGE}");
        return 0;
    }
    match run_options(&options) {
        Ok(()) => 0,
        Err(message) => {
            eprintln!("{message}");
            1
        }
    }
}
