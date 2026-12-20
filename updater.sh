#!/bin/bash
shopt -s nullglob

VER='v0.06s'
REF='main'
ZIP="fnirsi_1013d_updater ${VER}.zip"
DIR="fnirsi_1013d_updater ${VER}"
FW='firmware Atlan & PECO'

wget "https://github.com/Atlan4/Fnirsi1013D/raw/$REF/Verzia%201.xxx/DSO%201.xxx/backup%20dso/fnirsi_1013d_updater%20${VER}.zip" -O "$ZIP"
unzip "$ZIP" -d "$DIR"
patch -p0 < "fnirsi_1013d_updater_${VER}_esp32-c3_i2c.patch"
cd "$DIR/fnirsi_1013d_updater"
make clean && make -j$(nproc) build
BIN="$PWD/dist/Debug/GNU_ARM-Linux/fnirsi_1013d_scope.bin"

echo '------------------------------------------------------------------------------'
echo "BIN: $BIN"
[ -f "$BIN" ] || { echo "Build failed: $BIN not found"; exit 1; }
echo '------------------------------------------------------------------------------'

# --- choose the target volume ---
mounts=()
for d in /run/media/"$USER"/*/; do
  [ -d "$d$FW" ] && mounts+=("${d%/}")
done

PS3="Select the volume (number): "
select TARGET in "${mounts[@]}"; do
    [ -n "$TARGET" ] && break
    echo "Invalid choice."
done

# --- replace the updater file ---
rm -v "$TARGET/$FW"/updater\ v*esp.bin
cp -v "$BIN" "$TARGET/$FW/updater ${VER}esp.bin"
sync
eject "$TARGET"

cd ../..
rm -rf "$DIR" "$DIR.orig" "$ZIP"
