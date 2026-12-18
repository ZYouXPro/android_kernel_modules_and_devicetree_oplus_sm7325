#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
output=${1:?Usage: bash dlkm/pack.sh OUTPUT_DIR}
mkdir -p "$output"
output=$(cd -- "$output" && pwd)
cd "$here"
sha256sum --quiet -c SHA256SUMS
export LC_ALL=C
umask 022

if ! command -v mkfs.erofs >/dev/null 2>&1 && [[ -x /home/zyoux/tools/erofs/usr/bin/mkfs.erofs ]]; then
    export PATH="/home/zyoux/tools/erofs/usr/bin:$PATH"
    export LD_LIBRARY_PATH="/home/zyoux/tools/erofs/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

# Stage on a native Linux filesystem so host mount permissions do not leak
# into EROFS. Publish the directory only after all three images pass fsck.
test ! -e "$output/images"
work=$(mktemp -d "$output/.dlkm.XXXXXXXX")
mkdir "$work/images"
for part in system_dlkm vendor_dlkm odm_dlkm; do
    case "$part" in
        system_dlkm) size=8388608 ;;
        vendor_dlkm) size=2097152 ;;
        odm_dlkm) size=262144 ;;
    esac
    tree="$work/$part"
    cp -R "$part" "$tree"
    find "$tree" -type d -exec chmod 0755 {} +
    find "$tree" -type f -exec chmod 0644 {} +
    image="$work/images/$part.img"
    mkfs.erofs --quiet -b4096 -zlz4hc,level=12 -T 1230768000 --all-root \
        --mount-point="/$part" --file-contexts="$here/file_contexts" "$image" "$tree"
    if (( $(stat -c %s "$image") > size )); then
        echo "$part exceeds $size bytes" >&2
        exit 1
    fi
    truncate -s "$size" "$image"
    fsck.erofs "$image"
done
(cd "$work/images" && sha256sum *.img > SHA256SUMS)
mv -T "$work/images" "$output/images"
echo "DLKM images ready in $output/images"
