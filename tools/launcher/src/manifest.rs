//! `manifest.json` of a release, written by `scripts/release/build_release.py`. `installed.json` keeps the same format
//! for what is on disk.

use std::fmt;
use std::str::FromStr;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::{JsonObjectReader, read_object_allowing_unknown};

const SCHEMA_VERSION: i32 = 1;

/// Numbers with dots, such as 0.1.12.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Version(Vec<u32>);

impl FromStr for Version {
    type Err = Error;

    fn from_str(text: &str) -> Result<Self> {
        let number = |part: &str| {
            let is_number = part.bytes().all(|byte| byte.is_ascii_digit());
            part.parse().ok().filter(|_| is_number)
        };
        match text.split('.').map(number).collect() {
            Some(numbers) => Ok(Self(numbers)),
            None => bail!("'{text}' is not numbers with dots"),
        }
    }
}

impl fmt::Display for Version {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let numbers: Vec<_> = self.0.iter().map(u32::to_string).collect();
        f.write_str(&numbers.join("."))
    }
}

/// A file uploaded to a release. What did not change keeps the tag of the older release that holds it, so an update
/// downloads only what changed.
#[derive(Clone, Debug, PartialEq)]
pub struct ReleaseAsset {
    pub release_tag: String,
    pub file_name: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ReleaseFile {
    /// Below the engine folder, with '/'.
    pub path: String,
    pub size: u64,
    pub sha256: String,
    /// Which of the pack's `earlier_archives` has it. `None` for `archive`.
    pub earlier_archive: Option<u32>,
}

/// A part of the engine that changes together (`scripts/release/build_release.py` decides the split).
#[derive(Clone, Debug, PartialEq)]
pub struct ReleasePack {
    pub name: String,
    /// What changed last; the whole pack where there are no earlier ones.
    pub archive: ReleaseAsset,
    /// Of older releases. They still have the files that did not change since, and outdated ones.
    pub earlier_archives: Vec<ReleaseAsset>,
    pub files: Vec<ReleaseFile>,
}

impl ReleasePack {
    pub fn unpacked_size(&self) -> u64 {
        self.files.iter().map(|file| file.size).sum()
    }

    pub fn archive_of(&self, file: &ReleaseFile) -> &ReleaseAsset {
        file.earlier_archive.map_or(&self.archive, |index| {
            &self.earlier_archives[index as usize]
        })
    }
}

/// Something the launcher can start: the Editor or a sample game.
#[derive(Clone, Debug, PartialEq)]
pub struct ReleaseProduct {
    pub name: String,
    pub display_name: String,
    pub description: String,
    pub executable: String,
    /// Which game the executable opens. `None` for the Editor alone, and in releases whose games had an executable each.
    pub game: Option<String>,
    pub default_scene: String,
    /// False for the Editor itself, which cannot be played.
    pub is_game: bool,
    /// The packs that only the products naming them need: the user chooses these products one by one. Everybody gets
    /// the packs that no product names.
    pub packs: Vec<String>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ReleaseManifest {
    /// `None` in `installed.json` while the first install is unfinished.
    pub version: Option<Version>,
    pub release_date: String,
    pub title: String,
    pub notes: Vec<String>,
    /// The program that installs and updates everything else, itself too.
    pub launcher: ReleaseAsset,
    pub products: Vec<ReleaseProduct>,
    pub packs: Vec<ReleasePack>,
}

impl ReleaseManifest {
    pub fn parse(text: &[u8]) -> Result<Self> {
        let root = Json::parse(text).context("the release manifest is not JSON")?;
        // An older launcher must be able to read a newer manifest: that is how it finds its own update.
        read_object_allowing_unknown(&root, "manifest", |manifest| {
            let schema: i32 = manifest.required("schema_version")?;
            if schema != SCHEMA_VERSION {
                return Err(Error::new(
                    ErrorCode::Unsupported,
                    format!(
                        "the release manifest has schema_version {schema}, this launcher reads {SCHEMA_VERSION}"
                    ),
                ));
            }
            let version: String = manifest.required("version")?;
            let version = (!version.is_empty()).then(|| version.parse()).transpose();
            Ok(Self {
                version: version.map_err(|error| manifest.error("version", error))?,
                release_date: manifest.required("release_date")?,
                title: manifest.get_or_default("title")?,
                notes: manifest.get_or_default("notes")?,
                launcher: read_required_asset(manifest, "launcher")?,
                products: manifest.array("products", read_product)?,
                packs: manifest.array("packs", read_pack)?,
            })
        })
    }

