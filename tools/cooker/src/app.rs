//! The command line of the cooker.

use plana_core::logging::{self, History, Level};
use std::path::{Path, PathBuf};
use std::sync::LazyLock;

use crate::files::{self, CookedFile, MODEL_EXTENSIONS, path_text};
use crate::format::VideoHeader;
use crate::gltf_cook::{self, GltfCookOptions, GltfCookSummary};
use crate::packager::{self, GamePackageRequest};
use crate::used_assets::{self, GameFolders};
use crate::vmd::VmdCookOptions;
use crate::{audio, fbx, level_files, material, sea_shore, texture, video, vmd, water_flow};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::{bail, json_object};

pub const USAGE: &str = include_str!("usage.txt");

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Options {
    pub input: String,
    pub output: String,
    pub prefix: String,
    pub stamp: String,
    pub model: String,
    pub model_prefix: String,
    pub package_game: String,
    pub game_source: String,
    pub checked_game: String,
    pub checked_engine: String,
    pub show_help: bool,
    pub generate_lods: bool,
    pub generate_mipmaps: bool,
    pub force: bool,
    pub compress_textures: bool,
    pub list_textures: bool,
    pub list_level_files: bool,
    pub print_json: bool,
}

impl Default for Options {
    fn default() -> Self {
        Self {
            input: String::new(),
            output: String::new(),
            prefix: String::new(),
            stamp: String::new(),
            model: String::new(),
            model_prefix: String::new(),
            package_game: String::new(),
            game_source: String::new(),
            checked_game: String::new(),
            checked_engine: String::new(),
            show_help: false,
            generate_lods: true,
            generate_mipmaps: true,
            force: false,
            compress_textures: false,
            list_textures: false,
            list_level_files: false,
            print_json: false,
        }
    }
}

