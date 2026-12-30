//! Builds Slang modules to SPIR-V with the `slangc` program and keeps the results on disk by the contents of every
//! file that went into them.

use std::num::NonZero;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Mutex, PoisonError};
use std::time::{Duration, SystemTime};

use plana_core::bytes::to_hex;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_platform::process;
use sha2::{Digest, Sha256};

use crate::reflection::ModuleReflection;
use crate::renderdoc;

/// A Slang file of the shader folder, or one that surface code of a game was written into.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct ShaderName {
    pub file: PathBuf,
    /// Defined while it is built.
    pub define: Option<&'static str>,
}

impl ShaderName {
    fn title(&self) -> String {
        let stem = self.file.file_stem().unwrap_or_default().to_string_lossy();
        match self.define {
            Some(define) => format!("{stem}-{define}"),
            None => stem.into_owned(),
        }
    }
}

impl From<&str> for ShaderName {
    /// A module of the engine by its name, without the ending.
    fn from(name: &str) -> Self {
        Self {
            file: PathBuf::from(format!("{name}.slang")),
            define: None,
        }
    }
}

pub struct BuiltShader {
    pub title: String,
    pub spirv: Vec<u32>,
    pub reflection: ModuleReflection,
}

pub struct ShaderCompiler {
    pub program: PathBuf,
    pub shader_folder: PathBuf,
    pub cache_folder: PathBuf,
}

/// Reads a file of a folder by its name.
pub type ReadShaderFile = Box<dyn Fn(&str) -> Result<Vec<u8>> + Send + Sync>;

/// Where the shaders come from.
pub enum ShaderSource {
    /// Slang files, which are built when they are needed.
    Compiler(ShaderCompiler),
    /// What `ShaderCompiler::cook` wrote, for a game that is played without a compiler.
    Cooked(ReadShaderFile),
}

impl From<ShaderCompiler> for ShaderSource {
    fn from(compiler: ShaderCompiler) -> Self {
        Self::Compiler(compiler)
    }
}

impl ShaderSource {
    pub fn build(&self, shader: &ShaderName) -> Result<BuiltShader> {
        match self {
            Self::Compiler(compiler) => compiler.build(shader),
            Self::Cooked(read) => {
                let title = shader.title();
                let code = read(&format!("{title}.spv"));
                code.and_then(|code| {
                    BuiltShader::read(&title, &code, &read(&format!("{title}.json"))?)
                })
                .context(format_args!("Cooked shader {title}"))
            }
        }
    }

    /// Makes a shader of code that is not in the shader folder. The title tells it from others.
    pub fn add_code(&self, title: &str, code: &str) -> Result<ShaderName> {
        match self {
            Self::Compiler(compiler) => compiler.write_code(title, code),
            Self::Cooked(_) => Ok(ShaderName {
                file: name_of_code(title).into(),
                define: None,
            }),
        }
    }

    /// Leaves what does not build to `build`, which tells why.
    pub fn build_all(&self, is_cancelled: &AtomicBool) {
        if let Self::Compiler(compiler) = self {
            let shaders = compiler.list_shaders().unwrap_or_default();
            for_each_side_by_side(&shaders, |shader| {
                if !is_cancelled.load(Ordering::Relaxed) {
                    let _ = compiler.build(shader);
                }
            });
        }
    }
}

/// The threads mostly wait for the compiler, so they are not those that the frames calculate with.
fn for_each_side_by_side<T: Sync>(items: &[T], work: impl Fn(&T) + Sync) {
    let next = AtomicUsize::new(0);
    let threads = std::thread::available_parallelism().map_or(4, NonZero::get);
    std::thread::scope(|scope| {
        for _ in 0..threads.min(items.len()) {
            scope.spawn(|| {
                while let Some(item) = items.get(next.fetch_add(1, Ordering::Relaxed)) {
                    work(item);
                }
            });
        }
    });
}

fn name_of_code(title: &str) -> String {
    let hash = to_hex(&Sha256::digest(title)[..6]);
    let stem = Path::new(title).file_stem().unwrap_or_default();
    format!("{}-{hash}.slang", stem.to_string_lossy())
}

