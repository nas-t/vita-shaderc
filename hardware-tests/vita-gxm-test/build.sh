#!/bin/sh
# Builds vsc-gxm-test.vpk. VITASDK must be set; $1 is the output folder.
set -e
cd "$(dirname "$0")"
OUT=${1:-build}
mkdir -p "$OUT"
B="$VITASDK/bin"
"$B/arm-vita-eabi-g++" -O2 -std=c++17 -Wall -Wl,-q main.cpp -o "$OUT/app.elf" \
  -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub -lSceSysmem_stub -lSceKernelThreadMgr_stub -lScePower_stub
"$B/arm-vita-eabi-strip" -g "$OUT/app.elf"
"$B/vita-elf-create" "$OUT/app.elf" "$OUT/app.velf" > /dev/null
"$B/vita-make-fself" "$OUT/app.velf" "$OUT/eboot.bin" > /dev/null
"$B/vita-mksfoex" -s TITLE_ID=VSCT00001 "vita-shaderc test" "$OUT/param.sfo"
"$B/vita-pack-vpk" -s "$OUT/param.sfo" -b "$OUT/eboot.bin" "$OUT/vsc-gxm-test.vpk"
