# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Makes the macOS download, pun.ktu.red.3-<version>-macos.zip, from the
# macos-dist build (ADR 0357). The release builds it in GitHub Actions
# (.github/workflows/macos.yml). Runs on a Mac, with what macOS and Xcode's
# Command Line Tools have.
#
#   cmake --preset macos-dist
#   cmake --build --preset macos-dist --target app punk_render
#   sh scripts/make-macos-zip.sh <version> [<out-dir>]
#
# <version>  the app's version (engine/src/version.cpp must say the same)
# <out-dir>  default build/macos-zip: the folder and the zip go there
#
# The zip has one folder, pun.ktu.red.3-<version>: the universal app
# (stripped, signed ad hoc), with the command-line renderer inside it,
# Contents/MacOS/punk-render (issue #474, ADR 0492), and the notices as in
# the Windows zip (LICENSE, THIRD-PARTY-NOTICES, CONTENT-LICENSE,
# SOURCE.txt).

set -eu

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "usage: sh scripts/make-macos-zip.sh <version> [<out-dir>]" >&2
    exit 2
fi

version=$1
root=$(cd "$(dirname "$0")/.." && pwd)
out=$(mkdir -p "${2:-$root/build/macos-zip}" && cd "${2:-$root/build/macos-zip}" && pwd)

fail() {
    echo "make-macos-zip: $*" >&2
    exit 1
}

name=pun.ktu.red.3
built="$root/build/macos-dist/app/app_artefacts/Release/$name.app"
[ -d "$built" ] || fail "no macos-dist build at $built"
render="$root/build/macos-dist/app/cli/punk_render_artefacts/Release/punk-render"
[ -x "$render" ] || fail "no macos-dist punk-render at $render (build the punk_render target too)"

source_version=$(sed -n 's/^ *return "\([^"]*\)";.*/\1/p' "$root/engine/src/version.cpp" | head -n 1)
[ "$version" = "$source_version" ] || fail "the version is $version, but engine/src/version.cpp says $source_version"

folder="$out/$name-$version"
zip="$out/$name-$version-macos.zip"
app="$folder/$name.app"

rm -rf "$folder" "$zip"
mkdir -p "$folder"

# The app, without extended attributes (codesign refuses some of them). The
# signature comes last: any change to the bundle after it breaks it. Ad hoc
# ("-"), without the hardened runtime, so the microphone needs no entitlement,
# only the Info.plist's text.
ditto --norsrc --noextattr "$built" "$app"
strip -S -x "$app/Contents/MacOS/$name"
# punk-render beside the app's own binary: a helper tool, signed on its own
# first (with the bundle's identifier prefix), then sealed into the bundle.
ditto --norsrc --noextattr "$render" "$app/Contents/MacOS/punk-render"
strip -S -x "$app/Contents/MacOS/punk-render"
codesign --force -s - -i red.ktu.pun3.punk-render "$app/Contents/MacOS/punk-render"
codesign --force --deep -s - "$app"
codesign --verify --deep --strict --verbose=2 "$app"

# The notices, as in the Windows zip.
for f in LICENSE THIRD-PARTY-NOTICES CONTENT-LICENSE; do
    cp "$root/$f" "$folder/$f"
done
printf 'pun.ktu.red/3 %s is free software under the GNU AGPLv3. Its source: %s\n' \
    "$version" "https://github.com/unreliable-mirrors/pun.ktu.red.3/tree/v$version" > "$folder/SOURCE.txt"

# No resource forks or extended attributes: they would become ._ files, which
# a plain unzip leaves inside the bundle, breaking its signature.
ditto -c -k --norsrc --noextattr --keepParent "$folder" "$zip"
echo "make-macos-zip: $zip ($(stat -f %z "$zip") bytes)"