/// Next to the engine's program, in the folder that `PLANA_SLANG_DIR` names, or on the search path.
pub fn find_shader_compiler() -> Option<PathBuf> {
    let name = format!("slangc{}", std::env::consts::EXE_SUFFIX);
    let folders = [
        std::env::var_os("PLANA_SLANG_DIR").map(PathBuf::from),
        Some(process::executable_folder().join("slang")),
    ];
    folders
        .into_iter()
        .flatten()
        .map(|folder| folder.join("bin").join(&name))
        .find(|program| program.is_file())
        .or_else(|| process::find_executable_on_path("slangc"))
}

const OPTIONS: &[&str] = &[
    "-target",
    "spirv",
    "-profile",
    "spirv_1_5",
    "-fvk-use-entrypoint-name",
    "-matrix-layout-column-major",
    // Reading a member of a struct that only some callers fill, and a texture index that varies within a draw.
    "-warnings-disable",
    "41012,39001",
];

/// While a game is made. Leaves it to the graphics driver, as `spirv-opt` takes half of the time of a build.
const FAST_BUILD: &[&str] = &["-O0"];
/// The same with the source inside, which makes shaders ten times as large.
const WITH_SOURCE: &[&str] = &["-O0", "-g2"];
/// For players. Drivers do not catch up everywhere: transparent water draws 16% faster.
const FAST_CODE: &[&str] = &["-O1"];

impl ShaderCompiler {
    /// Those of the shader folder that something is drawn with.
    pub fn list_shaders(&self) -> Result<Vec<ShaderName>> {
        let failed = |error: std::io::Error| {
            let folder = self.shader_folder.display();
            Error::new(ErrorCode::IoFailed, format!("{folder}: {error}"))
        };
        let mut shaders = Vec::new();
        for file in std::fs::read_dir(&self.shader_folder).map_err(failed)? {
            let path = file.map_err(failed)?.path();
            let is_slang = path.extension().is_some_and(|ending| ending == "slang");
            let has_entry_points = |code: &[u8]| code.windows(8).any(|part| part == b"[shader(");
            if let Some(name) = path.file_name()
                && is_slang
                && has_entry_points(&read_file(&path)?)
            {
                shaders.push(ShaderName {
                    file: name.into(),
                    define: None,
                });
            }
        }
        shaders.sort();
        Ok(shaders)
    }

    /// Writes the files that `ShaderSource::Cooked` reads.
    pub fn cook(&self, shaders: &[ShaderName], folder: &Path) -> Result<()> {
        std::fs::create_dir_all(folder).map_err(|error| {
            Error::new(
                ErrorCode::IoFailed,
                format!("{}: {error}", folder.display()),
            )
        })?;
        let problems = Mutex::new(Vec::new());
        for_each_side_by_side(shaders, |shader| {
            if let Err(error) = self.cook_one(shader, folder) {
                let mut problems = problems.lock().unwrap_or_else(PoisonError::into_inner);
                problems.push(error.message);
            }
        });
        let mut problems = problems
            .into_inner()
            .unwrap_or_else(PoisonError::into_inner);
        if problems.is_empty() {
            return Ok(());
        }
        problems.sort();
        Err(Error::invalid(problems.join("\n")))
    }

    fn cook_one(&self, shader: &ShaderName, folder: &Path) -> Result<()> {
        self.build_with(FAST_CODE, shader)?;
        let title = shader.title();
        let built = self.files_of(FAST_CODE, shader, &title);
        for ending in ["spv", "json"] {
            let to = folder.join(format!("{title}.{ending}"));
            std::fs::copy(built.with_extension(ending), &to).map_err(|error| {
                Error::new(ErrorCode::IoFailed, format!("{}: {error}", to.display()))
            })?;
        }
        Ok(())
    }

    pub fn build(&self, shader: &ShaderName) -> Result<BuiltShader> {
        let kind = if renderdoc::is_attached() {
            WITH_SOURCE
        } else {
            FAST_BUILD
        };
        self.build_with(kind, shader)
    }

