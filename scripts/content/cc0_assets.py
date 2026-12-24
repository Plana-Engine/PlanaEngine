"""CC0 downloads that the fetch_*.py scripts build local-only levels from: where a file comes from, its pinned sha256,
and the steps every such script shares (download, README, cooking, camera aim)."""

import hashlib
import math
import os
import pathlib
import posixpath
import subprocess
import sys
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
LOCAL_CONTENT = ROOT / "content" / "local"
POLY_HAVEN_FILES = "https://dl.polyhaven.org/file/ph-assets"


@dataclass(frozen=True)
class PolyHaven:
    """Base color, OpenGL normal and "arm" (occlusion, roughness, metallic: glTF's channel order) as JPGs."""

    asset: str
    sha256: tuple[str, str, str]
    base_color_suffix: str = "diff"

    def page(self):
        return f"https://polyhaven.com/a/{self.asset}"

    def downloads(self):
        names = [f"{self.asset}_{suffix}_2k.jpg" for suffix in (self.base_color_suffix, "nor_gl", "arm")]
        base = f"{POLY_HAVEN_FILES}/Textures/jpg/2k/{self.asset}"
        return [(name, f"{base}/{name}", sha256) for name, sha256 in zip(names, self.sha256, strict=True)]


@dataclass(frozen=True)
class AmbientCg:
    """One zip with a file per channel."""

    asset: str
    sha256: str

    def page(self):
        return f"https://ambientcg.com/a/{self.asset}"

    def downloads(self):
        name = f"{self.asset}_2K-JPG.zip"
        return [(name, f"https://ambientcg.com/get?file={name}", self.sha256)]


@dataclass(frozen=True)
class PolyHavenSky:
    """An equirectangular 4K Radiance .hdr."""

    asset: str
    sha256: str

    def page(self):
        return f"https://polyhaven.com/a/{self.asset}"

    def downloads(self):
        name = f"{self.asset}_4k.hdr"
        return [(name, f"{POLY_HAVEN_FILES}/HDRIs/hdr/4k/{name}", self.sha256)]


@dataclass(frozen=True)
class PolyHavenModel:
    """A glTF with 2K textures; `files` maps each path below the site's Models/ folder to its sha256."""

    asset: str
    files: dict[str, str]

    def page(self):
        return f"https://polyhaven.com/a/{self.asset}"

    def downloads(self):
        """Laid out as the glTF names its files: textures in textures/, the rest beside the glTF."""
        result = []
        for path, sha256 in self.files.items():
            folder = f"{self.asset}/" if path.startswith("gltf/") else f"{self.asset}/textures/"
            result.append((folder + posixpath.basename(path), f"{POLY_HAVEN_FILES}/Models/{path}", sha256))
        return result


def sha256_of(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def download(downloads, name, url, sha256):
    path = downloads / name
    if path.is_file() and sha256_of(path) == sha256:
        return
    print(f"downloading {url}")
    path.parent.mkdir(parents=True, exist_ok=True)
    request = urllib.request.Request(url, headers={"User-Agent": "asset-fetch/1.0"})
    with urllib.request.urlopen(request, timeout=120) as response:
        path.write_bytes(response.read())
    if sha256_of(path) != sha256:
        path.unlink()
        sys.exit(f"{url} no longer has the pinned sha256: look at the new file, then update this script")


def download_all(sources, downloads):
    files = list(dict.fromkeys(file for source in sources for file in source.downloads()))  # Sources may share files.
    with ThreadPoolExecutor(max_workers=8) as pool:
        for _ in pool.map(lambda file: download(downloads, *file), files):
            pass


def write_maps(source, downloads, directory):
    """Write base_color.jpg, normal.jpg and the occlusion-roughness-metallic map, whose file name is returned."""
    if isinstance(source, PolyHaven):
        for (name, _, _), target in zip(source.downloads(), ("base_color.jpg", "normal.jpg", "orm.jpg"), strict=True):
            (directory / target).write_bytes((downloads / name).read_bytes())
        return "orm.jpg"

    from PIL import Image  # noqa: PLC0415  (only this step needs Pillow)

    stem = f"{source.asset}_2K-JPG"
    with zipfile.ZipFile(downloads / f"{stem}.zip") as archive:
        (directory / "base_color.jpg").write_bytes(archive.read(f"{stem}_Color.jpg"))
        (directory / "normal.jpg").write_bytes(archive.read(f"{stem}_NormalGL.jpg"))
        with archive.open(f"{stem}_Roughness.jpg") as handle:
            roughness = Image.open(handle).convert("L")
        metallic = Image.new("L", roughness.size, 0)
        if f"{stem}_Metalness.jpg" in archive.namelist():
            with archive.open(f"{stem}_Metalness.jpg") as handle:
                metallic = Image.open(handle).convert("L")
    occlusion = Image.new("L", roughness.size, 255)
    Image.merge("RGB", (occlusion, roughness, metallic)).save(directory / "orm.png")
    return "orm.png"


def write_readme(name, source, directory):
    directory.mkdir(parents=True, exist_ok=True)
    files = "\n".join(f"- {url} (sha256 {sha256})" for _, url, sha256 in source.downloads())
    (directory / "README.md").write_text(
        f"# {name}\n\n"
        f"Source: {source.page()}\n\n"
        f"License: CC0 1.0 (https://creativecommons.org/publicdomain/zero/1.0/)\n\n"
        f"Downloaded by {pathlib.Path(sys.argv[0]).name} from:\n\n{files}\n",
        encoding="utf-8",
        newline="\n",
    )


def default_cooker():
    name = "plana_cooker.exe" if os.name == "nt" else "plana_cooker"
    for preset in ("windows-release", "windows-debug", "headless-release", "headless-debug"):
        path = ROOT / "build" / preset / "bin" / name
        if path.is_file():
            return path
    sys.exit("plana_cooker not found: build first or pass --cooker")


def cook(cooker, source, logical_key, *options):
    subprocess.run(
        [cooker, "--input", source, "--output", ROOT / "content" / "cooked", "--prefix", logical_key, "--json"]
        + list(options),
        check=True,
        stdout=subprocess.DEVNULL,
    )


def look_rotation(position, target):
    """[pitch, yaw, roll] in degrees that turns an entity's local -Z from position toward target."""
    offset = [t - p for t, p in zip(target, position, strict=True)]
    pitch = math.degrees(math.atan2(offset[1], math.hypot(offset[0], offset[2])))
    yaw = math.degrees(math.atan2(-offset[0], -offset[2]))
    return [round(pitch, 4), round(yaw, 4), 0.0]
