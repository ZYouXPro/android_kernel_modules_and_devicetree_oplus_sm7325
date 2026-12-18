#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

KSRC=/home/zyoux/kernel/sm7325-6.18
KOUT="$KSRC/out-sm7325"
MREPO=/home/zyoux/kernel/android_kernel_modules_and_devicetree_oplus_sm7325
WIN_OUT=/mnt/c/Users/ZYOUX/.gemini/antigravity/scratch/sm7325-6.18-out
PACK_BOOT=/mnt/c/Users/ZYOUX/.gemini/antigravity/brain/472fa839-5c09-4da2-a85e-6c02d7e2981c/scratch/pack_stage353.py

export KBUILD_GENDWARFKSYMS_STABLE=1
export PATH="/usr/sbin:/sbin:$PATH"

KREV=$(git -C "$KSRC" rev-parse --short HEAD)
if grep -q "^CONFIG_ARM64_16K_PAGES=y" "$KOUT/.config"; then
    PAGE_SZ=16k
elif grep -q "^CONFIG_ARM64_64K_PAGES=y" "$KOUT/.config"; then
    PAGE_SZ=64k
else
    PAGE_SZ=4k
fi
LOCALVER="-g${KREV}-zyoux-${PAGE_SZ}"

echo "=== Step 1: Rebuild kernel + 70 GKI modules with LOCALVERSION=$LOCALVER ==="
cd "$KSRC"
make O="$KOUT" ARCH=arm64 CC=clang-21 LD=ld.lld-21 LLVM=1 LLVM_IAS=1 LOCALVERSION="$LOCALVER" -j24 Image modules
REL=$(cat "$KOUT/include/config/kernel.release")
echo "Kernel release: $REL"

echo "=== Step 2: Pack K9s boot.img ==="
python3 "$PACK_BOOT"
mv -f "$WIN_OUT/boot-k9s-6.18-stage3.53-rec-sepolicy-fwload.img" "$WIN_OUT/boot-k9s-6.18-r407-gki2.img"

echo "=== Step 3: Build external K9s modules (msm-vidc, martini_fengchi, sm7325_odm) ==="
EXT_STAGE=$(mktemp -d /tmp/sm7325-ext-XXXXXX)
trap 'rm -rf "$EXT_STAGE"' EXIT

build_ext() {
    local name=$1
    shift
    local bdir="$EXT_STAGE/$name"
    mkdir -p "$bdir"
    cp "$MREPO/modules/$name/Makefile" "$bdir/"
    if [[ "$name" == "vidc" ]]; then
        mkdir -p "$bdir/vidc"
        cp "$MREPO/modules/vidc/vidc/"*.[ch] "$bdir/vidc/"
    else
        cp "$MREPO/modules/$name/"*.c "$bdir/"
    fi
    make -C "$KSRC" O="$KOUT" M="$bdir" \
        ARCH=arm64 CC=clang-21 LD=ld.lld-21 LLVM=1 LLVM_IAS=1 LOCALVERSION="$LOCALVER" \
        CONFIG_MODULE_SIG_ALL=n -j24 "$@" modules
    cp "$bdir/"*.ko "$EXT_STAGE/"
}

build_ext vidc CONFIG_MSM_VIDC_V4L2=m
build_ext fengchi
build_ext odm_sm7325

strip_and_sign() {
    local ko=$1
    llvm-strip-21 --strip-debug "$ko"
    "$KOUT/scripts/sign-file" sha1 "$KOUT/certs/signing_key.pem" "$KOUT/certs/signing_key.x509" "$ko"
}

echo "=== Step 4: Populate system_dlkm, vendor_dlkm, odm_dlkm module trees ==="
# Clean old Martini .ko files
rm -f "$MREPO/dlkm/system_dlkm/lib/modules/"*.ko
rm -f "$MREPO/dlkm/vendor_dlkm/lib/modules/"*.ko
rm -f "$MREPO/dlkm/odm_dlkm/lib/modules/"*.ko

# 4a. system_dlkm (70 generic GKI modules)
while IFS= read -r relpath; do
    [[ -z "$relpath" ]] && continue
    dst="$MREPO/dlkm/system_dlkm/lib/modules/$(basename "$relpath")"
    cp "$KOUT/$relpath" "$dst"
    strip_and_sign "$dst"
done < "$MREPO/dlkm/system.modules"

# 4b. vendor_dlkm (msm-vidc.ko + martini_fengchi.ko)
for ko in msm-vidc.ko martini_fengchi.ko; do
    dst="$MREPO/dlkm/vendor_dlkm/lib/modules/$ko"
    cp "$EXT_STAGE/$ko" "$dst"
    strip_and_sign "$dst"
done

# 4c. odm_dlkm (sm7325_odm.ko)
dst="$MREPO/dlkm/odm_dlkm/lib/modules/sm7325_odm.ko"
cp "$EXT_STAGE/sm7325_odm.ko" "$dst"
strip_and_sign "$dst"

