#!/usr/bin/env python3
"""
Pixel0 Cross-Platform Version Sync Utility.
Reads [app].version and [app].build from app.toml (optionally bumping them manually),
and propagates them to AndroidManifest.xml, windows/app.rc, and iOS build scripts.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys


def read_app_toml(toml_path: pathlib.Path) -> tuple[str, str, int]:
    name, version, build = "App", "1.0.0", 1
    in_app = False
    for raw in toml_path.read_text(encoding="utf-8").splitlines():
        s = raw.strip()
        if s.startswith("["):
            in_app = (s == "[app]")
        elif in_app and "=" in s:
            k, v = [p.strip() for p in s.split("=", 1)]
            v = v.strip('"').strip("'")
            if k == "name" and v:
                name = v
            elif k == "version" and v:
                version = v
            elif k == "build" and v.isdigit():
                build = int(v)
    return name, version, build


def write_app_toml_version(toml_path: pathlib.Path, version: str, build: int) -> None:
    text = toml_path.read_text(encoding="utf-8")
    text = re.sub(r'(?m)^(\s*version\s*=\s*)"[^"]*"', rf'\1"{version}"', text, count=1)
    text = re.sub(r'(?m)^(\s*build\s*=\s*)\d+', rf'\1{build}', text, count=1)
    toml_path.write_text(text, encoding="utf-8")


def sync_all_platforms(project_root: pathlib.Path, new_version: str | None = None, bump_build: bool = False) -> int:
    toml_path = project_root / "app.toml"
    if not toml_path.is_file():
        print(f"[pixelzero version] Missing {toml_path}", file=sys.stderr)
        return 1

    name, version, build = read_app_toml(toml_path)
    if new_version:
        version = new_version.strip()
    if bump_build:
        build += 1
    if new_version or bump_build:
        write_app_toml_version(toml_path, version, build)

    # 1. Android AndroidManifest.xml
    manifest = project_root / "android" / "AndroidManifest.xml"
    if manifest.is_file():
        t = manifest.read_text(encoding="utf-8")
        t = re.sub(r'android:versionName="[^"]*"', f'android:versionName="{version}"', t)
        t = re.sub(r'android:versionCode="\d+"', f'android:versionCode="{build}"', t)
        manifest.write_text(t, encoding="utf-8")
        print(f"  [android] synced {manifest.name} -> {version} ({build})")

    # 2. Windows windows/app.rc
    rc = project_root / "windows" / "app.rc"
    if rc.is_file():
        parts = (version.split(".") + ["0", "0", "0"])[:3]
        ver_csv = f"{parts[0]},{parts[1]},{parts[2]},{build}"
        t = rc.read_text(encoding="utf-8")
        t = re.sub(r'(?m)^FILEVERSION\s+[\d,]+', f'FILEVERSION {ver_csv}', t)
        t = re.sub(r'(?m)^PRODUCTVERSION\s+[\d,]+', f'PRODUCTVERSION {ver_csv}', t)
        t = re.sub(r'VALUE "FileVersion",\s*"[^"]*"', f'VALUE "FileVersion", "{version}.{build}"', t)
        t = re.sub(r'VALUE "ProductVersion",\s*"[^"]*"', f'VALUE "ProductVersion", "{version}"', t)
        rc.write_text(t, encoding="utf-8")
        print(f"  [windows] synced {rc.name} -> {version}.{build}")

    # 3. iOS Info.plist / scripts/build_ios_*.sh (if present in repo root)
    for script in sorted((project_root.parent.parent / "scripts").glob("build_ios_*.sh")):
        t = script.read_text(encoding="utf-8")
        t = re.sub(
            r'(<key>CFBundleShortVersionString</key><string>)[^<]*(</string>)',
            rf'\g<1>{version}\g<2>',
            t,
        )
        t = re.sub(
            r'(<key>CFBundleVersion</key><string>)[^<]*(</string>)',
            rf'\g<1>{build}\g<2>',
            t,
        )
        script.write_text(t, encoding="utf-8")
        print(f"  [ios]     synced {script.name} -> {version} ({build})")

    print(f"[pixelzero version] {name} synced across all platforms -> v{version}+{build}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Sync or bump app.toml version across Android, iOS, and Desktop")
    ap.add_argument("--project", default=".", help="App project root containing app.toml")
    ap.add_argument("--set", dest="new_version", default=None, help="Set new semver (e.g. 1.1.0)")
    ap.add_argument("--bump-build", action="store_true", help="Increment [app].build by +1")
    args = ap.parse_args()
    return sync_all_platforms(pathlib.Path(args.project).resolve(), args.new_version, args.bump_build)


if __name__ == "__main__":
    raise SystemExit(main())
