#!/usr/bin/env python3
"""Release packager for GkmI18n (gkms-localization plugin).

Builds Release `gkms-localization.dll` + `plugin.json`, validates packaging
layout, and produces `packaging/dist/GkmI18n-<version>.zip` + `.sha256`:

    gkms-localization/
    ├── gkms-localization.dll
    ├── plugin.json
    ├── LICENSE
    └── README.txt

The single `gkms-localization/` wrapper directory works identically for:
1. Manual installation: extract into `<game>/_GkmSuite/plugins/`.
2. GkmSuite PluginUpdater auto-update: `DetectCommonPackagePrefix` strips the
   wrapper folder and atomically updates `<rootDir>` in place.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

PLUGIN_DIR_NAME = "gkms-localization"
DEFAULT_REPO_URL = "https://github.com/yumiaomaio/GkmI18n"
DEFAULT_MANIFEST_URL = "https://raw.githubusercontent.com/yumiaomaio/GkmI18n/main/manifest.json"
DEFAULT_ABI_VERSION = 1

SYNC_FILES = (
    "CMakeLists.txt",
    "plugin.json.in",
    "UPSTREAM.md",
    "LICENSE",
)
SYNC_DIRS = (
    "cmake",
    "src",
    "third_party",
    "tests",
)
SYNC_IGNORE_PATTERNS = (
    ".git",
    "build",
    "dist",
    "__pycache__",
    "*.pyc",
    "*.pdb",
    "*.lib",
    "*.exp",
    "*.dll",
    "*.exe",
    "*.log",
)

QUICK_README_TXT = """GkmI18n (gkms-localization) - Localization Plugin for GkmSuite
==============================================================

Installation:
  Extract the `gkms-localization/` folder into:
    <GameRoot>/_GkmSuite/plugins/gkms-localization/

Usage:
  Launch the game with GkmSuite installed and press Ctrl+F11 to open
  the plugin control panel.

Documentation & Updates:
  https://github.com/yumiaomaio/GkmI18n
