#!/bin/sh
# tests/test_r10_ahead.c (it includes r10_ahead.c) in all modes, alone and with a second thread that writes notes (ARM64 under qemu, Linux or WSL).
# HEADERS: include folders with the NDK's GLES, KHR and vulkan headers, the launcher's native folder and build/render10
cd "$(dirname "$0")/.." || exit 2
OUT=${OUT:-/tmp/r10_ahead}
clang --target=aarch64-linux-gnu -std=gnu11 -O1 -g -w -fno-strict-aliasing -fwrapv -DRECOMP_X87_WINDOW -DRECOMP_CALL_DIAG -Itests/r10_mock $HEADERS -Iandroid/render10 -Iandroid/host \
    -Iandroid/runtime -o "$OUT" tests/test_r10_ahead.c -static -lpthread || exit 1
for seed in 1 2 3 4; do for mode in 0 1 2 3; do qemu-aarch64 "$OUT" $seed "${1:-300}" $mode || exit 1; done; qemu-aarch64 "$OUT" $seed "${1:-300}" 1 x || exit 1; done