echo "=== Step 5: Generate depmod metadata for all 3 DLKM partitions ==="
gen_depmod() {
    local part=$1
    local mdir="$MREPO/dlkm/$part/lib/modules"
    local tmpb="$EXT_STAGE/depmod-$part"
    mkdir -p "$tmpb/lib/modules/$REL"
    cp "$mdir/"*.ko "$tmpb/lib/modules/$REL/"
    depmod -b "$tmpb" -a "$REL"
    # Normalize modules.dep / alias / softdep to flat basenames
    python3 - "$tmpb/lib/modules/$REL" "$mdir" "$part" << 'PY'
import sys
from pathlib import Path
src = Path(sys.argv[1])
dst = Path(sys.argv[2])
part = sys.argv[3]

# modules.dep (flat basenames)
dep_lines = []
for line in (src / "modules.dep").read_text().splitlines():
    if not line.strip():
        continue
    lhs, _, rhs = line.partition(":")
    lbase = Path(lhs.strip()).name
    rbases = [Path(x.strip()).name for x in rhs.split() if x.strip()]
    dep_lines.append(f"{lbase}:" + (" " + " ".join(rbases) if rbases else ""))
(dst / "modules.dep").write_text("\n".join(sorted(dep_lines)) + "\n")

for fn in ("modules.alias", "modules.softdep"):
    (dst / fn).write_text((src / fn).read_text())
(dst / "modules.blocklist").write_text("")
if part == "system_dlkm":
    (dst / "modules.load").write_text("")
else:
    kos = sorted(p.name for p in dst.glob("*.ko"))
    (dst / "modules.load").write_text("\n".join(kos) + "\n")
PY
}

gen_depmod system_dlkm
gen_depmod vendor_dlkm
gen_depmod odm_dlkm

echo "=== Step 6: Update vendor_dlkm fs_config & dlkm/SHA256SUMS ==="
cat > "$MREPO/dlkm/vendor_dlkm/etc/fs_config_files" << 'EOF'
vendor_dlkm/etc/build.prop 0 0 0644
vendor_dlkm/etc/fs_config_dirs 0 0 0644
vendor_dlkm/etc/fs_config_files 0 0 0644
vendor_dlkm/lib/modules/martini_fengchi.ko 0 0 0644
vendor_dlkm/lib/modules/modules.alias 0 0 0644
vendor_dlkm/lib/modules/modules.blocklist 0 0 0644
vendor_dlkm/lib/modules/modules.dep 0 0 0644
vendor_dlkm/lib/modules/modules.load 0 0 0644
vendor_dlkm/lib/modules/modules.softdep 0 0 0644
vendor_dlkm/lib/modules/msm-vidc.ko 0 0 0644
EOF

cd "$MREPO/dlkm"
(
    LC_ALL=C find system_dlkm vendor_dlkm odm_dlkm -type f | sort | xargs sha256sum
) > SHA256SUMS

echo "=== Step 7: Run dlkm/verify.py (vermagic + ALL symbol CRCs!) ==="
python3 "$MREPO/dlkm/verify.py" "$KOUT"

echo "=== Step 8: Pack & fsck.erofs all 3 DLKM EROFS images ==="
REPACK="$EXT_STAGE/repack"
bash "$MREPO/dlkm/pack.sh" "$REPACK"

echo "=== Step 9: Publish artifacts to prebuilt/ and Windows output folder ==="
PREBUILT="$MREPO/prebuilt/$REL/r407"
WIN_GKI="$WIN_OUT/gki2-r407"
mkdir -p "$PREBUILT" "$WIN_GKI/init"
cp "$REPACK/images/"*.img "$PREBUILT/"
cp "$KOUT/arch/arm64/boot/dts/qcom/sm7325-oppo-walle.dtb" "$PREBUILT/sm7325-oppo-walle-r407.dtb"
(cd "$PREBUILT" && sha256sum *.img *.dtb > SHA256SUMS)

cp "$REPACK/images/"*.img "$WIN_GKI/"
cp "$KOUT/arch/arm64/boot/dts/qcom/sm7325-oppo-walle.dtb" "$WIN_GKI/sm7325-oppo-walle-r407.dtb"
cp "$MREPO/dlkm/fstab.sm7325" "$WIN_GKI/"
cp "$MREPO/dlkm/init/sm7325-vendor-dlkm.rc" "$WIN_GKI/init/"
cp "$MREPO/dlkm/init/android.hardware.power-service.rc.fragment" "$WIN_GKI/init/"
cp "$MREPO/dlkm/init/vendor.qti.media.c2@1.0-service.rc.fragment" "$WIN_GKI/init/"
(cd "$WIN_GKI" && sha256sum *.img *.dtb > SHA256SUMS)

echo "=== FINAL ARTIFACTS ==="
ls -lh "$WIN_OUT/boot-k9s-6.18-r407-gki2.img" "$WIN_GKI/"*.img "$WIN_GKI/"*.dtb
echo "=== SHA256SUMS ==="
sha256sum "$WIN_OUT/boot-k9s-6.18-r407-gki2.img"
cat "$WIN_GKI/SHA256SUMS"
