use std::borrow::Cow;
use std::fmt;
use std::marker::PhantomData;
use std::ops::Deref;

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

/// The path of a content file, `engine://...` or `game://...`. A field that may name none is an `Option`, which files
/// write as an empty text. In a field that needs one an empty path is one that nobody filled in yet: loading it fails.
pub struct AssetPath<K> {
    path: Cow<'static, str>,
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
    UiImage UiImagePath "a UI image",
    Material MaterialPath "a material",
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

/// An image that is drawn when it is shown, at the size it is shown at. Only the UI does so.
pub const VECTOR_IMAGE_SUFFIX: &str = ".svg";

pub enum Texture {}
impl PathKind for Texture {
    const DESCRIPTION: &'static str = "a texture";
    fn check(path: &str) -> std::result::Result<(), &'static str> {
        if path.ends_with(VECTOR_IMAGE_SUFFIX) {
            return Err("only the UI draws .svg images; give a .png here");
        }
        Ok(())
    }
}
pub type TexturePath = AssetPath<Texture>;

pub const PREFAB_SUFFIX: &str = ".prefab.json";
pub const SCENE_SUFFIX: &str = ".scene.json";
pub const PARTICLE_EFFECT_SUFFIX: &str = ".particle.json";

pub enum Prefab {}
impl PathKind for Prefab {
    const DESCRIPTION: &'static str = "a prefab";
    const SUFFIX: &'static str = PREFAB_SUFFIX;
    fn check(path: &str) -> std::result::Result<(), &'static str> {
        const FOLDERS: [&str; 4] = [
            "engine://prefabs/",
            "game://prefabs/",
            "engine://local/prefabs/",
            "engine://editor/prefabs/",
        ];
        match FOLDERS.iter().find_map(|folder| path.strip_prefix(folder)) {
            Some(file) if file.len() > PREFAB_SUFFIX.len() => Ok(()),
            _ => Err(
                "prefabs live in engine://prefabs/, game://prefabs/ or engine://local/prefabs/ \
                 (the Editor's own in engine://editor/prefabs/)",
            ),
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

/// How code writes the path: straight into its path type, which is known where the path's ending tells the kind.
pub fn write_in_code(path: &str) -> String {
    let endings = [
        (SoundCue::SUFFIX, "SoundCuePath"),
        (AnimationGraph::SUFFIX, "AnimationGraphPath"),
        (Behavior::SUFFIX, "BehaviorPath"),
        (Sequence::SUFFIX, "SequencePath"),
        (Prefab::SUFFIX, "PrefabPath"),
        (UiScreen::SUFFIX, "UiScreenPath"),
        (SCENE_SUFFIX, "ScenePath"),
    ];
    let known = endings.iter().find(|(ending, _)| path.ends_with(ending));
    known.map_or_else(
        || format!("it straight into its path type, for a mesh MeshPath::new(\"{path}\")"),
        |(_, path_type)| format!("{path_type}::new(\"{path}\")"),
    )
}

/// Whether the text can be a path of kind `K`; the file itself is not looked for.
pub fn check_form<K: PathKind>(path: &str) -> Result<()> {
    let refuse = |reason: &str| bail!("'{path}' is not {} path: {reason}", K::DESCRIPTION);
    if path.contains('\\') {
        return refuse("use forward slashes");
    }
    if !["engine://", "game://"]
        .iter()
        .any(|root| path.strip_prefix(root).is_some_and(|rest| !rest.is_empty()))
    {
        return refuse(
            "it does not name its content root; write it as 'engine://...' or 'game://...'",
        );
    }
    if !path.ends_with(K::SUFFIX) {
        return refuse(&format!("its file name must end in {}", K::SUFFIX));
    }
    K::check(path).or_else(refuse)
}

impl<K: PathKind> AssetPath<K> {
    /// A path written in code. Packages hold the assets that code names this way.
    pub const fn new(path: &'static str) -> Self {
        Self {
            path: Cow::Borrowed(path),
            kind: PhantomData,
        }
    }
    /// A path that comes from a file or a tool.
    pub fn from_text(path: impl Into<String>) -> Self {
        Self {
            path: Cow::Owned(path.into()),
            kind: PhantomData,
        }
    }
    /// A path that game code puts together, relative to the game's content folder: `in_game("ui/cards/ace")`. Packages
    /// hold all of the game's own content.
    pub fn in_game(path: &str) -> Self {
        Self::from_text(format!("game://{path}"))
    }
    pub fn as_str(&self) -> &str {
        &self.path
    }
}

impl<K: PathKind> FieldValue for AssetPath<K> {
    const KIND: FieldKind = FieldKind::String;
    const NONE_TEXT: Option<&str> = Some("");
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.as_str())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        let Some(text) = value.as_str() else {
            bail!("expected {} path string", K::DESCRIPTION)
        };
        if !text.is_empty() {
            check_form::<K>(text)?;
        }
        Ok(Self::from_text(text))
    }
}

impl<K> Deref for AssetPath<K> {
    type Target = str;
    fn deref(&self) -> &str {
        &self.path
    }
}

// Derived ones would ask the same of `K`.
impl<K> Clone for AssetPath<K> {
    fn clone(&self) -> Self {
        Self {
            path: self.path.clone(),
            kind: PhantomData,
        }
    }
}
impl<K> Default for AssetPath<K> {
    fn default() -> Self {
        Self {
            path: Cow::Borrowed(""),
            kind: PhantomData,
        }
    }
}
impl<K> PartialEq for AssetPath<K> {
    fn eq(&self, other: &Self) -> bool {
        self.path == other.path
    }
}
impl<K> Eq for AssetPath<K> {}
impl<K> fmt::Display for AssetPath<K> {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        f.write_str(&self.path)
    }
}
impl<K> fmt::Debug for AssetPath<K> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}", self.path)
    }
}
