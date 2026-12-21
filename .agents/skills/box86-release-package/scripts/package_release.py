#!/usr/bin/env python3
"""Package BOX86 firmware binaries, attachments, READMEs, and CHANGELOG into a dated zip."""

import argparse
from datetime import datetime
from pathlib import Path
import sys
import zipfile


REPO_ROOT = Path(__file__).resolve().parents[4]
DEFAULT_OUTPUT_DIR = REPO_ROOT / "build" / "release"


def build_items(driver_path: Path | None) -> list[tuple[Path, str]]:
    items: list[tuple[Path, str]] = [
        (
            REPO_ROOT / "projects/box86_bilibili_tv/build/bk7258/box86_bilibili_tv/package/all-app.bin",
            "box86_bilibili_tv/all-app.bin",
        ),
        (
            REPO_ROOT / "projects/box86_bilibili_tv/fonts/bili-cjk-14.bin",
            "box86_bilibili_tv/bili-cjk-14.bin",
        ),
        (
            REPO_ROOT / "projects/box86_bilibili_tv/fonts/NOTO-OFL.txt",
            "box86_bilibili_tv/NOTO-OFL.txt",
        ),
        (
            REPO_ROOT / "projects/box86_bilibili_tv/tools/mjpeg_server.py",
            "box86_bilibili_tv/mjpeg_server.py",
        ),
        (
            REPO_ROOT / "projects/box86_bilibili_tv/USAGE.md",
            "box86_bilibili_tv/README.md",
        ),
        (
            REPO_ROOT / "projects/box86_usb_display/build/bk7258/box86_usb_display/package/all-app.bin",
            "box86_usb_display/all-app.bin",
        ),
    ]
    if driver_path is not None:
        items.append((driver_path, f"box86_usb_display/{driver_path.name}"))
    items.extend(
        [
            (
                REPO_ROOT / "projects/box86_usb_display/USAGE.md",
                "box86_usb_display/README.md",
            ),
            (
                REPO_ROOT / "projects/box86_retro_go/build/bk7258/box86_retro_go/package/all-app.bin",
                "box86_retro_go/all-app.bin",
            ),
            (
                REPO_ROOT / "projects/box86_retro_go/USAGE.md",
                "box86_retro_go/README.md",
            ),
        ]
    )
    return items


def main() -> int:
    parser = argparse.ArgumentParser(description="Build dated BOX86 firmware release zip.")
    parser.add_argument(
        "--changelog",
        type=Path,
        required=True,
        help="Path to the user-facing CHANGELOG.md content to include at the archive root.",
    )
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=DEFAULT_OUTPUT_DIR,
        help="Directory to write the zip archive into (default: build/release).",
    )
    parser.add_argument(
        "--date",
        default=datetime.now().strftime("%Y%m%d"),
        help="Date stamp in YYYYMMDD format (default: today).",
    )
    parser.add_argument(
        "--driver",
        type=Path,
        default=None,
        help="Optional path to Windows USB display driver installer to include.",
    )
    args = parser.parse_args()

    if not args.changelog.is_file():
        print(f"ERROR: changelog file not found: {args.changelog}", file=sys.stderr)
        return 1

    driver_path: Path | None = args.driver
    if driver_path is not None and not driver_path.is_file():
        print(f"ERROR: driver not found: {driver_path}", file=sys.stderr)
        return 1

    items = build_items(driver_path)
    missing = [src for src, _ in items if not src.is_file()]
    if missing:
        for path in missing:
            print(f"ERROR: missing required file: {path}", file=sys.stderr)
        return 1

    prefix = f"box86_firmware_{args.date}"
    args.output_dir.mkdir(parents=True, exist_ok=True)
    out_zip = args.output_dir / f"{prefix}.zip"

    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zf.write(args.changelog, f"{prefix}/CHANGELOG.md")
        for src_path, arc_name in items:
            zf.write(src_path, f"{prefix}/{arc_name}")

    with zipfile.ZipFile(out_zip, "r") as zf:
        bad = zf.testzip()
        if bad is not None:
            print(f"ERROR: corrupt zip entry: {bad}", file=sys.stderr)
            return 1
        for info in zf.infolist():
            print(f"{info.file_size:>10d}  {info.filename}")

    size_mib = out_zip.stat().st_size / (1024 * 1024)
    print(f"\nCreated: {out_zip} ({size_mib:.2f} MiB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
