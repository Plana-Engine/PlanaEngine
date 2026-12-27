//! Which content files each level of a game has for itself.

use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use crate::asset_follower::{AssetFollower, ContentFolder, find_asset_names};
use crate::files::{self, cooked_path_of};
use crate::pak::{PakFileList, PakSource, list_pak_files};
use plana_core::error::Result;

const GAME_ROOT: &str = "game://";
const SCENE_FOLDER: &str = "game://scenes/";
const SCENE_SUFFIX: &str = ".scene.json";
const COOKED_FOLDER: &str = "game://cooked/";
const EVERYBODY: &str = ""; // the owner of what no single level has for itself

/// Level name -> the content files ("ui/title.png") that only this level uses.
pub type LevelFiles = BTreeMap<String, Vec<String>>;
type Owners = BTreeSet<String>;
type NamesOfOwners = BTreeMap<String, BTreeSet<String>>;
type OwnersOfNames = BTreeMap<String, Owners>;

/// Follows names, also those that are only the start of one that the game puts together at run time.
fn follow_names(
    content: &ContentFolder,
    files: &PakFileList,
    start: &BTreeSet<String>,
) -> Result<BTreeSet<String>> {
    let mut follower = AssetFollower::new(content);
    let mut expanded = BTreeSet::new();
    let mut unfollowed = start.clone();
    while !unfollowed.is_empty() {
        for name in &unfollowed {
            follower.add(name.clone());
            if name == GAME_ROOT || content.assets().contains(name) || files.contains_key(name) {
                continue;
            }
            follower.add_assets_under(name);
            for (file, _) in files
                .range(name.clone()..)
                .take_while(|(file, _)| file.starts_with(name))
            {
                follower.add(file.clone());
            }
        }
        expanded.append(&mut unfollowed);
        follower.follow()?;
        unfollowed = follower.names().difference(&expanded).cloned().collect();
    }
    Ok(follower.into_parts().0)
}

/// Adds the names in C++ to the level whose folder it is in, or else to everybody.
fn add_names_in_code(names: &mut NamesOfOwners, game_folder: &Path) -> Result<()> {
    let game = files::file_name_text(game_folder);
    let source = PakSource {
        alias: "source",
        directory: game_folder.to_owned(),
        skip_folders: &["content", "tests"],
        ..PakSource::default()
    };
    for (logical_path, file) in list_pak_files(&source)? {
        if !logical_path.ends_with(".cpp") && !logical_path.ends_with(".h") {
            continue;
        }
        let text = files::read_file(&file)?;
        let level = names.keys().find(|level| {
            *level != EVERYBODY && logical_path.contains(&format!("/{level}_{game}/"))
        });
        let owner = level.cloned().unwrap_or_default();
        let found = find_asset_names(&text, GAME_ROOT)
            .into_iter()
            .map(|found| found.name);
        names.entry(owner).or_default().extend(found);
    }
    Ok(())
}

/// Who uses the name or anything in it, or else in the nearest folder around it that somebody uses.
fn find_owners(users: &OwnersOfNames, name: &str) -> Owners {
    let mut name = name;
    while name.len() > GAME_ROOT.len() {
        let inside = users
            .range(name.to_owned()..)
            .take_while(|(user, _)| user.starts_with(name));
        let found: Owners = inside
            .filter(|(user, _)| user.len() == name.len() || user.as_bytes()[name.len()] == b'/')
            .flat_map(|(_, owners)| owners.iter().cloned())
            .collect();
        if !found.is_empty() {
            return found;
        }
        name = &name[..name.rfind('/').unwrap_or(0)];
    }
    Owners::from([EVERYBODY.to_owned()])
}

/// The folder is games/<game> of the checkout, with its content cooked. A level uses what its scene and its C++ (the
/// folders `<level>_<game>`) name, and what that names in turn. A file is left out when two levels or other C++ use it,
/// or when nothing shows whose it is. Sources and licenses, which nothing names, go with the files beside them.
pub fn find_level_files(game_folder: &Path) -> Result<LevelFiles> {
    let content = ContentFolder::open(GAME_ROOT, &game_folder.join("content"))?;
    let source = PakSource {
        alias: "game",
        directory: content.folder.clone(),
        skip_folders: &["local"],
        ..PakSource::default()
    };
    let files = list_pak_files(&source)?;

    let mut named = NamesOfOwners::from([(EVERYBODY.to_owned(), BTreeSet::new())]);
    for name in files.keys() {
        // A scene in a folder of its own is a variant that a level opens, such as its night.
        let level = name
            .strip_prefix(SCENE_FOLDER)
            .and_then(|rest| rest.strip_suffix(SCENE_SUFFIX));
        if let Some(level) = level.filter(|level| !level.contains('/')) {
            named.insert(level.to_owned(), BTreeSet::from([name.clone()]));
        }
    }
    add_names_in_code(&mut named, game_folder)?;

    let mut users = OwnersOfNames::new();
    let mut levels = LevelFiles::new();
    let mut everybody = named.remove(EVERYBODY).unwrap_or_default();
    for (level, names) in &named {
        levels.insert(level.clone(), Vec::new());
        for name in follow_names(&content, &files, names)? {
            users.entry(name).or_default().insert(level.clone());
        }
    }
    // The engine reads some JSON files, such as styles, without anyone naming them.
    let unnamed = files.keys().filter(|name| {
        name.ends_with(".json")
            && !name.starts_with(COOKED_FOLDER)
            && !users.contains_key(name.as_str())
    });
    everybody.extend(unnamed.cloned());
    for name in follow_names(&content, &files, &everybody)? {
        users.entry(name).or_default().insert(EVERYBODY.to_owned());
    }

    let mut cooked_file_users = OwnersOfNames::new();
    for (key, asset) in content.assets().members() {
        let file = format!("{GAME_ROOT}{}", cooked_path_of(asset));
        cooked_file_users
            .entry(file)
            .or_default()
            .append(&mut find_owners(&users, key));
    }
    for name in files.keys() {
        let owners = cooked_file_users
            .get(name)
            .cloned()
            .unwrap_or_else(|| find_owners(&users, name));
        let mut owners = owners.iter();
        if let (Some(owner), None) = (owners.next(), owners.next())
            && owner != EVERYBODY
        {
            levels
                .entry(owner.clone())
                .or_default()
                .push(name[GAME_ROOT.len()..].to_owned());
        }
    }
    Ok(levels)
}
