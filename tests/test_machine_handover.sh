#!/bin/sh
# tests/test_machine_handover.c (old and direct hand-over) and tests/test_quiet_polls.c, ARM64 under qemu (Linux or WSL).
# HEADERS: include folders with the NDK's GLES and vulkan headers and the generated API headers
cd "$(dirname "$0")/.." || exit 2
OUT=${OUT:-/tmp/machine_handover}
build() { out=$1; shift; clang --target=aarch64-linux-gnu -std=gnu11 -O1 -g -w -fno-strict-aliasing -fwrapv -DRECOMP_X87_WINDOW -DRECOMP_CALL_DIAG \
    -Itests/r10_mock $HEADERS -Iandroid/host -Iandroid/runtime -Itests -o "$out" "$@" -static -lpthread -lm || exit 1; }
build "$OUT" tests/test_machine_handover.c android/host/core_fight.c
build "$OUT.polls" tests/test_quiet_polls.c
for seed in 1 2 3 4; do for mode in 0 1; do
    BIOSHOCK_MACHINE_HANDOVER=$mode qemu-aarch64 "$OUT" $seed "${1:-300}" || exit 1
    BIOSHOCK_QUIET_POLLS=$mode qemu-aarch64 "$OUT.polls" $seed 60 || exit 1
done; done
