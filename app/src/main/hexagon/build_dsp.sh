#!/usr/bin/env bash
# Builds the Hexagon DSP library and the CPU-side call stub.
# Usage: build_dsp.sh <source dir> <assets dir> <stub dir>
# Writes <assets dir>/dsp/libunspektra_dsp_skel.so and the stub sources into <stub dir>.
# Without a Hexagon SDK it writes nothing and the app runs without the DSP.
set -euo pipefail
source_dir="$1"
assets_dir="$2"
stub_dir="$3"
sdk="${HEXAGON_SDK_ROOT:-}"
if [ -z "$sdk" ]; then
    sdk="$(ls -d "$HOME"/Qualcomm/Hexagon_SDK/* 2>/dev/null | sort -V | tail -n 1 || true)"
fi
rm -rf "$assets_dir" "$stub_dir"
mkdir -p "$assets_dir" "$stub_dir"
if [ -z "$sdk" ] || [ ! -x "$sdk/ipc/fastrpc/qaic/bin/qaic" ] || ! command -v clang >/dev/null || ! command -v ld.lld >/dev/null; then
    echo "Hexagon SDK or toolchain not found, building without the DSP"
    exit 0
fi
tools_include="$(ls -d "$sdk"/tools/HEXAGON_Tools/*/Tools/target/hexagon/include | tail -n 1)"
qurt="$(ls -d "$sdk"/rtos/qurt/computev* | sort -V | head -n 1)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
"$sdk/ipc/fastrpc/qaic/bin/qaic" -mdll -I "$sdk/incs" -I "$sdk/incs/stddef" \
    "$source_dir/unspektra_dsp.idl" -o "$work"
# v66 is the oldest DSP with 128-byte vectors; newer DSPs run v66 code unchanged.
flags=(--target=hexagon-unknown-none-elf -mcpu=hexagonv66 -mhvx -mhvx-length=128b -O3 -fPIC -G0
       -fvectorize -mllvm -hexagon-autohvx
       -I "$work" -I "$sdk/incs" -I "$sdk/incs/stddef" -I "$qurt/include/qurt" -I "$qurt/include/posix"
       -isystem "$tools_include")
for source in "$source_dir"/*.c; do
    clang "${flags[@]}" -c "$source" -o "$work/$(basename "$source" .c).o"
done
clang "${flags[@]}" -c "$work/unspektra_dsp_skel.c" -o "$work/unspektra_dsp_skel.o"
mkdir -p "$assets_dir/dsp"
# Older DSP loaders need page-aligned segments without RELRO.
ld.lld -shared -Bsymbolic -z norelro --no-rosegment --hash-style=sysv -z max-page-size=4096 \
    -z separate-loadable-segments -z nognustack -soname libunspektra_dsp_skel.so \
    "$work"/*.o -o "$assets_dir/dsp/libunspektra_dsp_skel.so"
cp "$work/unspektra_dsp.h" "$work/unspektra_dsp_stub.c" "$stub_dir/"
cp "$sdk"/incs/*.h "$sdk"/incs/stddef/*.h "$stub_dir/"
echo "Built Hexagon DSP library"
