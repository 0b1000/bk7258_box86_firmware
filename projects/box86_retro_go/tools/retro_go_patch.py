#!/usr/bin/env python3
"""Prepare the patched Retro-Go source tree and regenerate bk7258.patch."""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


PROJECT_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = PROJECT_DIR.parent.parent
DEFAULT_RETRO_GO_DIR = REPO_ROOT / "third_party" / "retro-go"
DEFAULT_SOURCE_DIR = PROJECT_DIR / "build" / "retro-go-source"
DEFAULT_PATCH_FILE = PROJECT_DIR / "patches" / "bk7258.patch"
DEFAULT_MAKEFILE = PROJECT_DIR / "Makefile"


def git_rev_parse(repo_dir: Path) -> str:
    result = subprocess.run(
        ["git", "-C", str(repo_dir), "rev-parse", "--verify", "HEAD"],
        capture_output=True,
        text=True,
        check=True,
    )
    return result.stdout.strip()


def compute_stamp_hash(files: list[Path]) -> str:
    outer = hashlib.sha256()
    for path in files:
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        outer.update(f"{digest}  {path.name}\n".encode("utf-8"))
    return outer.hexdigest()


def ensure_submodule_ready(repo_dir: Path) -> None:
    if not (repo_dir / ".git").exists():
        print(
            "Retro-Go submodule is not initialized. "
            "Run `git submodule update --init --recursive` from the repository root.",
            file=sys.stderr,
        )
        raise SystemExit(1)


def extract_upstream(repo_dir: Path, revision: str, dest_dir: Path) -> None:
    dest_dir.mkdir(parents=True, exist_ok=True)
    archive = subprocess.run(
        ["git", "-C", str(repo_dir), "archive", revision],
        capture_output=True,
        check=True,
    )
    subprocess.run(
        ["tar", "-xmf", "-", "-C", str(dest_dir)],
        input=archive.stdout,
        check=True,
    )


def prepare_source(
    repo_dir: Path,
    source_dir: Path,
    patch_file: Path,
    makefile: Path,
    force: bool = False,
) -> int:
    ensure_submodule_ready(repo_dir)
    if not patch_file.is_file():
        print(f"Patch file not found: {patch_file}", file=sys.stderr)
        return 1

    revision = git_rev_parse(repo_dir)
    script_path = Path(__file__).resolve()
    stamp_hash = compute_stamp_hash([makefile, script_path, patch_file])
    stamp_name = f".box86-stamp-{revision}-{stamp_hash}"
    stamp_path = source_dir / stamp_name

    if not force and stamp_path.is_file():
        return 0

    build_dir = source_dir.parent
    build_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="retro-go-stage.", dir=build_dir) as tmp:
        stage_source = Path(tmp) / "source"
        extract_upstream(repo_dir, revision, stage_source)

        with patch_file.open("rb") as pf:
            subprocess.run(
                ["patch", "-s", "-d", str(stage_source), "-p1"],
                stdin=pf,
                check=True,
            )

        (stage_source / stamp_name).touch()

        if source_dir.exists():
            shutil.rmtree(source_dir)
        os.replace(stage_source, source_dir)

    print(f"Prepared {source_dir} ({revision[:7]}, patch {stamp_hash[:12]})")
    return 0


def update_patch(
    repo_dir: Path,
    source_dir: Path,
    patch_file: Path,
) -> int:
    ensure_submodule_ready(repo_dir)
    if not source_dir.is_dir():
        print(
            f"Patched source directory not found: {source_dir}. "
            "Run `make apply-patch` first.",
            file=sys.stderr,
        )
        return 1

    revision = git_rev_parse(repo_dir)
    with tempfile.TemporaryDirectory(prefix="retro-go-diff.") as tmp:
        orig_dir = Path(tmp) / "a"
        new_dir = Path(tmp) / "b"
        extract_upstream(repo_dir, revision, orig_dir)
        shutil.copytree(
            source_dir,
            new_dir,
            ignore=shutil.ignore_patterns(".box86-stamp-*"),
        )
        result = subprocess.run(
            [
                "git",
                "diff",
                "--no-index",
                "--src-prefix=",
                "--dst-prefix=",
                "--",
                "a",
                "b",
            ],
            cwd=tmp,
            capture_output=True,
        )
        if result.returncode not in (0, 1):
            sys.stderr.buffer.write(result.stderr)
            return result.returncode

        patch_file.parent.mkdir(parents=True, exist_ok=True)
        patch_file.write_bytes(result.stdout)

    print(f"Updated {patch_file} ({len(result.stdout)} bytes)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Prepare patched Retro-Go source tree or regenerate bk7258.patch."
    )
    parser.add_argument(
        "action",
        nargs="?",
        choices=("prepare", "update-patch"),
        default="prepare",
        help="Action to perform (default: prepare).",
    )
    parser.add_argument("--retro-go-dir", type=Path, default=DEFAULT_RETRO_GO_DIR)
    parser.add_argument("--source-dir", type=Path, default=DEFAULT_SOURCE_DIR)
    parser.add_argument("--patch-file", type=Path, default=DEFAULT_PATCH_FILE)
    parser.add_argument("--makefile", type=Path, default=DEFAULT_MAKEFILE)
    parser.add_argument(
        "--force",
        action="store_true",
        help="Rebuild build/retro-go-source even if the stamp file matches.",
    )
    args = parser.parse_args()

    if args.action == "prepare":
        return prepare_source(
            args.retro_go_dir.resolve(),
            args.source_dir.resolve(),
            args.patch_file.resolve(),
            args.makefile.resolve(),
            force=args.force,
        )
    return update_patch(
        args.retro_go_dir.resolve(),
        args.source_dir.resolve(),
        args.patch_file.resolve(),
    )


if __name__ == "__main__":
    raise SystemExit(main())
