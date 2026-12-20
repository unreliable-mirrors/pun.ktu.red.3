# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Makes the Linux download, pun.ktu.red.3-<version>-x86_64.AppImage, from the
# linux-dist build (ADR 0311, 0317). The release builds it in GitHub Actions
# (.github/workflows/appimage.yml) on Ubuntu 22.04, so it runs on any 64-bit
# Linux with glibc 2.35 or newer. Run elsewhere, the AppImage needs a glibc
# at least as new as the building machine's.
#
#   cmake --preset linux-dist
#   cmake --build --preset linux-dist --target app punk_render
#   sh scripts/make-appimage.sh <version> <appimagetool> <runtime> [<out-dir>]
#
# <version>      the app's version (engine/src/version.cpp must say the same)
# <appimagetool> appimagetool-x86_64.AppImage (github.com/AppImage/appimagetool)
# <runtime>      the type 2 runtime it puts in front of the app, runtime-x86_64
#                (github.com/AppImage/type2-runtime): given, so appimagetool
#                downloads nothing itself
# <out-dir>      default build/appimage: the AppDir and the AppImage go there
#
# The AppDir: the app (stripped) and the command-line renderer beside it,
# punk-render (stripped; AppRun runs it when the first argument is
# punk-render: issue #474, ADR 0492), the app's desktop entry, the MIME
# type of a set (issue #345), its icon (assets/icon, ADR 0355), and the notices as in
# the Windows zip (LICENSE, THIRD-PARTY-NOTICES, CONTENT-LICENSE,
# SOURCE.txt) plus the runtime's own (packaging/linux/APPIMAGE-RUNTIME-NOTICE), in
# usr/share/doc/pun.ktu.red.3. No libraries are bundled: the app needs only
# what a desktop Linux has (ALSA, X11, OpenGL, FreeType, fontconfig; JACK if
# it is there). One library ships beside it, ONNX Runtime
# (libonnxruntime.so.1.32.0, issue #348), which the app opens itself for the
# NEURAL voices; without it CLASSIC still speaks.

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
render="$root/build/linux-dist/app/cli/punk_render_artefacts/Release/punk-render"
[ -x "$render" ] || fail "no linux-dist punk-render at $render (build the punk_render target too)"
[ -f "$tool" ] || fail "no appimagetool at $2"
[ -f "$runtime" ] || fail "no runtime at $3"

source_version=$(sed -n 's/^ *return "\([^"]*\)";.*/\1/p' "$root/engine/src/version.cpp" | head -n 1)
[ "$version" = "$source_version" ] || fail "the version is $version, but engine/src/version.cpp says $source_version"

name=pun.ktu.red.3
appdir="$out/AppDir"
image="$out/$name-$version-x86_64.AppImage"
doc="$appdir/usr/share/doc/$name"
icons="$appdir/usr/share/icons/hicolor"

rm -rf "$appdir" "$image"
mkdir -p "$appdir/usr/bin" "$appdir/usr/share/applications" "$doc"

# The app. The AppImage's entry point, AppRun, runs it.
install -m 755 "$bin" "$appdir/usr/bin/$name"
strip --strip-unneeded "$appdir/usr/bin/$name"
install -m 755 "$render" "$appdir/usr/bin/punk-render"
strip --strip-unneeded "$appdir/usr/bin/punk-render"
install -m 755 "$root/packaging/linux/AppRun.sh" "$appdir/AppRun"
# ONNX Runtime, where the build put it: beside the app.
ort="$(dirname "$bin")/libonnxruntime.so.1.32.0"
[ -f "$ort" ] || fail "no ONNX Runtime beside the app at $ort"
install -m 755 "$ort" "$appdir/usr/bin/libonnxruntime.so.1.32.0"

# The desktop entry, at the top (appimagetool reads it there) and where a
# desktop looks for it once the AppImage is integrated.
cp "$root/packaging/linux/$name.desktop" "$appdir/$name.desktop"
cp "$root/packaging/linux/$name.desktop" "$appdir/usr/share/applications/$name.desktop"

# The MIME type of a set (.punk3), and what AppRun's --register-files runs
# (issue #345).
install -D -m 644 "$root/packaging/linux/$name.xml" "$appdir/usr/share/mime/packages/$name.xml"
install -D -m 755 "$root/packaging/linux/register-files.sh" "$appdir/usr/share/$name/register-files.sh"

# The icon, each size as drawn, where a desktop looks for it; the 256 px one
# also at the top, for appimagetool and the AppImage's thumbnail.
for size in 16 24 32 48 256; do
    install -D -m 644 "$root/assets/icon/A-$size.png" "$icons/${size}x$size/apps/$name.png"
done
cp "$root/assets/icon/A-256.png" "$appdir/$name.png"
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

# What is in it, unpacked again: the files that open a set (issue #345).
sh "$root/scripts/check-appimage.sh" "$image"
echo "make-appimage: $image ($(stat -c %s "$image") bytes)"
