//! Builds Slang modules to SPIR-V with the `slangc` program and keeps the results on disk by the contents of every
//! file that went into them.

use std::path::{Path, PathBuf};
use std::process::Command;

use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_platform::process;
use sha2::{Digest, Sha256};

use crate::reflection::ModuleReflection;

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
    "-force-glsl-scalar-layout",
    "-fvk-use-entrypoint-name",
    "-matrix-layout-column-major",
    // Reading a member of a struct that only some callers fill, and a texture index that varies within a draw.
    "-warnings-disable",
    "41012,39001",
];

impl ShaderCompiler {
    pub fn build(&self, shader: &ShaderName) -> Result<BuiltShader> {
        let title = shader.title();
        self.find_in_cache(shader, &title)
            .map_or_else(|| self.compile(shader, &title), Ok)
            .context(format_args!("Shader {title}"))
    }

    pub fn write_code(&self, title: &str, code: &str) -> Result<ShaderName> {
        let hash = to_hex(&Sha256::digest(title)[..6]);
        let stem = Path::new(title).file_stem().unwrap_or_default();
        let name = format!("{}-{hash}.slang", stem.to_string_lossy());
        let folder = self.cache_folder.join("written");
        let file = folder.join(name);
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

    fn files_of(&self, shader: &ShaderName, title: &str) -> PathBuf {
        let mut hash = Sha256::new();
        hash.update(self.program.to_string_lossy().as_bytes());
        hash.update(
            self.shader_folder
                .join(&shader.file)
                .to_string_lossy()
                .as_bytes(),
        );
        self.cache_folder
            .join(format!("{title}-{}", to_hex(&hash.finalize()[..6])))
    }

    /// The SPIR-V, the report and what they were made of lie side by side.
    fn find_in_cache(&self, shader: &ShaderName, title: &str) -> Option<BuiltShader> {
        let files = self.files_of(shader, title);
        let made_of = std::fs::read_to_string(files.with_extension("sources")).ok()?;
        let (hash, sources) = made_of.split_once('\n')?;
        let sources: Vec<PathBuf> = sources.lines().map(PathBuf::from).collect();
        if self.hash_sources(&sources)? != hash {
            return None;
        }
        read_build(&files, title).ok()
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

    fn compile(&self, shader: &ShaderName, title: &str) -> Result<BuiltShader> {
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
        let mut command = Command::new(&self.program);
        command
            .arg(self.shader_folder.join(&shader.file))
            .arg("-I")
            .arg(&self.shader_folder)
            .args(OPTIONS)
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
        if let Some(hash) = self.hash_sources(&sources) {
            let mut made_of = hash;
            for source in &sources {
                made_of.push('\n');
                made_of.push_str(&source.to_string_lossy());
            }
            let cached = self.files_of(shader, title);
            // Last the sources, which vouch for the others. If this fails, the shader is only built again next time.
            let _ = std::fs::write(files.with_extension("sources"), made_of).and_then(|()| {
                ["spv", "json", "sources"].iter().try_for_each(|kind| {
                    std::fs::rename(files.with_extension(kind), cached.with_extension(kind))
                })
            });
        }
        Ok(built)
    }
}

fn read_file(path: &Path) -> Result<Vec<u8>> {
    std::fs::read(path)
        .map_err(|error| Error::new(ErrorCode::IoFailed, format!("{}: {error}", path.display())))
}

fn read_build(files: &Path, title: &str) -> Result<BuiltShader> {
    let bytes = read_file(&files.with_extension("spv"))?;
    let spirv: Vec<u32> = bytemuck::pod_collect_to_vec(&bytes);
    let report = read_file(&files.with_extension("json"))?;
    Ok(BuiltShader {
        title: title.to_owned(),
        reflection: ModuleReflection::read(&report, &spirv)?,
        spirv,
    })
}

/// The files on the right side of a make rule. A backslash stands before a space that belongs to a path.
fn list_sources(rule: &str) -> Vec<PathBuf> {
    let Some((_, files)) = rule.split_once(": ") else {
        return Vec::new();
    };
    let mut sources = vec![String::new()];
    let mut characters = files.trim_end().chars().peekable();
    while let Some(character) = characters.next() {
        match character {
            '\\' if characters.peek() == Some(&' ') => {
                characters.next();
                sources.last_mut().expect("never empty").push(' ');
            }
            ' ' => sources.push(String::new()),
            other => sources.last_mut().expect("never empty").push(other),
        }
    }
    sources.retain(|source| !source.is_empty());
    sources.into_iter().map(PathBuf::from).collect()
}

fn to_hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    bytes.iter().fold(String::new(), |mut text, byte| {
        let _ = write!(text, "{byte:02x}");
        text
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spaces_in_a_path_do_not_split_it() {
        let sources = list_sources("/out/A.spv: /my\\ games/A.slang C:\\shaders\\B.slang\n");
        let expected = ["/my games/A.slang", "C:\\shaders\\B.slang"].map(PathBuf::from);
        assert_eq!(sources, expected);
    }
}
