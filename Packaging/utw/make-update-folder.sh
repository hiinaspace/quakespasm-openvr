#!/usr/bin/env bash
# Assemble the UTW launcher update folder.
#   Packaging/utw/make-update-folder.sh <git-rev> <out-dir>
# Result: out-dir/manifest.tsv plus the files it lists, ready to copy to the HTTPS folder
# (https://file.hiina.space/utw-beta/). Re-run for a new revision; unchanged inputs are cached.
# Inputs (env, all optional):
#   UTW_LINUX_PKG   staged linux-x64 runtime dir (default: build with build-linux-portable.sh, cached by rev)
#   UTW_WIN_DIR     dir holding the Windows x64 engine (quakespasm-openvr.exe + dlls); omitted when unset
#   UTW_ASSETS_DIR  id1 folder with drgbox/drgbig/drgarena .bsp and the generated boss fight (tests/build-duel.sh);
#                   default: this checkout's run/id1. The hub comes from the revision itself.
#   UTW_CACHE       build cache (default ~/.cache/utw-dist)
# No Quake game data (pak files) is ever included.
set -Eeuo pipefail
[[ $# == 2 ]] || { echo "usage: $0 <git-rev> <out-dir>" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd -P)
repo=$(git -C "$here" rev-parse --show-toplevel)
rev=$(git -C "$repo" rev-parse --verify "$1^{commit}")
short=${rev:0:12}
out=$(mkdir -p "$2" && realpath "$2")
[[ -z "$(ls -A "$out")" ]] || { echo "out-dir must be empty: $out" >&2; exit 2; }
cache=${UTW_CACHE:-$HOME/.cache/utw-dist}
assets=${UTW_ASSETS_DIR:-$repo/run/id1} # symlinks are resolved
MAPS=(drgbox drgbig drgarena giant_duel)

linux_pkg=${UTW_LINUX_PKG:-}
if [[ -z "$linux_pkg" ]]; then
	build="$cache/linux-$short"
	if [[ ! -f "$build/REVISION" || "$(cat "$build/REVISION")" != "$rev" ]]; then
		rm -rf "$build"
		local-job --cpus 6 --limit 90m -- "$here/build-linux-portable.sh" "$rev" "$build"
	fi
	linux_pkg="$build/package"
fi
[[ -x "$linux_pkg/bin/vkquake" ]] || { echo "no linux runtime at $linux_pkg" >&2; exit 1; }

mkdir -p "$out/linux-x64" "$out/win-x64" "$out/id1/maps"
# Linux: dereference symlinks (the updater has no symlink rows). Only the runtime goes out (bin, lib,
# licenses); the 1.2 GB source-access set stays out (our source is the public fork, the rest is Ubuntu).
# The updater only sets the executable bit on quakespasm-openvr and quakespasm-openvr.bin, so the
# engine is renamed to the latter, and the entry script comes from the repo.
for d in bin lib share; do cp -aL "$linux_pkg/$d" "$out/linux-x64/$d"; done
rm -f "$out/linux-x64/lib/ld-linux-x86-64.so.2" # the engine uses the host loader; avoids a non-exec copy
mv "$out/linux-x64/bin/vkquake" "$out/linux-x64/bin/quakespasm-openvr.bin"
git -C "$repo" show "$rev:Packaging/Linux/quakespasm-openvr" > "$out/linux-x64/quakespasm-openvr"
chmod +x "$out/linux-x64/quakespasm-openvr"
if [[ -n "${UTW_WIN_DIR:-}" ]]; then
	cp -aL "$UTW_WIN_DIR/." "$out/win-x64/"
	# the MSVC project names it vkQuake.exe; the launcher looks for quakespasm-openvr.exe
	[[ ! -f "$out/win-x64/vkQuake.exe" ]] || mv "$out/win-x64/vkQuake.exe" "$out/win-x64/quakespasm-openvr.exe"
	# app-local MSVC runtime (Windows/msvc/PROVENANCE.md): a clean Windows has no VC++ redist and the exe
	# plus libcurl/openssl/nghttp2/z import VCRUNTIME140/MSVCP140 (0xC0000135 at launch without them)
	cp -n "$repo/Windows/msvc/x64/"*.dll "$out/win-x64/"
else
	rmdir "$out/win-x64"; echo "WARNING: no UTW_WIN_DIR, update folder has no Windows engine" >&2
fi
for m in "${MAPS[@]}"; do
	cp -L "$assets/maps/$m.bsp" "$out/id1/maps/$m.bsp"
	[[ ! -e "$assets/maps/$m.lit" ]] || cp -L "$assets/maps/$m.lit" "$out/id1/maps/$m.lit" # lit files ride along with their map
done
# The hub is inside the engine too, but an install from an older beta has a loose copy that would win over it.
for f in workhub.bsp workhub.lit; do git -C "$repo" show "$rev:Misc/vq_pak/maps/$f" > "$out/id1/maps/$f"; done
# The boss fight. Its models, sky and textures are generated from this repo's sources and are not in the engine.
# Left out: the .glb exports and the older giant_rig practice map's rig.mdl, open.spr.
mkdir -p "$out/id1/progs/titan" "$out/id1/gfx/env" "$out/id1/textures/giant_duel"
for f in "$assets"/progs/titan/*; do
	case "${f##*/}" in *.glb | CACHEDIR.TAG | rig.mdl* | open.spr) continue ;; esac
	cp -L "$f" "$out/id1/progs/titan/"
done
cp -L "$assets"/gfx/env/{cavern,inners}{bk,dn,ft,lf,rt,up}.png "$out/id1/gfx/env/"
cp -L "$assets"/textures/giant_duel/*.png "$out/id1/textures/giant_duel/"
for f in $(git -C "$repo" grep -ho '"progs/titan/[a-z0-9_]*\.[a-z]*"' "$rev" -- 'Quake/titan_*.inc' | tr -d '"' | sort -u); do
	[[ -f "$out/id1/$f" ]] || git -C "$repo" cat-file -e "$rev:Misc/vq_pak/$f" 2>/dev/null || { echo "boss fight file missing: $f" >&2; exit 1; }
done
if git -C "$repo" cat-file -e "$rev:Packaging/utw/utw.cfg" 2>/dev/null; then
	git -C "$repo" show "$rev:Packaging/utw/utw.cfg" > "$out/id1/utw.cfg"
else
	cp "$here/utw.cfg" "$out/id1/utw.cfg"
fi
printf 'Under the Workshop beta\nengine revision %s\n' "$rev" > "$out/utw-revision.txt"
find "$out" -name '*.pak' -o -iname 'pak[0-9].pak' | grep . && { echo "refusing: game data in update folder" >&2; exit 1; } || true

python3 -I - "$out" <<'PY'
import hashlib, os, sys
out = sys.argv[1]
rows = []
def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()
for root, _, files in os.walk(out):
    for n in sorted(files):
        p = os.path.join(root, n)
        rel = os.path.relpath(p, out).replace(os.sep, '/')
        if rel == 'manifest.tsv':
            continue
        top = rel.split('/', 1)[0]
        if top in ('linux-x64', 'win-x64'):
            dest, rt = rel.split('/', 1)[1], top
        else:
            dest, rt = rel, 'all'
        rows.append((rt, dest, rel, sha(p)))
rows.sort()
with open(os.path.join(out, 'manifest.tsv'), 'w', newline='\n') as f:
    for rt, dest, rel, h in rows:
        f.write(f'{h}\tfile\t{rel}\t{dest}\t{rt}\n')
PY
echo "revision: $rev"
for f in "$out"/id1/maps/*; do echo "map $(sha256sum "$f" | cut -c1-16)  $(basename "$f")"; done
echo "files: $(( $(wc -l < "$out/manifest.tsv") )), size: $(du -sh "$out" | cut -f1)"
echo "manifest sha256: $(sha256sum "$out/manifest.tsv" | cut -d' ' -f1)"
