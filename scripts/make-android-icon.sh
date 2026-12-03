# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Draws the Android launcher icon (issue #273, ADR 0318) as the AppImage's is
# drawn (scripts/make-appimage.sh, ADR 0317): the logo as on the site's hero,
# in three lines, on the site's void: PUN.K in pink, TU. and RED in paper, /3
# in green, in OCR A. Drawn at 256 x 256, then scaled to each density.
#
#   sh scripts/make-android-icon.sh [<res-dir>]
#
# <res-dir>  default android/app/build/generated/pun-icon/res: the app module
#            adds it to its resources and uses @mipmap/ic_launcher when it is
#            there (android/app/build.gradle), Android's default icon if not.
#
# Needs ImageMagick's convert. CI runs it before Gradle.

set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
res=${1:-$root/android/app/build/generated/pun-icon/res}

command -v convert >/dev/null 2>&1 || {
    echo "make-android-icon: ImageMagick's convert is missing" >&2
    exit 1
}

mkdir -p "$res"
big=$(mktemp)
trap 'rm -f "$big"' EXIT
font="$root/assets/fonts/OCRA.otf"
convert -size 256x256 xc:'#0b0614' -font "$font" -kerning -3 -pointsize 72 \
    -fill '#ff2fb4' -annotate +10+83 'PUN.K' \
    -fill '#e9e4d6' -annotate +10+153 'TU.' \
    -fill '#e9e4d6' -annotate +10+223 'RED' \
    -fill '#00ff66' -pointsize 40 -annotate +154+201 '/3' \
    -strip "PNG32:$big"

# The launcher icon's sizes: 48 dp at each density.
for pair in mdpi:48 hdpi:72 xhdpi:96 xxhdpi:144 xxxhdpi:192; do
    density=${pair%%:*}
    size=${pair##*:}
    mkdir -p "$res/mipmap-$density"
    convert "$big" -filter Lanczos -resize "${size}x${size}" -strip "PNG32:$res/mipmap-$density/ic_launcher.png"
done
echo "make-android-icon: $res/mipmap-*/ic_launcher.png"