"""


def run_cmd(cmd: list[str], *, cwd: Path | None = None) -> None:
    print(f"+ {' '.join(cmd)}")
    proc = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True, errors="replace")
    if proc.stdout:
        print(proc.stdout, end="")
    if proc.stderr:
        print(proc.stderr, end="", file=sys.stderr)
    if proc.returncode != 0:
        raise RuntimeError(f"Command failed ({proc.returncode}): {' '.join(cmd)}")


def find_first_dir(label: str, marker_rel: str, candidates: tuple[Path, ...], explicit: Path | None, flag: str) -> Path:
    if explicit is not None:
        resolved = explicit.resolve()
        if not (resolved / marker_rel).is_file():
            raise FileNotFoundError(f"{label} missing '{marker_rel}' under: {resolved}")
        return resolved

    for cand in candidates:
        if (cand / marker_rel).is_file():
            return cand.resolve()
    raise FileNotFoundError(f"{label} not found in default locations; pass {flag} <dir>")


def resolve_source_dir(repo_root: Path, explicit: Path | None) -> Path:
    candidates = (
        repo_root / "plugin",
        repo_root.parent / "GkmI18n_internal",
    )
    return find_first_dir("Plugin source", "CMakeLists.txt", candidates, explicit, "--source-dir")


def resolve_sdk_include_dir(repo_root: Path, explicit: Path | None, *, prefer_upstream: bool = False) -> Path:
    if prefer_upstream:
        candidates = (
            repo_root.parent.parent / "GkmCore" / "include",
            repo_root.parent.parent / "GkmSuite" / "GkmCore" / "include",
            repo_root / "sdk",
        )
    else:
        candidates = (
            repo_root / "sdk",
            repo_root.parent.parent / "GkmCore" / "include",
            repo_root.parent.parent / "GkmSuite" / "GkmCore" / "include",
        )
    return find_first_dir("GkmPlugin SDK include", "gkm_plugin/abi.h", candidates, explicit, "--sdk-include-dir")


def resolve_nlohmann_include_dir(repo_root: Path, explicit: Path | None, *, prefer_upstream: bool = False) -> Path:
    if prefer_upstream:
        candidates = (
            repo_root.parent.parent / "GkmCore" / "deps" / "nlohmann" / "include",
            repo_root.parent.parent / "GkmSuite" / "GkmCore" / "deps" / "nlohmann" / "include",
            repo_root / "sdk" / "nlohmann" / "include",
        )
    else:
        candidates = (
            repo_root / "sdk" / "nlohmann" / "include",
            repo_root.parent.parent / "GkmCore" / "deps" / "nlohmann" / "include",
            repo_root.parent.parent / "GkmSuite" / "GkmCore" / "deps" / "nlohmann" / "include",
        )
    return find_first_dir(
        "nlohmann/json include",
        "nlohmann/json.hpp",
        candidates,
        explicit,
        "--nlohmann-include-dir",
    )


def sync_public_source(
    repo_root: Path,
    internal_dir: Path,
    sdk_include_dir: Path,
    nlohmann_include_dir: Path,
) -> None:
    if internal_dir.resolve() == (repo_root / "plugin").resolve():
        raise ValueError("--sync-source requires an external source directory (e.g. ../GkmI18n_internal)")

    dest_plugin = repo_root / "plugin"
    if dest_plugin.exists():
        shutil.rmtree(dest_plugin)
    dest_plugin.mkdir(parents=True, exist_ok=True)

    for rel in SYNC_FILES:
        src = internal_dir / rel
        if src.is_file():
            shutil.copy2(src, dest_plugin / rel)

    ignore = shutil.ignore_patterns(*SYNC_IGNORE_PATTERNS)
    for rel in SYNC_DIRS:
        src = internal_dir / rel
        if src.is_dir():
            shutil.copytree(src, dest_plugin / rel, ignore=ignore)

    # Mirror single-file public C ABI header and nlohmann/json header into sdk/
    abi_src = (sdk_include_dir / "gkm_plugin" / "abi.h").resolve()
    abi_dst = (repo_root / "sdk" / "gkm_plugin" / "abi.h").resolve()
    abi_dst.parent.mkdir(parents=True, exist_ok=True)
    if abi_src != abi_dst:
        shutil.copy2(abi_src, abi_dst)

    json_src = (nlohmann_include_dir / "nlohmann" / "json.hpp").resolve()
    json_dst = (repo_root / "sdk" / "nlohmann" / "include" / "nlohmann" / "json.hpp").resolve()
    json_dst.parent.mkdir(parents=True, exist_ok=True)
    if json_src != json_dst:
        shutil.copy2(json_src, json_dst)

    print(f"[sync] mirrored source -> {dest_plugin}")
    print(f"[sync] mirrored ABI header -> {abi_dst}")
    print(f"[sync] mirrored nlohmann/json -> {json_dst}")


def build_plugin(
    source_dir: Path,
    build_dir: Path,
    sdk_include_dir: Path,
    nlohmann_include_dir: Path,
    version: str,
    manifest_url: str,
    homepage: str,
    with_tests: bool,
) -> None:
    configure_cmd = [
        "cmake",
        "-S", str(source_dir),
        "-B", str(build_dir),
        f"-DGKM_PLUGIN_SDK_INCLUDE_DIR={sdk_include_dir}",
        f"-DGKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR={nlohmann_include_dir}",
        f"-DGKM_LOCALIZATION_VERSION={version}",
        f"-DGKM_LOCALIZATION_MANIFEST_URL={manifest_url}",
        f"-DGKM_LOCALIZATION_HOMEPAGE={homepage}",
        f"-DGKM_LOCALIZATION_BUILD_TESTS={'ON' if with_tests else 'OFF'}",
    ]
    run_cmd(configure_cmd)

    build_cmd = ["cmake", "--build", str(build_dir), "--config", "Release", "--parallel"]
    if not with_tests:
        build_cmd.extend(["--target", "gkms-localization"])
    run_cmd(build_cmd)

    if with_tests:
        run_cmd(["ctest", "--test-dir", str(build_dir), "-C", "Release", "--output-on-failure"])


def compute_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def prepare_plugin_json(raw_json_path: Path, version: str, manifest_url: str, homepage: str) -> bytes:
    data = json.loads(raw_json_path.read_text(encoding="utf-8"))
    data["version"] = version
    if manifest_url:
        data["manifestUrl"] = manifest_url
    if homepage and not data.get("homepage"):
        data["homepage"] = homepage
    return (json.dumps(data, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def package_zip(
    repo_root: Path,
    dll_path: Path,
    plugin_json_path: Path,
    dist_dir: Path,
    version: str,
    manifest_url: str,
    homepage: str,
) -> tuple[Path, str]:
    if not dll_path.is_file():
        raise FileNotFoundError(f"Built DLL not found: {dll_path}")
    if not plugin_json_path.is_file():
        raise FileNotFoundError(f"Generated plugin.json not found: {plugin_json_path}")

    dist_dir.mkdir(parents=True, exist_ok=True)
    zip_name = f"GkmI18n-{version}.zip"
    zip_path = dist_dir / zip_name

    plugin_json_bytes = prepare_plugin_json(plugin_json_path, version, manifest_url, homepage)
    license_path = repo_root / "LICENSE"

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        zf.write(dll_path, arcname=f"{PLUGIN_DIR_NAME}/gkms-localization.dll")
        zf.writestr(f"{PLUGIN_DIR_NAME}/plugin.json", plugin_json_bytes)
        if license_path.is_file():
            zf.write(license_path, arcname=f"{PLUGIN_DIR_NAME}/LICENSE")
        zf.writestr(f"{PLUGIN_DIR_NAME}/README.txt", QUICK_README_TXT.encode("utf-8"))

    sha256_hex = compute_sha256(zip_path)
    sha_file = dist_dir / f"{zip_name}.sha256"
    sha_file.write_text(f"{sha256_hex}  {zip_name}\n", encoding="utf-8")
    return zip_path, sha256_hex


def update_manifest_file(
    manifest_path: Path,
    version: str,
    sha256_hex: str,
    download_urls: list[str],
) -> None:
    if manifest_path.is_file():
        doc = json.loads(manifest_path.read_text(encoding="utf-8"))
    else:
        doc = {}

    doc["enabled"] = True
    doc.setdefault("status", "active")
    doc["version"] = version
    doc["abiVersion"] = DEFAULT_ABI_VERSION
    doc["sha256"] = sha256_hex
    doc["urls"] = download_urls
    doc.setdefault("changelog", {"zh": "", "en": ""})

    manifest_path.write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"[manifest] updated {manifest_path}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Build and package GkmI18n release archive.")
    parser.add_argument(
        "--version",
        default=dt.date.today().strftime("%Y.%m.%d"),
        help="Release version string (default: YYYY.MM.DD; e.g. 2026.12.25 or 2026.12.25.1)",
    )
    parser.add_argument(
        "--tag",
        default=None,
        help="GitHub Release tag name for manifest.json URL (default: same as --version)",
    )
    parser.add_argument("--source-dir", type=Path, default=None, help="Plugin source directory")
    parser.add_argument("--build-dir", type=Path, default=None, help="CMake build directory")
    parser.add_argument("--sdk-include-dir", type=Path, default=None, help="Directory containing gkm_plugin/abi.h")
    parser.add_argument("--nlohmann-include-dir", type=Path, default=None, help="Directory containing nlohmann/json.hpp")
    parser.add_argument("--manifest-url", default=DEFAULT_MANIFEST_URL, help="manifestUrl embedded in plugin.json")
    parser.add_argument("--homepage", default=DEFAULT_REPO_URL, help="homepage embedded in plugin.json")
    parser.add_argument("--with-tests", action="store_true", help="Build and run CTest suite before packaging")
    parser.add_argument("--skip-build", action="store_true", help="Reuse existing Release DLL without rebuilding")
    parser.add_argument("--sync-source", action="store_true", help="Mirror internal source into plugin/ and abi.h into sdk/")
    parser.add_argument("--update-manifest", action="store_true", help="Write version, sha256, and URLs into manifest.json")
    parser.add_argument("--mirror-url", action="append", default=[], help="Additional download mirror URL for manifest.json")
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    dist_dir = repo_root / "packaging" / "dist"

    sdk_include_dir = resolve_sdk_include_dir(repo_root, args.sdk_include_dir, prefer_upstream=args.sync_source)
    nlohmann_include_dir = resolve_nlohmann_include_dir(
        repo_root, args.nlohmann_include_dir, prefer_upstream=args.sync_source
    )

    if args.sync_source:
        internal_src = args.source_dir if args.source_dir is not None else (repo_root.parent / "GkmI18n_internal")
        sync_public_source(repo_root, internal_src.resolve(), sdk_include_dir, nlohmann_include_dir)

    source_dir = resolve_source_dir(repo_root, args.source_dir)
    build_dir = args.build_dir.resolve() if args.build_dir is not None else (source_dir / "build")

    if not args.skip_build:
        build_plugin(
            source_dir=source_dir,
            build_dir=build_dir,
            sdk_include_dir=sdk_include_dir,
            nlohmann_include_dir=nlohmann_include_dir,
            version=args.version,
            manifest_url=args.manifest_url,
            homepage=args.homepage,
            with_tests=args.with_tests,
        )

    release_dir = build_dir / "Release"
    dll_path = release_dir / "gkms-localization.dll"
    plugin_json_path = release_dir / "plugin.json"
    if not plugin_json_path.is_file():
        plugin_json_path = build_dir / "plugin.json"

    zip_path, sha256_hex = package_zip(
        repo_root=repo_root,
        dll_path=dll_path,
        plugin_json_path=plugin_json_path,
        dist_dir=dist_dir,
        version=args.version,
        manifest_url=args.manifest_url,
        homepage=args.homepage,
    )
    print(f"[pack] created {zip_path} ({zip_path.stat().st_size:,} bytes)")
    print(f"[pack] sha256  {sha256_hex}")

    if args.update_manifest:
        tag_name = args.tag if args.tag else args.version
        primary_url = f"{args.homepage.rstrip('/')}/releases/download/{tag_name}/{zip_path.name}"
        urls = [primary_url, *args.mirror_url]
        update_manifest_file(repo_root / "manifest.json", args.version, sha256_hex, urls)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
