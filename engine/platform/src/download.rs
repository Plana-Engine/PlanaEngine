//! Files from the internet: fetched, checked and unpacked. All calls block.

use std::ffi::OsStr;
use std::fs::{File, OpenOptions};
use std::io::{Read, Write as _};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use plana_core::bytes::to_hex;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use sha2::{Digest as _, Sha256};
use ureq::http::Response;
use ureq::tls::{RootCerts, TlsConfig};
use ureq::{Agent, Body, BodyReader};

use crate::disk::path_text;

/// By default a broken network holds the caller for minutes.
const TIMEOUT: Option<Duration> = Some(Duration::from_secs(15));
/// For finding the server and again for reaching it: a network that leads nowhere shows in these.
const CONNECT_TIMEOUT: Option<Duration> = Some(Duration::from_secs(5));

fn stopped(what: &str) -> Error {
    Error::new(ErrorCode::Cancelled, format!("{what} was stopped"))
}

/// Redirects are followed with the same headers and never lead away from https.
fn send(url: &str, range: Option<&str>) -> Result<Response<Body>> {
    if !url.starts_with("https://") {
        return Err(Error::new(
            ErrorCode::Refused,
            format!("{url} is not an https address"),
        ));
    }
    let certificates = TlsConfig::builder()
        .root_certs(RootCerts::PlatformVerifier)
        .build();
    let agent: Agent = Agent::config_builder()
        .https_only(true)
        .user_agent("PlanaEngine")
        .tls_config(certificates)
        .timeout_resolve(CONNECT_TIMEOUT)
        .timeout_connect(CONNECT_TIMEOUT)
        .timeout_per_read(TIMEOUT)
        .timeout_per_write(TIMEOUT)
        .build()
        .into();
    let mut request = agent.get(url);
    if let Some(range) = range {
        request = request.header("Range", format!("bytes={range}"));
    }
    let failed = |reason: String| Error::new(ErrorCode::NotFound, reason);
    let answer = request
        .call()
        .map_err(|error| failed(format!("{url}: {error}")))?;
    let expected = if range.is_some() { 206 } else { 200 };
    if answer.status() != expected {
        return Err(failed(format!("{url} answered {}", answer.status())));
    }
    Ok(answer)
}

/// Gives the body in pieces as they arrive.
fn read_body(
    answer: Response<Body>,
    stop: &AtomicBool,
    mut take: impl FnMut(&[u8]) -> Result<()>,
) -> Result<()> {
    let mut body: BodyReader = answer.into_body().into_reader();
    let mut buffer = vec![0; 256 * 1024];
    loop {
        if stop.load(Ordering::Relaxed) {
            return Err(stopped("the download"));
        }
        let size = body.read(&mut buffer).map_err(|error| {
            Error::new(ErrorCode::NotFound, format!("the download failed: {error}"))
        })?;
        if size == 0 {
            return Ok(());
        }
        take(&buffer[..size])?;
    }
}

pub fn fetch_text(url: &str, stop: &AtomicBool) -> Result<String> {
    let mut text = Vec::new();
    read_body(send(url, None)?, stop, |piece| {
        text.extend(piece);
        Ok(())
    })?;
    String::from_utf8(text).map_err(|error| Error::invalid(format!("{url} is not text: {error}")))
}

/// How many bytes `download` will bring, without bringing them.
pub fn fetch_size_bytes(url: &str) -> Result<u64> {
    // Not every server answers HEAD with the size (the npm registry does not), but all tell it with a range:
    // "bytes 0-0/<size>".
    let answer = send(url, Some("0-0"))?;
    let range = answer.headers().get("Content-Range");
    range
        .and_then(|range| range.to_str().ok()?.rsplit_once('/')?.1.parse().ok())
        .ok_or_else(|| Error::invalid(format!("{url} does not say its size")))
}

