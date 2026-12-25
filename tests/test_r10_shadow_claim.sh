#!/bin/sh
# tests/test_r10_shadow_claim.c with the real r10_objects.c, r10_device.c and r10_claim.c (ARM64 under qemu, Linux or WSL).
# HEADERS: include folders with the NDK's GLES, KHR and vulkan headers, the launcher's native folder and build/render10
cd "$(dirname "$0")/.." || exit 2
OUT=${OUT:-/tmp/shadow_claim}
clang --target=aarch64-linux-gnu -std=gnu11 -O1 -g -w -fno-strict-aliasing -fwrapv -DRECOMP_X87_WINDOW -DRECOMP_CALL_DIAG -Itests/r10_mock $HEADERS -Iandroid/render10 -Iandroid/host \
    -Iandroid/runtime -o "$OUT" tests/test_r10_shadow_claim.c android/render10/r10_objects.c android/render10/r10_device.c android/render10/r10_claim.c android/render10/r10_ahead.c -static -Wl,--unresolved-symbols=ignore-all -lpthread -ldl -lm || exit 1
for seed in 1 2 3 4; do qemu-aarch64 "$OUT" "${1:-200000}" $seed || exit 1; done