    fn build_with(&self, kind: &[&str], shader: &ShaderName) -> Result<BuiltShader> {
        let title = shader.title();
        self.find_in_cache(kind, shader, &title)
            .map_or_else(|| self.compile(kind, shader, &title), Ok)
            .context(format_args!("Shader {title}"))
    }

    pub fn write_code(&self, title: &str, code: &str) -> Result<ShaderName> {
        let folder = self.cache_folder.join("written");
        let file = folder.join(name_of_code(title));
        // The same text again leaves the file as it is, so nothing is built again.
        if std::fs::read(&file).ok().as_deref() != Some(code.as_bytes()) {
            std::fs::create_dir_all(&folder)
                .and_then(|()| std::fs::write(&file, code))
                .map_err(|error| {
                    Error::new(ErrorCode::IoFailed, format!("{}: {error}", file.display()))
                })?;
        }
        Ok(ShaderName { file, define: None })
    }

    fn files_of(&self, kind: &[&str], shader: &ShaderName, title: &str) -> PathBuf {
        let mut hash = Sha256::new();
        // Surface code lies in the cache, which many engine folders share, and imports the shaders of its own engine.
        for path in [&self.program, &self.shader_folder, &shader.file] {
            hash.update(path.to_string_lossy().as_bytes());
        }
        hash.update(kind.concat());
        self.cache_folder
            .join(format!("{title}-{}", to_hex(&hash.finalize()[..6])))
    }

    /// The SPIR-V, the report and what they were made of lie side by side.
    fn find_in_cache(
        &self,
        kind: &[&str],
        shader: &ShaderName,
        title: &str,
    ) -> Option<BuiltShader> {
        let files = self.files_of(kind, shader, title);
        let made_of = std::fs::read_to_string(files.with_extension("sources")).ok()?;
        let (hash, sources) = made_of.split_once('\n')?;
        let sources: Vec<PathBuf> = sources.lines().map(PathBuf::from).collect();
        if self.hash_sources(&sources)? != hash {
            return None;
        }
        read_build(&files, title).ok()
    }

    /// Moves a build to its place. Without `made_of` nothing vouches for it, and it is built again next time, as it is
    /// when this fails.
    fn keep(files: &Path, place: &Path, made_of: Option<String>) {
        let _ = std::fs::remove_file(place.with_extension("sources"));
        let move_over =
            |kind: &str| std::fs::rename(files.with_extension(kind), place.with_extension(kind));
        let is_kept = ["spv", "json"].into_iter().try_for_each(move_over).is_ok();
        if let Some(made_of) = made_of.filter(|_| is_kept) {
            // Last, as it vouches for the others.
            let _ = std::fs::write(files.with_extension("sources"), made_of)
                .and_then(|()| move_over("sources"));
        }
    }

    /// `None` when one of them is gone.
    fn hash_sources(&self, sources: &[PathBuf]) -> Option<String> {
        let mut hash = Sha256::new();
        hash.update(OPTIONS.join(" "));
        let compiler = std::fs::metadata(&self.program).ok()?;
        hash.update(compiler.len().to_le_bytes());
        for source in sources {
            let text = std::fs::read(source).ok()?;
            hash.update(text.len().to_le_bytes());
            hash.update(text);
        }
        Some(to_hex(&hash.finalize()))
    }

