#!/usr/bin/env bash
# The download for people who just want to play: engine and mod in one folder per platform, no launcher.
#   Packaging/utw/make-standalone.sh <update-folder> <version> <out-dir>
# <update-folder> comes from make-update-folder.sh. Writes under-the-workshop-<version>-{win-x64.zip,linux-x64.tar.gz}
# and SHA256SUMS. The mod is an ordinary Quake game directory, utw/, started with -game utw. No Quake data is included.
set -Eeuo pipefail
[[ $# == 3 ]] || { echo "usage: $0 <update-folder> <version> <out-dir>" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd -P)
update=$(realpath "$1"); version=$2
[[ "$version" =~ ^[0-9A-Za-z.-]+$ ]] || { echo "bad version: $version" >&2; exit 2; }
out=$(mkdir -p "$3" && realpath "$3")
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT

assemble() { # platform
	local dir="$work/under-the-workshop-$version-$1"
	mkdir -p "$dir/id1" "$dir/utw"
	cp -a "$update/$1/." "$dir/"
	cp -a "$update/id1/." "$dir/utw/"
	rm -f "$dir/utw/utw.cfg" # the launcher preset's settings; utw/quake.rc has them here
	cp "$here/game/"* "$dir/utw/"
	cp "$update/utw-revision.txt" "$dir/utw/"
	cp "$here/../../LICENSE.txt" "$here/../../LICENSE-COMPONENTS.txt" "$dir/"
	mkdir -p "$dir/licenses-utw"
	cp "$here/../../Misc/festive_assets/README.md" "$dir/licenses-utw/festive-assets.md"
	cp "$here/../../Misc/hyperborea_assets/README.md" "$dir/licenses-utw/hyperborea-assets.md"
	cp "$here/../../tools/giant/duel_motion.LICENSE" "$dir/licenses-utw/duel-motion.txt"
	printf 'Copy pak0.pak from the id1 folder of your own Quake into this folder.\nOnly needed when the game does not find your Steam, GOG or Epic copy by itself.\n' >"$dir/id1/put pak0.pak here.txt"
	echo "$dir"
}

win=$(assemble win-x64)
[[ -f "$win/quakespasm-openvr.exe" ]] || { echo "no Windows engine in $update" >&2; exit 1; }
printf '@echo off\r\ncd /d "%%~dp0"\r\nstart "" quakespasm-openvr.exe -game utw -novr %%*\r\n' >"$win/Play Under the Workshop.bat"
printf '@echo off\r\ncd /d "%%~dp0"\r\nstart "" quakespasm-openvr.exe -game utw -vr %%*\r\n' >"$win/Play Under the Workshop (VR).bat"
printf '@echo off\r\ncd /d "%%~dp0"\r\nstart "" quakespasm-openvr.exe -game utw -novr +exec host.cfg %%*\r\n' >"$win/Host Co-op.bat"
printf '@echo off\r\ncd /d "%%~dp0"\r\nstart "" quakespasm-openvr.exe -game utw -vr +exec host.cfg %%*\r\n' >"$win/Host Co-op (VR).bat"
sed "s/@HOST@/Host Co-op.bat, or the one marked (VR)/; s/@START@/Play Under the Workshop.bat, or the one marked (VR) with your headset already running/" "$here/README-standalone.txt" | sed 's/$/\r/' >"$win/README.txt"

linux=$(assemble linux-x64)
for mode in "" -vr; do
	f="$linux/play-under-the-workshop$mode.sh"
	printf '#!/bin/sh\ncd "$(dirname "$(readlink -f "$0")")" && exec ./quakespasm-openvr -game utw %s "$@"\n' "${mode:--novr}" >"$f"
	h="$linux/host-co-op$mode.sh"
	sed 's/ "\$@"/ +exec host.cfg "$@"/' "$f" >"$h"
	chmod +x "$f" "$h"
done
sed "s/@HOST@/.\/host-co-op.sh, or .\/host-co-op-vr.sh/; s/@START@/.\/play-under-the-workshop.sh, or .\/play-under-the-workshop-vr.sh with your headset already running/" "$here/README-standalone.txt" >"$linux/README.txt"

find "$work" -iname 'pak[0-9].pak' | grep . && { echo "refusing: game data in the package" >&2; exit 1; } || true
(cd "$work" && python3 -I -c 'import shutil,sys; shutil.make_archive(sys.argv[1], "zip", ".", sys.argv[2])' "$out/$(basename "$win")" "$(basename "$win")")
tar -C "$work" --owner=0 --group=0 -czf "$out/$(basename "$linux").tar.gz" "$(basename "$linux")"
cd "$out" && sha256sum "under-the-workshop-$version-"*.{zip,tar.gz} | tee SHA256SUMS
ls -la "$out"
