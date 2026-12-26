use std::fmt;
use std::marker::PhantomData;

use crate::bail;
use crate::error::Result;
use crate::json::Json;
use crate::reflect::{FieldFilter, FieldKind, FieldValue};

/// What a path must name.
pub trait PathKind: 'static {
    const DESCRIPTION: &'static str;
    /// Empty for a kind whose files can have any extension.
    const SUFFIX: &'static str = "";
    fn check(_path: &str) -> std::result::Result<(), &'static str> {
        Ok(())
    }
}

/// The path of a content file, `engine://...` or `game://...`; empty when none is set.
pub struct AssetPath<K> {
    path: String,
    kind: PhantomData<K>,
}

macro_rules! path_kinds {
    ($($kind:ident $path:ident $description:literal $($suffix:literal)?),* $(,)?) => { $(
        pub enum $kind {}
        impl PathKind for $kind {
            const DESCRIPTION: &'static str = $description;
            $(const SUFFIX: &'static str = $suffix;)?
        }
        pub type $path = AssetPath<$kind>;
    )* };
}
path_kinds! {
    Mesh MeshPath "a mesh",
    Material MaterialPath "a material",
    Texture TexturePath "a texture",
    LightProfile LightProfilePath "a light profile",
    ColorLut ColorLutPath "a color lookup table",
    AnimationClip AnimationClipPath "an animation clip",
    Sound SoundPath "a sound",
    SoundCue SoundCuePath "a sound cue" ".soundcue.json",
    Skeleton SkeletonPath "a skeleton",
    Avatar AvatarPath "an avatar",
    ParticleEffect ParticleEffectPath "a particle effect",
    AnimationGraph AnimationGraphPath "an animation graph" ".animgraph.json",
    Scene ScenePath "a scene",
    Behavior BehaviorPath "a behavior" ".behavior.json",
    Sequence SequencePath "a sequence" ".sequence.json",
    WaterFlow WaterFlowPath "a water flow",
    SeaShore SeaShorePath "a sea shore",
}

pub const PREFAB_SUFFIX: &str = ".prefab.json";

pub enum Prefab {}
impl PathKind for Prefab {
    const DESCRIPTION: &'static str = "a prefab";
    const SUFFIX: &'static str = PREFAB_SUFFIX;
    fn check(path: &str) -> std::result::Result<(), &'static str> {
        const FOLDERS: [&str; 4] =
            ["engine://prefabs/", "game://prefabs/", "engine://local/prefabs/", "engine://editor/prefabs/"];
        match FOLDERS.iter().find_map(|folder| path.strip_prefix(folder)) {
            Some(file) if file.len() > PREFAB_SUFFIX.len() => Ok(()),
            _ => Err("prefabs live in engine://prefabs/, game://prefabs/ or engine://local/prefabs/ \
                 (the Editor's own in engine://editor/prefabs/)"),
        }
    }
}
pub type PrefabPath = AssetPath<Prefab>;

pub enum UiScreen {}
impl PathKind for UiScreen {
    const DESCRIPTION: &'static str = "a UI screen";
    const SUFFIX: &'static str = ".ui.json";
    fn check(path: &str) -> std::result::Result<(), &'static str> {
        if path.starts_with("engine://editor/ui/") || path.starts_with("game://editor/ui/") {
            return Err("engine://editor/ui/... holds Editor UI screens, not runtime ones");
        }
        Ok(())
    }
}
pub type UiScreenPath = AssetPath<UiScreen>;

/// Whether the text can be a path of kind `K`; the file itself is not looked for.
pub fn check_form<K: PathKind>(path: &str) -> Result<()> {
    let refuse = |reason: &str| bail!("'{path}' is not {} path: {reason}", K::DESCRIPTION);
    if path.contains('\\') {
        return refuse("use forward slashes");
    }
    if !["engine://", "game://"].iter().any(|root| path.strip_prefix(root).is_some_and(|rest| !rest.is_empty())) {
        return refuse(
            "it does not name its content root; write it as 'engine://...' or 'game://...' \
             (python scripts/content/migrate_scenes.py converts old scenes)",
        );
    }
    if !path.ends_with(K::SUFFIX) {
        return refuse(&format!("its file name must end in {}", K::SUFFIX));
    }
    K::check(path).or_else(refuse)
}

impl<K: PathKind> AssetPath<K> {
    pub fn new(path: impl Into<String>) -> Self {
        Self { path: path.into(), kind: PhantomData }
    }
    pub fn as_str(&self) -> &str {
        &self.path
    }
    pub fn is_set(&self) -> bool {
        !self.path.is_empty()
    }
}

impl<K: PathKind> FieldValue for AssetPath<K> {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(&self.path)
    }
    fn from_json(value: &Json) -> Result<Self> {
        let Some(text) = value.as_str() else { bail!("expected {} path string", K::DESCRIPTION) };
        if !text.is_empty() {
            check_form::<K>(text)?;
        }
        Ok(Self::new(text))
    }
}

// Derived ones would ask the same of `K`.
impl<K> Clone for AssetPath<K> {
    fn clone(&self) -> Self {
        Self { path: self.path.clone(), kind: PhantomData }
    }
}
impl<K> Default for AssetPath<K> {
    fn default() -> Self {
        Self { path: String::new(), kind: PhantomData }
    }
}
impl<K> PartialEq for AssetPath<K> {
    fn eq(&self, other: &Self) -> bool {
        self.path == other.path
    }
}
impl<K> Eq for AssetPath<K> {}
impl<K> fmt::Debug for AssetPath<K> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}", self.path)
    }
}