pub fn parse_args(args: &[String]) -> Result<Options> {
    let mut options = Options::default();
    let mut rest = args.iter();
    while let Some(arg) = rest.next() {
        let target = match arg.as_str() {
            "-h" | "--help" => {
                options.show_help = true;
                return Ok(options);
            }
            "--no-lods" => {
                options.generate_lods = false;
                continue;
            }
            "--no-mips" => {
                options.generate_mipmaps = false;
                continue;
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
            "--input" | "-i" => &mut options.input,
            "--output" | "-o" => &mut options.output,
            "--prefix" => &mut options.prefix,
            "--stamp" => &mut options.stamp,
            "--model" => &mut options.model,
            "--model-prefix" => &mut options.model_prefix,
            "--package" => &mut options.package_game,
            "--game-source" => &mut options.game_source,
            "--check-game" => &mut options.checked_game,
            "--check-engine" => &mut options.checked_engine,
            _ => bail!("Unknown option: '{arg}'"),
        };
        let Some(value) = rest.next() else {
            bail!("Missing value for '{arg}'");
        };
        target.clone_from(value);
    }
    if options.input.is_empty() {
        bail!("--input <FILE|DIR> is required");
    }
    if !options.package_game.is_empty() && options.game_source.is_empty() {
        bail!("--package needs --game-source <DIR>, the game's games/<name>");
    }
    if options.output.is_empty() {
        if !options.package_game.is_empty() {
            bail!("--package needs --output <DIR>, the package folder");
        }
        "content/cooked".clone_into(&mut options.output);
    }
    Ok(options)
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

fn cook_image(options: &Options, file: &Path) -> Result<()> {
    let image = texture::cook_image_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.generate_mipmaps,
        options.force,
        options.compress_textures,
    )?;
    if options.print_json {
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

fn cook_material(options: &Options, file: &Path) -> Result<Vec<String>> {
    let cooked = material::cook_material_file(
        file,
        Path::new(&options.output),
        &options.prefix,
        options.force,
    )?;
    if options.print_json {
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
    Ok(cooked.parent_files)
}

fn cook_vmd(options: &Options, file: &Path) -> std::result::Result<(), String> {
    if options.model.is_empty() {
        return Err("Error: --model <GLTF> is required for .vmd input".to_owned());
    }
    let vmd_options = VmdCookOptions {
        key: options.prefix.clone(),
        model_prefix: options.model_prefix.clone(),
        force: options.force,
        ..VmdCookOptions::default()
    };
    let motion = vmd::cook_vmd_file(
        file,
        Path::new(&options.model),
        Path::new(&options.output),
        &vmd_options,
    )
    .map_err(|error| cook_failure(file, &error))?;
    let stats = motion.stats;
    if options.print_json {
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
            "ok": true,
            "sea_shore_key": cooked.key,
            "cooked_path": cooked.file.cooked_path,
            "manifest_path": cooked.file.manifest_path,
            "cell_count_x": header.cell_count_x,
            "cell_count_z": header.cell_count_z,
            "level_count": header.level_count,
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
    prefix: String,
}

fn find_model_sources(directory: &Path, prefix: &str) -> Result<Vec<ModelSource>> {
    fn add_files(folder: &Path, found: &mut Vec<PathBuf>) -> std::io::Result<()> {
        for entry in std::fs::read_dir(folder)? {
            let entry = entry?;
            let path = entry.path();
            if entry.file_type()?.is_dir() {
                add_files(&path, found)?;
            } else if path.is_file()
                && MODEL_EXTENSIONS.contains(&files::lower_extension(&path).as_str())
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
            generate_lods: options.generate_lods,
            generate_mipmaps: options.generate_mipmaps,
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
                "model": humanoid.model,
                "mapped_bones": humanoid.mapped_bones,
                "missing_required_bones": humanoid.missing_required_bones,
            });
        }
    }
    if options.print_json {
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

fn cook_failure(file: &Path, error: &plana_core::error::Error) -> String {
    format!("Error cooking '{}': {error}", path_text(file))
}

fn cook_file(options: &Options, file: &Path) -> std::result::Result<Vec<String>, String> {
    let extension = files::lower_extension(file);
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
                json_object! { "found": found, "missing": textures.missing }.to_canonical_text()
            );
            return Ok(Vec::new());
        }
        _ if material::is_material_file_name(&name) => cook_material(options, file),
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

fn package(options: &Options) -> Result<()> {
    let packaged = packager::package_game(&GamePackageRequest {
        bin_directory: Path::new(&options.input),
        game_name: &options.package_game,
        game_source_directory: Path::new(&options.game_source),
        output_directory: Path::new(&options.output),
    })?;
    log::info!(
        "Packaged '{}' into {} ({} files in {})",
        options.package_game,
        options.output,
        packaged.packed_file_count,
        path_text(&packaged.pak_path)
    );
    Ok(())
}

fn check_names(options: &Options) -> Result<()> {
    let content = Path::new(&options.input);
    if options.checked_game.is_empty() {
        return used_assets::check_engine_code(content, Path::new(&options.checked_engine));
    }
    let game = Path::new(&options.checked_game);
    used_assets::check_engine_names(&GameFolders {
        engine_content: content.to_owned(),
        game_content: game.join("content"),
        game_source: game.to_owned(),
    })
}

fn run_options(options: &Options) -> std::result::Result<(), String> {
    let input = Path::new(&options.input);
    if !input.exists() {
        return Err(format!("Error: Input path not found: {}", path_text(input)));
    }
    if !options.checked_game.is_empty() || !options.checked_engine.is_empty() {
        return check_names(options).map_err(|error| format!("Error: {error}"));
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
    if !options.package_game.is_empty() {
        return package(options)
            .map_err(|error| format!("Error packaging '{}': {error}", options.package_game));
    }
    let read_files = if input.is_dir() {
        let sources = find_model_sources(input, &options.prefix)
            .map_err(|error| format!("Error: {error}"))?;
        cook_models(options, &sources)?
    } else {
        cook_file(options, input)?
    };
    if !options.stamp.is_empty() {
        files::write_cook_stamp(Path::new(&options.stamp), &read_files)
            .map_err(|error| format!("Error: {error}"))?;
    }
    Ok(())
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
