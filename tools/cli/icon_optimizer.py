#!/usr/bin/env python3
"""
PixelZero Icon & Splash Optimizer — generates Android Adaptive Icons (API 26+),
legacy/round mipmaps, Play Store 512px icon, native Android/iOS splash resources,
iOS Assets.xcassets/AppIcon.appiconset/Contents.json, Apple iOS 26/27 AppIcon.icon/icon.json,
and (optionally via --app-header) an embedded 128px in-app logo C++ header.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import sys
from typing import Optional, Tuple

ANDROID_LEGACY_DENSITIES = {
    "mipmap-mdpi": 48,
    "mipmap-hdpi": 72,
    "mipmap-xhdpi": 96,
    "mipmap-xxhdpi": 144,
    "mipmap-xxxhdpi": 192,
}

ANDROID_ADAPTIVE_DENSITIES = {
    "mipmap-mdpi": 108,
    "mipmap-hdpi": 162,
    "mipmap-xhdpi": 216,
    "mipmap-xxhdpi": 324,
    "mipmap-xxxhdpi": 432,
}


def _sample_edge_background_hex(img) -> Tuple[str, Tuple[int, int, int]]:
    w, h = img.size
    pixels = img.load()
    samples = []
    for frac in (0.04, 0.07, 0.10):
        dx = max(1, int(w * frac))
        dy = max(1, int(h * frac))
        for step in range(24):
            t = step / 23.0
            pts = [
                (int(dx + t * (w - 2 * dx)), dy),
                (int(dx + t * (w - 2 * dx)), h - 1 - dy),
                (dx, int(dy + t * (h - 2 * dy))),
                (w - 1 - dx, int(dy + t * (h - 2 * dy))),
            ]
            for x, y in pts:
                r, g, b, a = pixels[x, y]
                if a >= 220:
                    samples.append((r, g, b))
    if not samples:
        return "#0B0B0D", (11, 11, 13)
    rs = sorted(c[0] for c in samples)
    gs = sorted(c[1] for c in samples)
    bs = sorted(c[2] for c in samples)
    mid = len(samples) // 2
    rgb = (rs[mid], gs[mid], bs[mid])
    return f"#{rgb[0]:02X}{rgb[1]:02X}{rgb[2]:02X}", rgb


def _parse_hex_color(hex_str: str) -> Tuple[str, Tuple[int, int, int]]:
    clean = hex_str.strip().lstrip("#")
    if len(clean) == 8:
        clean = clean[2:]
    if len(clean) != 6:
        raise ValueError(f"Invalid hex color: {hex_str}")
    r, g, b = int(clean[0:2], 16), int(clean[2:4], 16), int(clean[4:6], 16)
    return f"#{r:02X}{g:02X}{b:02X}", (r, g, b)


def _trim_visible(img, alpha_threshold: int = 16):
    """Trim to the visible artwork and drop near-transparent palette dither specks.

    Palette PNGs often carry alpha 1..15 noise along the borders, which makes a plain
    ``getbbox()`` report the full canvas and defeats centering/fitting.
    """
    alpha = img.getchannel("A").point(lambda a: 0 if a < alpha_threshold else a)
    bbox = alpha.getbbox()
    if not bbox:
        return img
    trimmed = img.crop(bbox)
    trimmed.putalpha(alpha.crop(bbox))
    return trimmed


def _is_full_bleed_plate(img) -> bool:
    small = img.resize((64, 64))
    alpha = small.getchannel("A")
    px = alpha.load()
    opaque = sum(1 for y in range(64) for x in range(64) if px[x, y] >= 200)
    if (opaque / (64.0 * 64.0)) < 0.72:
        return False
    # Circular / rounded transparent-background glyphs leave the corners empty; only a
    # true full-bleed plate keeps all four corners opaque.
    return all(px[cx, cy] >= 200 for cx, cy in ((1, 1), (62, 1), (1, 62), (62, 62)))


def _make_circular_mask(size: int):
    from PIL import Image, ImageDraw
    big = size * 4
    mask = Image.new("L", (big, big), 0)
    draw = ImageDraw.Draw(mask)
    draw.ellipse((0, 0, big - 1, big - 1), fill=255)
    return mask.resize((size, size), Image.Resampling.LANCZOS)


def _render_fitted_canvas(src_rgba, canvas_px: int, fill_ratio: float, bg_rgba: Optional[Tuple[int, int, int, int]]):
    from PIL import Image, ImageFilter
    canvas = Image.new("RGBA", (canvas_px, canvas_px), bg_rgba if bg_rgba else (0, 0, 0, 0))
    target_px = max(1, int(round(canvas_px * fill_ratio)))
    sw, sh = src_rgba.size
    scale = min(target_px / sw, target_px / sh)
    nw = max(1, int(round(sw * scale)))
    nh = max(1, int(round(sh * scale)))
    resized = src_rgba.resize((nw, nh), Image.Resampling.LANCZOS)
    if canvas_px <= 192:
        resized = resized.filter(ImageFilter.UnsharpMask(radius=0.6, percent=55, threshold=3))
    ox = (canvas_px - nw) // 2
    oy = (canvas_px - nh) // 2
    canvas.alpha_composite(resized, (ox, oy))
    return canvas


def optimize_framework_logo(src: pathlib.Path, out_png: pathlib.Path) -> bool:
    from PIL import Image
    raw = Image.open(src).convert("RGBA")
    trimmed = _trim_visible(raw)
    out_png.parent.mkdir(parents=True, exist_ok=True)
    fitted = _render_fitted_canvas(trimmed, 512, 0.94, None)
    fitted.save(out_png, format="PNG", optimize=True, compress_level=9)
    print(f"[PixelZero logo] Optimized {src.name} ({src.stat().st_size} B) -> {out_png} ({out_png.stat().st_size} B)")
    return True


def optimize_project_icons(
    project_root: pathlib.Path,
    icon_source: Optional[pathlib.Path] = None,
    bg_color_hex: Optional[str] = None,
    splash_bg_hex: str = "#000000",
    foreground_scale: Optional[float] = None,
    android_res_subpath: str = "android/res",
    embed_header: Optional[pathlib.Path] = None,
) -> bool:
    try:
        from PIL import Image as PilImage
    except ImportError:
        print("[PixelZero icons] Pillow not installed; install with `pip install pillow`.", file=sys.stderr)
        return False

    if icon_source is None or not icon_source.is_file():
        print("[PixelZero icons] Source icon not found.", file=sys.stderr)
        return False

    raw = PilImage.open(icon_source).convert("RGBA")
    trimmed = _trim_visible(raw)

    full_bleed = _is_full_bleed_plate(trimmed)
    if bg_color_hex:
        bg_hex, bg_rgb = _parse_hex_color(bg_color_hex)
    else:
        bg_hex, bg_rgb = _sample_edge_background_hex(trimmed)

    adaptive_ratio = max(0.45, min(0.95, float(foreground_scale))) if foreground_scale is not None else 0.74

    res_dir = project_root / android_res_subpath

    # 1. Android Adaptive Foreground (108dp across all 5 densities)
    for folder, px in ANDROID_ADAPTIVE_DENSITIES.items():
        out_dir = res_dir / folder
        out_dir.mkdir(parents=True, exist_ok=True)
        fg = _render_fitted_canvas(trimmed, px, adaptive_ratio, None)
        fg.save(out_dir / "ic_launcher_foreground.png", format="PNG", optimize=True)

    # 2. Android Legacy & Round Mipmaps
    for folder, px in ANDROID_LEGACY_DENSITIES.items():
        out_dir = res_dir / folder
        out_dir.mkdir(parents=True, exist_ok=True)
        legacy_fill = 1.0 if full_bleed else 0.96
        legacy_bg = None
        legacy = _render_fitted_canvas(trimmed, px, legacy_fill, legacy_bg)
        legacy.save(out_dir / "ic_launcher.png", format="PNG", optimize=True)

        round_img = _render_fitted_canvas(trimmed, px, 1.0, (bg_rgb[0], bg_rgb[1], bg_rgb[2], 255))
        round_img.putalpha(_make_circular_mask(px))
        round_img.save(out_dir / "ic_launcher_round.png", format="PNG", optimize=True)

    # 3. Android Adaptive Icon XMLs + Native Splash Screen Drawables & Themes (API 26+ & API 31+)
    anydpi_dir = res_dir / "mipmap-anydpi-v26"
    anydpi_dir.mkdir(parents=True, exist_ok=True)
    adaptive_xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
        '    <background android:drawable="@color/ic_launcher_background" />\n'
        '    <foreground android:drawable="@mipmap/ic_launcher_foreground" />\n'
        '</adaptive-icon>\n'
    )
    (anydpi_dir / "ic_launcher.xml").write_text(adaptive_xml, encoding="utf-8")
    (anydpi_dir / "ic_launcher_round.xml").write_text(adaptive_xml, encoding="utf-8")

    # Native splash logo (512x512 with 56% safe inset so Android 12+ circular mask never clips)
    drawable_nodpi_dir = res_dir / "drawable-nodpi"
    drawable_nodpi_dir.mkdir(parents=True, exist_ok=True)
    splash_logo = _render_fitted_canvas(trimmed, 512, 0.56, None)
    splash_logo.save(drawable_nodpi_dir / "splash_logo.png", format="PNG", optimize=True)

    drawable_dir = res_dir / "drawable"
    drawable_dir.mkdir(parents=True, exist_ok=True)
    (drawable_dir / "launch_background.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<layer-list xmlns:android="http://schemas.android.com/apk/res/android">\n'
        '    <item android:drawable="@color/pixelzero_splash_bg" />\n'
        '    <item>\n'
        '        <bitmap\n'
        '            android:gravity="center"\n'
        '            android:src="@drawable/splash_logo" />\n'
        '    </item>\n'
        '</layer-list>\n',
        encoding="utf-8",
    )

    values_dir = res_dir / "values"
    values_dir.mkdir(parents=True, exist_ok=True)
    (values_dir / "ic_launcher_background.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<resources>\n'
        f'    <color name="ic_launcher_background">{bg_hex}</color>\n'
        f'    <color name="pixelzero_splash_bg">{splash_bg_hex}</color>\n'
        '</resources>\n',
        encoding="utf-8",
    )
    (values_dir / "styles.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<resources>\n'
        '    <style name="Theme.PixelZero.Launch" parent="@android:style/Theme.DeviceDefault.NoActionBar">\n'
        '        <item name="android:windowBackground">@drawable/launch_background</item>\n'
        '        <item name="android:statusBarColor">@android:color/transparent</item>\n'
        '        <item name="android:navigationBarColor">@android:color/transparent</item>\n'
        '    </style>\n'
        '</resources>\n',
        encoding="utf-8",
    )

    values_v31_dir = res_dir / "values-v31"
    values_v31_dir.mkdir(parents=True, exist_ok=True)
    (values_v31_dir / "styles.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<resources>\n'
        '    <style name="Theme.PixelZero.Launch" parent="@android:style/Theme.DeviceDefault.NoActionBar">\n'
        '        <item name="android:windowBackground">@color/pixelzero_splash_bg</item>\n'
        '        <item name="android:windowSplashScreenBackground">@color/pixelzero_splash_bg</item>\n'
        '        <item name="android:windowSplashScreenAnimatedIcon">@drawable/splash_logo</item>\n'
        '        <item name="android:statusBarColor">@android:color/transparent</item>\n'
        '        <item name="android:navigationBarColor">@android:color/transparent</item>\n'
        '    </style>\n'
        '</resources>\n',
        encoding="utf-8",
    )

    # 4. iOS Assets.xcassets/AppIcon.appiconset/Contents.json + Apple iOS 26/27 AppIcon.icon/icon.json
    ios_dir = project_root / "ios"
    xcassets_dir = ios_dir / "Assets.xcassets"
    appicon_dir = xcassets_dir / "AppIcon.appiconset"
    appicon_dir.mkdir(parents=True, exist_ok=True)
    (xcassets_dir / "Contents.json").write_text(
        json.dumps({"info": {"author": "pixelzero-icon-optimizer", "version": 1}}, indent=2) + "\n",
        encoding="utf-8",
    )
    ios_icon_1024 = _render_fitted_canvas(
        trimmed, 1024, 1.0, (bg_rgb[0], bg_rgb[1], bg_rgb[2], 255)
    ).convert("RGB")
    ios_icon_1024.save(appicon_dir / "AppIcon-1024.png", format="PNG", optimize=True)
    for fname, px in [
        ("AppIcon-60@2x.png", 120),
        ("AppIcon-60@3x.png", 180),
        ("AppIcon-76@2x.png", 152),
        ("AppIcon-83.5@2x.png", 167),
    ]:
        ios_icon_1024.resize((px, px), PilImage.Resampling.LANCZOS).save(appicon_dir / fname, format="PNG", optimize=True)

    contents = {
        "images": [
            {"filename": "AppIcon-60@2x.png", "idiom": "iphone", "scale": "2x", "size": "60x60"},
            {"filename": "AppIcon-60@3x.png", "idiom": "iphone", "scale": "3x", "size": "60x60"},
            {"filename": "AppIcon-76@2x.png", "idiom": "ipad", "scale": "2x", "size": "76x76"},
            {"filename": "AppIcon-83.5@2x.png", "idiom": "ipad", "scale": "2x", "size": "83.5x83.5"},
            {"filename": "AppIcon-1024.png", "idiom": "ios-marketing", "scale": "1x", "size": "1024x1024"},
            {"filename": "AppIcon-1024.png", "idiom": "universal", "platform": "ios", "size": "1024x1024"},
        ],
        "info": {"author": "pixelzero-icon-optimizer", "version": 1},
    }
    (appicon_dir / "Contents.json").write_text(json.dumps(contents, indent=2) + "\n", encoding="utf-8")

    # Apple iOS 26/27 Icon Composer (.icon bundle with Liquid Glass layer)
    icon_composer_dir = ios_dir / "AppIcon.icon"
    icon_assets_dir = icon_composer_dir / "Assets"
    icon_assets_dir.mkdir(parents=True, exist_ok=True)
    _render_fitted_canvas(trimmed, 1024, 0.72, None).save(icon_assets_dir / "glyph.png", format="PNG", optimize=True)
    icon_composer_json = {
        "fill": {
            "solid": f"srgb:{bg_rgb[0] / 255.0:.5f},{bg_rgb[1] / 255.0:.5f},{bg_rgb[2] / 255.0:.5f},1.00000"
        },
        "groups": [
            {
                "layers": [{"glass": True, "image-name": "glyph.png", "name": "PixelZeroGlyph"}],
                "shadow": {"kind": "neutral", "opacity": 0.45},
                "translucency": {"enabled": True, "value": 0.5},
            }
        ],
        "supported-platforms": {"circles": ["watchOS"], "squares": "shared"},
    }
    (icon_composer_dir / "icon.json").write_text(json.dumps(icon_composer_json, indent=2) + "\n", encoding="utf-8")

    # 4b. Windows multi-size .ico + app.rc (with version info from app.toml)
    win_dir = project_root / "windows"
    win_dir.mkdir(parents=True, exist_ok=True)
    ico_base = _render_fitted_canvas(trimmed, 256, 0.96, None)
    ico_base.save(
        win_dir / "app_icon.ico",
        format="ICO",
        sizes=[(16, 16), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)],
    )
    app_name = project_root.name
    app_ver = "1.0.0"
    app_build = "1"
    toml_path = project_root / "app.toml"
    if toml_path.is_file():
        in_app = False
        for raw_ln in toml_path.read_text(encoding="utf-8", errors="ignore").splitlines():
            ln = raw_ln.strip()
            if ln.startswith("["):
                in_app = (ln == "[app]")
            elif in_app and "=" in ln:
                k, v = [p.strip() for p in ln.split("=", 1)]
                v = v.strip('"').strip("'")
                if k == "name" and v:
                    app_name = v
                elif k == "version" and v:
                    app_ver = v
                elif k == "build" and v.isdigit():
                    app_build = v
    ver_parts = (app_ver.split(".") + ["0", "0", "0"])[:3]
    ver_csv = f"{ver_parts[0]},{ver_parts[1]},{ver_parts[2]},{app_build}"
    (win_dir / "app.rc").write_text(
        f'IDI_ICON1 ICON "app_icon.ico"\n'
        f'1 VERSIONINFO\n'
        f'FILEVERSION {ver_csv}\n'
        f'PRODUCTVERSION {ver_csv}\n'
        f'BEGIN\n'
        f'  BLOCK "StringFileInfo"\n'
        f'  BEGIN\n'
        f'    BLOCK "040904B0"\n'
        f'    BEGIN\n'
        f'      VALUE "FileDescription", "{app_name}"\n'
        f'      VALUE "ProductName", "{app_name}"\n'
        f'      VALUE "FileVersion", "{app_ver}.{app_build}"\n'
        f'      VALUE "ProductVersion", "{app_ver}"\n'
        f'    END\n'
        f'  END\n'
        f'  BLOCK "VarFileInfo"\n'
        f'  BEGIN\n'
        f'    VALUE "Translation", 0x409, 1200\n'
        f'  END\n'
        f'END\n',
        encoding="utf-8",
    )

    # 5. Optional embedded in-app logo header (e.g. aeri::kAppLogoPng)
    if embed_header is not None:
        _emit_embedded_header(trimmed, embed_header)

    print(f"[PixelZero icons] Generated Android Adaptive + Splash + iOS AppIcon + Windows .ico/.rc (bg={bg_hex}, v{app_ver}+{app_build})")
    return True


def _emit_embedded_header(trimmed, out_path: pathlib.Path, size: int = 128, fill_ratio: float = 0.96) -> None:
    import io
    from PIL import Image as PilImage

    icon = _render_fitted_canvas(trimmed, size, fill_ratio, None)
    buf = io.BytesIO()
    icon.save(buf, format="PNG", optimize=True, compress_level=9)
    data = buf.getvalue()

    rows = []
    for i in range(0, len(data), 16):
        rows.append("    " + ", ".join(f"0x{b:02X}" for b in data[i:i + 16]) + ",")
    header = (
        "#pragma once\n"
        "#include <cstddef>\n"
        "#include <cstdint>\n\n"
        "namespace aeri {\n"
        f"inline constexpr size_t kAppLogoPngSize = {len(data)};\n"
        "inline constexpr uint8_t kAppLogoPng[] = {\n"
        + "\n".join(rows) + "\n"
        "};\n"
        "} // namespace aeri\n"
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(header, encoding="utf-8", newline="\n")
    print(f"[PixelZero icons] Embedded {size}x{size} in-app logo -> {out_path} ({len(data)} B PNG)")


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="PixelZero Adaptive Icon & Splash Optimizer")
    parser.add_argument("--project", default=".", help="Project root directory")
    parser.add_argument("--source", required=True, help="Source PNG/JPG/WebP logo")
    parser.add_argument("--out-logo", default=None, help="Optional optimized 512px PNG output path")
    parser.add_argument("--bg", default=None, help="Adaptive background hex color")
    parser.add_argument("--splash-bg", default="#000000", help="Native splash background hex color")
    parser.add_argument("--android-res", default="android/res", help="Relative Android res path")
    parser.add_argument("--app-header", default=None,
                        help="Optional C++ header output for the embedded 128px in-app logo (aeri::kAppLogoPng)")
    args = parser.parse_args(argv)

    src = pathlib.Path(args.source).resolve()
    if args.out_logo:
        optimize_framework_logo(src, pathlib.Path(args.out_logo).resolve())
    ok = optimize_project_icons(
        pathlib.Path(args.project).resolve(),
        icon_source=src,
        bg_color_hex=args.bg,
        splash_bg_hex=args.splash_bg,
        android_res_subpath=args.android_res,
        embed_header=pathlib.Path(args.app_header).resolve() if args.app_header else None,
    )
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
