//! Which content files each level of a game has for itself.

use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use crate::asset_follower::{AssetFollower, ContentFolder};
use crate::files::{self, cooked_path_of};
use plana_asset::named_assets::{find_asset_names, is_code};
use plana_core::error::Result;
use plana_platform::disk::read_file;
use plana_platform::pak::PakFileList;

const GAME_ROOT: &str = "game://";
const SCENE_FOLDER: &str = "game://scenes/";
const SCENE_SUFFIX: &str = ".scene.json";
const COOKED_FOLDER: &str = "game://cooked/";
const PLAYTEST_FOLDER: &str = "game://playtests/";

/// Level name -> the content files ("ui/title.png") that only this level uses.
pub type LevelFiles = BTreeMap<String, Vec<String>>;
/// A level, or `None` for what no single level has for itself.
type Owner = Option<String>;
type Owners = BTreeSet<Owner>;
type NamesOfOwners = BTreeMap<Owner, BTreeSet<String>>;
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

/// Adds the names in code to the level whose module it is in.
fn add_names_in_code(names: &mut NamesOfOwners, game_folder: &Path) -> Result<()> {
    let game = files::file_name_text(game_folder);
    let source = files::files_under("source", game_folder, &["content", "tests"]);
    for (logical_path, file) in source.list_files()? {
        if !is_code(&logical_path) {
            continue;
        }
        let text = read_file(&file)?;
        let level = names.keys().flatten().find(|level| {
            let module = format!("/{level}_{game}");
            let is_in = |end| logical_path.contains(&format!("{module}{end}"));
            is_in("/") || is_in(".rs")
        });
        let owner = level.cloned();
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
    Owners::from([None])
}

/// The folder is samples/<game> of the checkout, with its content cooked. A level uses what its scene and its code (the
/// modules `<level>_<game>`) name, and what that names in turn. A file is left out when two levels or other code use it,
/// or when nothing shows whose it is. Sources and licenses, which nothing names, go with the files beside them.
pub fn find_level_files(game_folder: &Path) -> Result<LevelFiles> {
    let content = {
        let content = game_folder.join("content");
        ContentFolder::open(GAME_ROOT, &content, &content.join("cooked"))?
    };
    let files = files::files_under("game", &content.folder, &["local"]).list_files()?;

    let mut named = NamesOfOwners::new();
    for name in files.keys() {
        // A scene in a folder of its own is a variant that a level opens, such as its night.
        let level = name
            .strip_prefix(SCENE_FOLDER)
            .and_then(|rest| rest.strip_suffix(SCENE_SUFFIX));
        if let Some(level) = level.filter(|level| !level.contains('/')) {
            named.insert(Some(level.to_owned()), BTreeSet::from([name.clone()]));
        }
    }
    add_names_in_code(&mut named, game_folder)?;

    let mut users = OwnersOfNames::new();
    let mut levels = LevelFiles::new();
    let mut shared = named.remove(&None).unwrap_or_default();
    for (level, names) in &named {
        levels.extend(level.clone().map(|level| (level, Vec::new())));
        for name in follow_names(&content, &files, names)? {
            users.entry(name).or_default().insert(level.clone());
        }
    }
    // The engine reads some JSON files, such as styles, without anyone naming them. Playtests only name what they try.
    let unnamed = files.keys().filter(|name| {
        name.ends_with(".json")
            && !name.starts_with(COOKED_FOLDER)
            && !name.starts_with(PLAYTEST_FOLDER)
            && !users.contains_key(name.as_str())
    });
    shared.extend(unnamed.cloned());
    for name in follow_names(&content, &files, &shared)? {
        users.entry(name).or_default().insert(None);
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
        if let (Some(Some(level)), None) = (owners.next(), owners.next()) {
            levels
                .entry(level.clone())
                .or_default()
                .push(name[GAME_ROOT.len()..].to_owned());
        }
    }
    Ok(levels)
}
