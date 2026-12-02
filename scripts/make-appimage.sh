# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Makes the Linux download, pun.ktu.red.3-<version>-x86_64.AppImage, from the
# linux-dist build (ADR 0311, 0317). The release builds it in GitHub Actions
# (.github/workflows/appimage.yml) on Ubuntu 22.04, so it runs on any 64-bit
# Linux with glibc 2.35 or newer. Run elsewhere, the AppImage needs a glibc
# at least as new as the building machine's.
#
#   cmake --preset linux-dist && cmake --build --preset linux-dist --target app
#   sh scripts/make-appimage.sh <version> <appimagetool> <runtime> [<out-dir>]
#
# <version>      the app's version (engine/src/version.cpp must say the same)
# <appimagetool> appimagetool-x86_64.AppImage (github.com/AppImage/appimagetool)
# <runtime>      the type 2 runtime it puts in front of the app, runtime-x86_64
#                (github.com/AppImage/type2-runtime): given, so appimagetool
#                downloads nothing itself
# <out-dir>      default build/appimage: the AppDir and the AppImage go there
#
# The AppDir: the app (stripped), its desktop entry, an icon drawn from the
# logo in OCR A (ImageMagick's convert), and the notices as in the Windows
# zip (LICENSE, THIRD-PARTY-NOTICES, CONTENT-LICENSE, SOURCE.txt) plus the
# runtime's own (packaging/linux/APPIMAGE-RUNTIME-NOTICE), in
# usr/share/doc/pun.ktu.red.3. No libraries are bundled: the app needs only
# what a desktop Linux has (ALSA, X11, OpenGL, FreeType, fontconfig; JACK if
# it is there).

set -eu

if [ $# -lt 3 ] || [ $# -gt 4 ]; then
    echo "usage: sh scripts/make-appimage.sh <version> <appimagetool> <runtime> [<out-dir>]" >&2
    exit 2
fi

version=$1
tool=$(realpath "$2")
runtime=$(realpath "$3")
root=$(cd "$(dirname "$0")/.." && pwd)
out=$(mkdir -p "${4:-$root/build/appimage}" && cd "${4:-$root/build/appimage}" && pwd)

fail() {
    echo "make-appimage: $*" >&2
    exit 1
}

bin="$root/build/linux-dist/app/app_artefacts/Release/pun.ktu.red.3"
[ -x "$bin" ] || fail "no linux-dist build at $bin"
[ -f "$tool" ] || fail "no appimagetool at $2"
[ -f "$runtime" ] || fail "no runtime at $3"
command -v convert >/dev/null 2>&1 || fail "ImageMagick's convert is missing (it draws the icon)"

source_version=$(sed -n 's/^ *return "\([^"]*\)";.*/\1/p' "$root/engine/src/version.cpp" | head -n 1)
[ "$version" = "$source_version" ] || fail "the version is $version, but engine/src/version.cpp says $source_version"

name=pun.ktu.red.3
appdir="$out/AppDir"
image="$out/$name-$version-x86_64.AppImage"
doc="$appdir/usr/share/doc/$name"
icons="$appdir/usr/share/icons/hicolor/256x256/apps"

rm -rf "$appdir" "$image"
mkdir -p "$appdir/usr/bin" "$appdir/usr/share/applications" "$icons" "$doc"

# The app. The AppImage's entry point runs it.
install -m 755 "$bin" "$appdir/usr/bin/$name"
strip --strip-unneeded "$appdir/usr/bin/$name"
ln -s "usr/bin/$name" "$appdir/AppRun"

# The desktop entry, at the top (appimagetool reads it there) and where a
# desktop looks for it once the AppImage is integrated.
cp "$root/packaging/linux/$name.desktop" "$appdir/$name.desktop"
cp "$root/packaging/linux/$name.desktop" "$appdir/usr/share/applications/$name.desktop"

# The icon: the logo as on the site's hero, in three lines, on the site's
# void: PUN.K in pink, TU. and RED in paper, /3 in green (256 x 256).
font="$root/assets/fonts/OCRA.otf"
convert -size 256x256 xc:'#0b0614' -font "$font" -kerning -3 -pointsize 72 \
    -fill '#ff2fb4' -annotate +10+83 'PUN.K' \
    -fill '#e9e4d6' -annotate +10+153 'TU.' \
    -fill '#e9e4d6' -annotate +10+223 'RED' \
    -fill '#00ff66' -pointsize 40 -annotate +154+201 '/3' \
    -strip "PNG32:$appdir/$name.png"
cp "$appdir/$name.png" "$icons/$name.png"
ln -s "$name.png" "$appdir/.DirIcon"

# The notices, as in the Windows zip, and the runtime's.
for f in LICENSE THIRD-PARTY-NOTICES CONTENT-LICENSE; do
    cp "$root/$f" "$doc/$f"
done
cp "$root/packaging/linux/APPIMAGE-RUNTIME-NOTICE" "$doc/APPIMAGE-RUNTIME-NOTICE"
printf 'pun.ktu.red/3 %s is free software under the GNU AGPLv3. Its source: %s\n' \
    "$version" "https://github.com/unreliable-mirrors/pun.ktu.red.3/tree/v$version" > "$doc/SOURCE.txt"

# appimagetool is itself an AppImage: --appimage-extract-and-run runs it
# without FUSE (a CI runner, a container).
ARCH=x86_64 "$tool" --appimage-extract-and-run --no-appstream --runtime-file "$runtime" "$appdir" "$image"
chmod 755 "$image"
echo "make-appimage: $image ($(stat -c %s "$image") bytes)"
