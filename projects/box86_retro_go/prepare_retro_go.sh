#!/bin/sh
set -eu

cd "$(dirname "$0")"
revision=4ced120669750ca7228fd0414211430c1d923166
archive_sha=52fc91c52eb3b3c402e346dddeda2fab0831f322087c6bd4005b3754f8be582c
source_dir=build/retro-go-source
archive="build/retro-go-$revision.tar.gz"
patch_file=patches/bk7258.patch

patch_sha=$(sha256sum "$patch_file")
stamp="$revision ${patch_sha%% *}"
if [ -f "$source_dir/.box86-stamp" ] && [ "$(cat "$source_dir/.box86-stamp")" = "$stamp" ]; then
    exit 0
fi

mkdir -p build
stage=$(mktemp -d build/retro-go-stage.XXXXXX)
trap 'rm -rf "$stage"' EXIT
if [ ! -f "$archive" ]; then
    curl --fail --location --retry 2 --output "$stage/upstream.tar.gz" \
        "https://codeload.github.com/ducalex/retro-go/tar.gz/$revision"
    printf '%s  %s\n' "$archive_sha" "$stage/upstream.tar.gz" | sha256sum --check --status
    mv "$stage/upstream.tar.gz" "$archive"
fi
printf '%s  %s\n' "$archive_sha" "$archive" | sha256sum --check
mkdir "$stage/source"
tar -xzf "$archive" --strip-components=1 -C "$stage/source"
patch -s -d "$stage/source" -p1 < "$patch_file"
printf '%s\n' "$stamp" > "$stage/source/.box86-stamp"
rm -rf "$source_dir"
mv "$stage/source" "$source_dir"