    pub fn to_text(&self) -> String {
        let products: Vec<_> = self.products.iter().map(write_product).collect();
        let packs: Vec<_> = self.packs.iter().map(write_pack).collect();
        let version = self.version.as_ref();
        json_object! {
            "schema_version": SCHEMA_VERSION,
            "version": version.map(ToString::to_string).unwrap_or_default(),
            "release_date": &self.release_date,
            "title": &self.title,
            "notes": self.notes.clone(),
            "launcher": write_asset(&self.launcher),
            "products": products,
            "packs": packs,
        }
        .to_canonical_text()
    }

    pub fn find_pack(&self, name: &str) -> Option<&ReleasePack> {
        self.packs.iter().find(|pack| pack.name == name)
    }

    pub fn find_product(&self, name: &str) -> Option<&ReleaseProduct> {
        self.products.iter().find(|product| product.name == name)
    }
}

/// The launcher writes and deletes files by these names, so a manifest may not name anything outside the folder they
/// are joined to.
fn read_inside_path(reader: &JsonObjectReader, key: &str) -> Result<String> {
    let path: String = reader.required(key)?;
    let is_inside =
        !path.contains([':', '\\']) && path.split('/').all(|part| !matches!(part, "" | "." | ".."));
    if !is_inside {
        return Err(reader.error(key, format!("'{path}' is not a path inside its folder")));
    }
    Ok(path)
}

/// The launcher names a download by its hash before it can compare the two.
fn read_sha256(reader: &JsonObjectReader) -> Result<String> {
    let hash: String = reader.required("sha256")?;
    let is_hex = |byte: u8| matches!(byte, b'0'..=b'9' | b'a'..=b'f');
    if hash.len() != 64 || !hash.bytes().all(is_hex) {
        return Err(reader.error("sha256", format!("'{hash}' is not a SHA-256 hash")));
    }
    Ok(hash)
}

fn read_required_asset(reader: &JsonObjectReader, key: &str) -> Result<ReleaseAsset> {
    let asset = reader.object(key, read_asset)?;
    asset.ok_or_else(|| reader.error(key, "is required"))
}

fn read_asset(asset: &JsonObjectReader) -> Result<ReleaseAsset> {
    Ok(ReleaseAsset {
        release_tag: read_inside_path(asset, "release_tag")?,
        file_name: read_inside_path(asset, "file_name")?,
        size: asset.required("size")?,
        sha256: read_sha256(asset)?,
    })
}

fn read_product(product: &JsonObjectReader) -> Result<ReleaseProduct> {
    Ok(ReleaseProduct {
        name: product.required("name")?,
        display_name: product.required("display_name")?,
        description: product.get_or_default("description")?,
        executable: read_inside_path(product, "executable")?,
        game: product.get("game")?,
        default_scene: product.required("default_scene")?,
        is_game: product.required("is_game")?,
        packs: product.get_or_default("packs")?,
    })
}

fn read_pack(pack: &JsonObjectReader) -> Result<ReleasePack> {
    let earlier_archives = pack.array("earlier_archives", read_asset)?;
    Ok(ReleasePack {
        name: pack.required("name")?,
        archive: read_required_asset(pack, "archive")?,
        files: pack.array("files", |file| {
            let earlier_archive: Option<u32> = file.get("earlier_archive")?;
            if earlier_archive.is_some_and(|index| index as usize >= earlier_archives.len()) {
                return Err(file.error("earlier_archive", "the pack has fewer archives"));
            }
            Ok(ReleaseFile {
                path: read_inside_path(file, "path")?,
                size: file.required("size")?,
                sha256: read_sha256(file)?,
                earlier_archive,
            })
        })?,
        earlier_archives,
    })
}

fn write_asset(asset: &ReleaseAsset) -> Json {
    json_object! {
        "release_tag": &asset.release_tag,
        "file_name": &asset.file_name,
        "size": asset.size,
        "sha256": &asset.sha256,
    }
}

fn write_product(product: &ReleaseProduct) -> Json {
    let mut written = json_object! {
        "name": &product.name,
        "display_name": &product.display_name,
        "description": &product.description,
        "executable": &product.executable,
        "default_scene": &product.default_scene,
        "is_game": product.is_game,
        "packs": product.packs.clone(),
    };
    if let Some(game) = &product.game {
        written.set("game", game);
    }
    written
}

fn write_pack(pack: &ReleasePack) -> Json {
    let write_file = |file: &ReleaseFile| {
        let mut written =
            json_object! { "path": &file.path, "size": file.size, "sha256": &file.sha256 };
        if let Some(index) = file.earlier_archive {
            written.set("earlier_archive", index);
        }
        written
    };
    json_object! {
        "name": &pack.name,
        "archive": write_asset(&pack.archive),
        "earlier_archives": pack.earlier_archives.iter().map(write_asset).collect::<Vec<_>>(),
        "files": pack.files.iter().map(write_file).collect::<Vec<_>>(),
    }
}