    fn compile(&self, kind: &[&str], shader: &ShaderName, title: &str) -> Result<BuiltShader> {
        std::fs::create_dir_all(&self.cache_folder).map_err(|error| {
            let folder = self.cache_folder.display();
            Error::new(ErrorCode::IoFailed, format!("{folder}: {error}"))
        })?;
        // Others may read or build the same shader now, so the files take their places only when they are complete.
        let folder = tempfile::tempdir_in(&self.cache_folder).map_err(|error| {
            let folder = self.cache_folder.display();
            Error::new(ErrorCode::IoFailed, format!("{folder}: {error}"))
        })?;
        let files = folder.path().join("shader");
        let sources_file = files.with_extension("d");
        let main_file = self.shader_folder.join(&shader.file);
        let main_text = std::fs::read(&main_file).ok();
        let mut command = Command::new(&self.program);
        command
            .arg(&main_file)
            .arg("-I")
            .arg(&self.shader_folder)
            .args(OPTIONS)
            .args(kind)
            .arg("-o")
            .arg(files.with_extension("spv"))
            .arg("-reflection-json")
            .arg(files.with_extension("json"))
            .arg("-depfile")
            .arg(&sources_file);
        if let Some(define) = shader.define {
            command.arg(format!("-D{define}"));
        }
        process::hide_console(&mut command);
        let started = SystemTime::now();
        let result = command.output().map_err(|error| {
            let program = self.program.display();
            Error::new(ErrorCode::IoFailed, format!("{program}: {error}"))
        })?;
        if !result.status.success() {
            return Err(Error::invalid(
                String::from_utf8_lossy(&result.stderr).trim(),
            ));
        }
        let built = read_build(&files, title)?;
        let rule = read_file(&sources_file)?;
        let sources = list_sources(&String::from_utf8_lossy(&rule));
        let hash = self.hash_sources(&sources);
        // Surface code is written right before it is built, so its age tells nothing.
        let same_text = main_text.is_some() && std::fs::read(&main_file).ok() == main_text;
        let imported = sources.iter().filter(|source| **source != main_file);
        let is_known = same_text && are_older(imported, started);
        let made_of = hash.filter(|_| is_known).map(|hash| {
            let sources = sources.iter().map(|source| source.to_string_lossy());
            std::iter::once(hash.into())
                .chain(sources)
                .collect::<Vec<_>>()
                .join("\n")
        });
        Self::keep(&files, &self.files_of(kind, shader, title), made_of);
        Ok(built)
    }
}

/// Whether none of the files was saved since then or just before. The compiler may have read the text before that.
fn are_older<'a>(mut files: impl Iterator<Item = &'a PathBuf>, time: SystemTime) -> bool {
    // Editors write a new file and rename it afterwards.
    const LONGEST_SAVE: Duration = Duration::from_secs(1);
    files.all(|file| {
        let saved = std::fs::metadata(file).and_then(|data| data.modified());
        saved.is_ok_and(|saved| saved + LONGEST_SAVE < time)
    })
}

fn read_file(path: &Path) -> Result<Vec<u8>> {
    std::fs::read(path)
        .map_err(|error| Error::new(ErrorCode::IoFailed, format!("{}: {error}", path.display())))
}

fn read_build(files: &Path, title: &str) -> Result<BuiltShader> {
    let code = read_file(&files.with_extension("spv"))?;
    BuiltShader::read(title, &code, &read_file(&files.with_extension("json"))?)
}

impl BuiltShader {
    fn read(title: &str, code: &[u8], report: &[u8]) -> Result<Self> {
        let spirv: Vec<u32> = bytemuck::pod_collect_to_vec(code);
        Ok(Self {
            title: title.to_owned(),
            reflection: ModuleReflection::read(report, &spirv)?,
            spirv,
        })
    }
}

/// The files on the right side of a make rule. Slang writes a backslash before what means something to make, and `$` twice.
fn list_sources(rule: &str) -> Vec<PathBuf> {
    let Some((_, files)) = rule.split_once(": ") else {
        return Vec::new();
    };
    let mut sources = vec![String::new()];
    let mut characters = files.trim_end().chars().peekable();
    while let Some(character) = characters.next() {
        let escaped = match character {
            '\\' => characters.next_if(|next| " :#[]\\".contains(*next)),
            '$' => characters.next_if_eq(&'$'),
            ' ' => {
                sources.push(String::new());
                continue;
            }
            _ => None,
        };
        let source = sources.last_mut().expect("never empty");
        source.push(escaped.unwrap_or(character));
    }
    sources.retain(|source| !source.is_empty());
    sources.into_iter().map(PathBuf::from).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sources_are_read_as_slang_writes_them() {
        let sources = list_sources(
            r"C\:\\out\\A.spv: /my\ games\#1/$$A.slang C\:\\shaders\\\[x\]\\B.slang D\:\c\C.slang",
        );
        let expected = [
            "/my games#1/$A.slang",
            r"C:\shaders\[x]\B.slang",
            r"D:\c\C.slang",
        ]
        .map(PathBuf::from);
        assert_eq!(sources, expected);
    }
}
