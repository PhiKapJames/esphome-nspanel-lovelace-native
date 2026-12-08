#!/usr/bin/env bash
# Build a US NSPanel HMI with the color-feedback patch.
# Usage: hmi/build.sh [us-l|us-p] [/path/to/nspanel_US_*.HMI]
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
model=${1:-us-l}
case "$model" in
  us-l) hmi_name=nspanel_US_L; subdir=landscape ;;
  us-p) hmi_name=nspanel_US_P; subdir=portrait ;;
  *) echo "unknown model '$model' (use us-l or us-p)" >&2; exit 2 ;;
esac

work=${BUILD_DIR:-$repo/.build/hmi}
hmi=${2:-$work/$hmi_name.HMI}
nxwright=${NXWRIGHT:-nxwright}
tag=v4.3.3
url=https://raw.githubusercontent.com/joBr99/nspanel-lovelace-ui/$tag/HMI/US/$subdir/$hmi_name.HMI
app=$work/app-$model

mkdir -p "$work"
if [ ! -f "$hmi" ]; then
  echo "fetching $tag $hmi_name HMI source"
  curl -fsSL -o "$hmi" "$url"
fi

rm -rf "$app"
"$nxwright" extract "$hmi" "$app"
(cd "$app" && patch -p1 < "$here/patches/color-feedback-$model.patch")

"$nxwright" check "$app"
(cd "$work" && NSPANEL_HMI_FOLDER="app-$model" "$nxwright" test "$here/tests" -k popup_light)
"$nxwright" compile "$app" "$work/color-feedback-$model.tft" --download --overwrite

echo "wrote $work/color-feedback-$model.tft"