/// Appends what `target` lacks of the file at `url`. `on_bytes` gets the size of each piece as it arrives. `Cancelled`
/// once `stop` is set, which leaves the partial file to continue from.
pub fn download(
    url: &str,
    target: &Path,
    stop: &AtomicBool,
    mut on_bytes: impl FnMut(u64),
) -> Result<()> {
    let present = std::fs::metadata(target).map_or(0, |metadata| metadata.len());
    let range = (present > 0).then(|| format!("{present}-"));
    let answer = send(url, range.as_deref())?;
    let cannot_write = |error: std::io::Error| {
        Error::new(
            ErrorCode::IoFailed,
            format!("cannot write '{}': {error}", path_text(target)),
        )
    };
    let mut file = OpenOptions::new()
        .append(true)
        .create(true)
        .open(target)
        .map_err(cannot_write)?;
    read_body(answer, stop, |piece| {
        file.write_all(piece).map_err(cannot_write)?;
        on_bytes(piece.len() as u64);
        Ok(())
    })
}

/// In lowercase hex digits.
pub fn sha256_hex(bytes: &[u8]) -> String {
    to_hex(&Sha256::digest(bytes))
}

pub fn sha256_hex_of_file(path: &Path) -> Result<String> {
    let failed = |error: std::io::Error| {
        Error::new(
            ErrorCode::IoFailed,
            format!("'{}' cannot be read: {error}", path_text(path)),
        )
    };
    let mut file = File::open(path).map_err(failed)?;
    let mut hash = Sha256::new();
    let mut buffer = vec![0; 256 * 1024];
    loop {
        let size = file.read(&mut buffer).map_err(failed)?;
        if size == 0 {
            return Ok(to_hex(&hash.finalize()));
        }
        hash.update(&buffer[..size]);
    }
}

/// Unpacks a `.tar.gz` or a `.zip` into `folder`, which is emptied first. `Cancelled` once `stop` is set, which leaves
/// what was unpacked by then.
pub fn unpack_archive(archive: &Path, folder: &Path, stop: &AtomicBool) -> Result<()> {
    _ = std::fs::remove_dir_all(folder);
    let made = std::fs::create_dir_all(folder);
    made.map_err(|error| {
        let message = format!("cannot create {}: {error}", path_text(folder));
        Error::new(ErrorCode::IoFailed, message)
    })?;
    let is_zip = archive
        .extension()
        .is_some_and(|extension| extension == "zip");
    let unpack = if is_zip { unpack_zip } else { unpack_tar_gz };
    let name = archive
        .file_name()
        .unwrap_or(OsStr::new(""))
        .to_string_lossy();
    unpack(archive, folder, stop).context(format!("cannot unpack {name}"))
}

fn unpack_tar_gz(archive: &Path, folder: &Path, stop: &AtomicBool) -> Result<()> {
    let failed = |error: std::io::Error| Error::invalid(error.to_string());
    let packed = File::open(archive).map_err(failed)?;
    let mut files = tar::Archive::new(flate2::read::GzDecoder::new(packed));
    for file in files.entries().map_err(failed)? {
        if stop.load(Ordering::Relaxed) {
            return Err(stopped("unpacking"));
        }
        // Leaves out what would lie outside the folder.
        file.and_then(|mut file| file.unpack_in(folder))
            .map_err(failed)?;
    }
    Ok(())
}

fn unpack_zip(archive: &Path, folder: &Path, stop: &AtomicBool) -> Result<()> {
    let failed = |error: String| Error::invalid(error);
    let packed = File::open(archive).map_err(|error| failed(error.to_string()))?;
    let mut files = zip::ZipArchive::new(packed).map_err(|error| failed(error.to_string()))?;
    for index in 0..files.len() {
        if stop.load(Ordering::Relaxed) {
            return Err(stopped("unpacking"));
        }
        let mut file = files
            .by_index(index)
            .map_err(|error| failed(error.to_string()))?;
        let inside = file
            .enclosed_name()
            .ok_or_else(|| failed("a file lies outside the folder".to_owned()))?;
        let target = folder.join(inside);
        let unpacked = if file.is_dir() {
            std::fs::create_dir_all(&target)
        } else {
            let folder = target.parent().map_or(Ok(()), std::fs::create_dir_all);
            folder
                .and_then(|()| File::create(&target))
                .and_then(|mut out| std::io::copy(&mut file, &mut out))
                .map(|_| ())
        };
        unpacked.map_err(|error| failed(format!("'{}': {error}", path_text(&target))))?;
    }
    Ok(())
}
