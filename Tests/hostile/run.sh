#!/bin/sh
# Hostile-tweak test suite: compile the loader's input-handling modules
# (HXValidate, HXFilter, HXDiscover) with AddressSanitizer + UBSan against the
# real Sources/, then feed them malformed/malicious tweak inputs. A tweak is a
# partner Mach-O dylib plus a filter plist discovered in a package root; this
# suite attacks all three. It runs on any host (no jailbreak), matching the
# modules' "unit-tested in a host process" design. Exit 0 = all defenses held.
#
#   VITERS / FITERS   mutation-fuzz iteration counts (defaults below)
#   CC                compiler (default: clang)
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$HERE/../../Sources"
cd "$HERE"
CC=${CC:-clang}
SAN="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all"
VITERS=${VITERS:-100000}
FITERS=${FITERS:-20000}
fail=0
run() { # label cmd... ; records failure if the sanitized binary aborts
  label=$1; shift
  if ! "$@" >/tmp/hxh.$$ 2>&1; then echo "FAIL[$label] (exit $?)"; cat /tmp/hxh.$$; fail=1; fi
  cat /tmp/hxh.$$; rm -f /tmp/hxh.$$
}

echo "== build against $SRC (ASAN+UBSan) =="
$CC $SAN -I"$SRC" "$SRC/HXValidate.c" validate_driver.c -o validate_driver || exit 2
$CC $SAN -I"$SRC" "$SRC/HXValidate.c" fuzz_validate.c  -o fuzz_validate  || exit 2
$CC $SAN -I"$SRC" "$SRC/HXFilter.c"   filter_driver.c  -framework CoreFoundation -framework Foundation -o filter_driver || exit 2
$CC $SAN -I"$SRC" "$SRC/HXFilter.c"   fuzz_filter.c    -framework CoreFoundation -framework Foundation -o fuzz_filter   || exit 2
$CC $SAN -I"$SRC" "$SRC/HXDiscover.c" discover_driver.c -o discover_driver || exit 2
$CC $SAN -I"$SRC" "$SRC/HelixSubstrate.c" "$SRC/HelixLibhooker.c" objc_message_stubs.c \
  objc_message_driver.m -framework Foundation -lobjc -o objc_message_driver || exit 2
SAFEDIR=$(mktemp -d)
$CC $SAN -fblocks -I"$SRC" "$SRC/HXLoad.c" safemode_driver.c \
  -DHX_AUTO_SAFE_FLAG="\"$SAFEDIR/auto.safe\"" \
  -DHX_ELLEKIT_SAFE_FLAG="\"$SAFEDIR/ek.safe\"" \
  -DHX_MANUAL_SAFE_FLAG="\"$SAFEDIR/manual.safe\"" \
  -DHX_SAFE_MODE_FLAG="\"$SAFEDIR/safe_mode\"" \
  -framework CoreFoundation -lobjc -o safemode_driver || exit 2

echo "== generate adversarial corpora =="
python3 gen_macho.py >/dev/null || exit 2
python3 gen_filter.py >/dev/null || exit 2

echo "== Mach-O validator: structured cases (expect 3 valid accepted, rest rejected, no ASAN) =="
vout=$(ASAN_OPTIONS=abort_on_error=1 ./validate_driver corpus/*.bin 2>&1) || { echo "$vout"; echo "FAIL[validate-asan]"; fail=1; }
echo "$vout" | sort | sed 's/^/   /'
acc=$(printf '%s\n' "$vout" | grep -c '^r=1 ')
[ "$acc" = "3" ] || { echo "FAIL[validate]: expected 3 accepts, got $acc"; fail=1; }

echo "== filter parser: structured cases (no ASAN; NUL guard + type checks) =="
fout=$(ASAN_OPTIONS=abort_on_error=1 ./filter_driver fcorpus/* 2>&1) || { echo "FAIL[filter-asan]"; fail=1; }
echo "$fout" | sed 's/^/   /'
printf '%s\n' "$fout" | grep -q 'nul_class.plist' && printf '%s\n' "$fout" | grep 'nul_class' | grep -q 'r=-1' || { echo "FAIL[filter]: embedded-NUL class entry not rejected"; fail=1; }

echo "== discovery: adversarial directory scenarios =="
D=$(mktemp -d)
mkdir -p "$D/root" "$D/outside"
printf '<plist/>' >"$D/root/ok.plist";   printf 'X' >"$D/root/ok.dylib"
printf 'E' >"$D/outside/esc.plist"; ln -s "$D/outside/esc.plist" "$D/root/esc.plist"; printf 'X' >"$D/root/esc.dylib"
printf 'G' >"$D/root/grp.plist";    printf 'X' >"$D/root/grp.dylib"
chmod -R go-w "$D/root" 2>/dev/null; chmod 0664 "$D/root/grp.plist"
dout=$(ASAN_OPTIONS=abort_on_error=1 ./discover_driver "$D/root" 2>&1) || { echo "FAIL[discover-asan]"; fail=1; }
echo "$dout" | sed 's/^/   /'
printf '%s\n' "$dout" | grep -q 'outside tweak roots'  || { echo "FAIL[discover]: symlink escape not blocked"; fail=1; }
printf '%s\n' "$dout" | grep -q 'untrusted package file' || { echo "FAIL[discover]: group-writable file not rejected"; fail=1; }
rm -rf "$D"

echo "== Substrate/libhooker ObjC message hooks (MSHookMessage/Ex, LBHookMessage, class pair) =="
oout=$(ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1 ./objc_message_driver 2>&1) || { echo "$oout"; echo "FAIL[objc-message-asan]"; fail=1; }
echo "$oout" | sed 's/^/   /'
printf '%s\n' "$oout" | grep -q 'all contracts held' || { echo "FAIL[objc-message]: not all contracts held"; fail=1; }
echo "== safe-mode UX: volume-up trigger decision + gate/flag mapping =="
run safemode env ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1 ./safemode_driver
rm -rf "$SAFEDIR"

echo "== validator mutation fuzz: $VITERS iters =="
run validate-fuzz env ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  ./fuzz_validate -$VITERS corpus/valid_thin.bin corpus/valid_thin_uuid.bin corpus/fat_valid.bin corpus/cmd_count_mismatch.bin corpus/dylib_name_no_nul.bin

echo "== filter mutation fuzz: $FITERS iters =="
run filter-fuzz env ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  ./fuzz_filter -$FITERS fcorpus/01match_exec.plist fcorpus/08mode_any.plist fcorpus/09cfv_ok.plist fcorpus/16classes_match.plist fcorpus/18nul_class.plist

if [ "$fail" = 0 ]; then echo "ALL HOSTILE-TWEAK CHECKS PASSED"; else echo "HOSTILE-TWEAK SUITE FAILED"; fi
exit $fail
