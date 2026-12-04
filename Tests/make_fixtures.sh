#!/var/jb/usr/bin/bash
# Build a harmless fixture .deb for the Helix preflight tests.
# Writes only under Tests/fixtures/ — never installs anything, never touches
# /var/jb. Each fixture is a package whose single file lands on a path we care
# about, so the checker's PASS/FAIL logic can be exercised for real.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/fixtures"
rm -rf "$OUT"
mkdir -p "$OUT"

make_deb() {
  # $1=name $2=version $3=relpath $4=payload-kind(file|symlink) $5=symlink-target
  local name="$1" ver="$2" rel="$3" kind="$4" target="${5:-}"
  local work="$OUT/.build-$name"
  rm -rf "$work"
  mkdir -p "$work/DEBIAN" "$(dirname "$work/var/jb/$rel")"
  cat > "$work/DEBIAN/control" <<EOF
Package: $name
Name: $name
Version: $ver
Architecture: iphoneos-arm64
Maintainer: preflight-test
Description: Preflight test fixture. Harmless, never installed.
EOF
  if [ "$kind" = "symlink" ]; then
    ln -s "$target" "$work/var/jb/$rel"
  else
    printf 'fixture payload for %s\n' "$name" > "$work/var/jb/$rel"
  fi
  /var/jb/usr/bin/dpkg-deb -b "$work" "$OUT/${name}_${ver}_iphoneos-arm64.deb" >/dev/null
  rm -rf "$work"
  echo "built $OUT/${name}_${ver}_iphoneos-arm64.deb"
}

SUBSTRATE="Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate"
LOADER="usr/lib/TweakLoader.dylib"

# 1. Claims the substrate file as a REGULAR FILE -> collides with Helix (file).
make_deb test.fileclaim 0.0.1 "$SUBSTRATE" file

# 2. Claims the substrate file as a SYMLINK -> the exact ElleKit shape.
make_deb test.symlinkclaim 0.0.1 "$SUBSTRATE" symlink /var/jb/usr/lib/libellekit.dylib

# 3. Claims only an unrelated new path -> must PASS cleanly.
make_deb test.clean 0.0.1 "usr/share/helix-preflight-fixture/marker.txt" file

# 4. Provides the loader at the standard path -> loader WARNING must clear.
make_deb test.loader 0.0.1 "$LOADER" file

ls -1 "$OUT"/*.deb
