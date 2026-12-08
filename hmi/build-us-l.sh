#!/usr/bin/env bash
# Build the US-L HMI with the color-feedback patch.
# Usage: hmi/build-us-l.sh [/path/to/nspanel_US_L.HMI]
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
work=${BUILD_DIR:-$repo/.build/hmi}
hmi=${1:-$work/nspanel_US_L.HMI}
nxwright=${NXWRIGHT:-nxwright}
tag=v4.3.3
url=https://raw.githubusercontent.com/joBr99/nspanel-lovelace-ui/$tag/HMI/US/landscape/nspanel_US_L.HMI

mkdir -p "$work"
if [ ! -f "$hmi" ]; then
  echo "fetching $tag US-L HMI source"
  curl -fsSL -o "$hmi" "$url"
fi

rm -rf "$work/app-us-l"
"$nxwright" extract "$hmi" "$work/app-us-l"
(cd "$work/app-us-l" && patch -p1 < "$here/patches/color-feedback-us-l.patch")

"$nxwright" check "$work/app-us-l"
(cd "$work" && "$nxwright" test "$here/tests" -k popup_light)
"$nxwright" compile "$work/app-us-l" "$work/color-feedback-us-l.tft" --download --overwrite

echo "wrote $work/color-feedback-us-l.tft"
