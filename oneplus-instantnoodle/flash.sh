#!/bin/bash
# Flash Ubuntu Touch (Halium 13) to slot A of a OnePlus 8 (instantnoodle).
#
# WIPES USERDATA. Replaces boot_a, dtbo_a, vbmeta_a, vendor_a, odm_a, system_a.
# Firmware partitions (abl, xbl, modem, ...) are NOT touched: they stay on
# OxygenOS 13.1.0.593. recovery_a is not touched (keeps fastbootd).
#
# Usage: ./flash.sh <lineage20-images-dir> <ut-images-dir>
#   phone must be in bootloader mode (fastboot devices shows it).
set -euo pipefail

L20="${1:?lineage 20 images dir (vendor.img odm.img vbmeta.img)}"
UT="${2:?UT images dir (boot.img dtbo.img system.img)}"

for f in "$L20/vendor.img" "$L20/odm.img" "$L20/vbmeta.img" \
         "$UT/boot.img" "$UT/dtbo.img" "$UT/system.img"; do
    [ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done

fastboot devices | grep -q fastboot || { echo "no device in fastboot" >&2; exit 1; }
[ "$(fastboot getvar product 2>&1 | awk '/^product:/{print $2}')" = "kona" ] || \
    { echo "product is not kona, refusing" >&2; exit 1; }

# bootloader stage
fastboot flash boot_a "$UT/boot.img"
fastboot flash dtbo_a "$UT/dtbo.img"
# fastboot 37 fails with "Failed to find AVB_MAGIC" on --disable-verity, so
# set the vbmeta header flags (offset 120) to 3 ourselves.
cp "$L20/vbmeta.img" "$UT/vbmeta-disabled.img"
printf '\x00\x00\x00\x03' | dd of="$UT/vbmeta-disabled.img" bs=1 seek=120 conv=notrunc status=none
fastboot flash vbmeta_a "$UT/vbmeta-disabled.img"
fastboot set_active a

# fastbootd stage (logical partitions in super)
fastboot reboot fastboot
sleep 5
fastboot wait-for-device 2>/dev/null || true
fastboot getvar is-userspace 2>&1 | grep -q "yes" || { echo "not in fastbootd" >&2; exit 1; }

# Free slot A group: UT does not use product/system_ext.
for p in product_a system_ext_a; do
    fastboot delete-logical-partition "$p" || true
done
fastboot flash vendor_a "$L20/vendor.img"
fastboot flash odm_a "$L20/odm.img"
fastboot flash system_a "$UT/system.img"

# Android 17 userdata is not usable by Android 13 / UT.
fastboot -w

fastboot reboot
echo "Done. Watch: dmesg -w on the host for the RNDIS interface, then ssh phablet@10.15.19.82"
