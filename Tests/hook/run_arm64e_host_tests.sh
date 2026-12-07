#!/bin/sh
# Build and run the arm64e / PAC host test (Tests/hook/HXRelocArm64eTests.c) on
# an Apple Silicon Mac. Builds the relocator, test and fixtures under
# AddressSanitizer + UndefinedBehaviorSanitizer with -fno-sanitize-recover=all,
# then runs it.
#
#   arm64e  - exercises the real pointer-authentication paths.
#   arm64   - proves the same logic is identical and the device (arm64) path
#             is not regressed. The arm64e-only fixtures are left out here
#             (pacibsp/retab/braa are illegal on a non-PAC core).
#
# Writes only into $OUT (default: a mktemp dir). Never touches the repo tree.
set -eu

cd "$(dirname "$0")/../.."          # repo root
ROOT=$(pwd)
OUT=${HX_OUT:-$(mktemp -d /tmp/hx-arm64e.XXXXXX)}
mkdir -p "$OUT"

SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
WARN="-Wall -Wextra"
INC="-ISources"
TEST=Tests/hook/HXRelocArm64eTests.c
RELOC=Sources/HXHookArm64.c
SHARED_FIX=Tests/hook/HXRelocFixtures.s
AE_FIX=Tests/hook/HXRelocArm64eFixtures.s
# HXHook.c + HXHookPatch.c are the engine plumbing used only by the "plan a real
# arm64e prologue" check. They are compiled WITHOUT instrumentation (HXHookPatch
# has a naked mach-trap stub and a custom __TEXT,__hx_patch section that ASan
# must not rewrite) but are still linked under the sanitizer runtime below.

build_and_run() {
    arch=$1; shift
    extra_fix=$1; shift
    bin="$OUT/hxarm64e_$arch"
    echo "=== building $arch ==="
    # shellcheck disable=SC2086
    clang -arch "$arch" -O1 -g $WARN $INC -c Sources/HXHook.c      -o "$OUT/HXHook.o"
    # shellcheck disable=SC2086
    clang -arch "$arch" -O1 -g $WARN $INC -c Sources/HXHookPatch.c -o "$OUT/HXHookPatch.o"
    # shellcheck disable=SC2086
    clang -arch "$arch" -O1 -g $WARN $INC $SAN \
        -o "$bin" $TEST $RELOC $SHARED_FIX $extra_fix \
        "$OUT/HXHook.o" "$OUT/HXHookPatch.o"
    echo "=== running $arch ==="
    ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1 "$bin"
}

status=0
build_and_run arm64e "$AE_FIX" || status=$?
echo
build_and_run arm64  ""        || status=$?

echo
if [ "$status" -eq 0 ]; then
    echo "ALL arm64e host tests passed (sanitizer-clean)."
else
    echo "arm64e host tests FAILED (status $status)."
fi
exit "$status"
