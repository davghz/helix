#!/var/jb/usr/bin/bash
# Build and run the hook engine's on-device test as mobile. Writes only to $OUT.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${HX_OUT:-/var/jb/tmp/hxhook/out}
mkdir -p "$OUT"
export TMPDIR="$OUT"
CC=(clang-16 -isysroot /var/jb/usr/share/SDKs/iPhoneOS.sdk -arch arm64 -O2 -Wall -ISources)
"${CC[@]}" -o "$OUT/hxhooktest" Tests/hook/HXHookDeviceTest.c Tests/hook/HXRelocFixtures.s \
    Tests/hook/HXHookDeviceFixtures.s Sources/HXHookArm64.c Sources/HXHookPatch.c Sources/HXHook.c \
    Sources/HXHookSymbols.c Sources/HXHookRebind.c Sources/HelixSubstrate.c Sources/HelixLibhooker.c \
    -framework CoreFoundation -lobjc
ldid -S "$OUT/hxhooktest"
for fixture in HXInterposeFixture HXInterposeLate; do
    "${CC[@]}" -dynamiclib -o "$OUT/$fixture.dylib" "Tests/hook/$fixture.c"
    ldid -S "$OUT/$fixture.dylib"
done
export HX_FIXTURE_DIR="$OUT"
offset=$("$OUT/hxhooktest" --cf-offset)
names=$(python3 Tests/hook/cache_locals.py "$offset" 6)
echo "CoreFoundation cache offset $offset; local symbols: $names"
"$OUT/hxhooktest" $names
