#!/usr/bin/env bash
# Dedicated co-op server for the beta, on exactly the game files players download.
#   Packaging/utw/serve.sh <update-folder> [port] [extra engine arguments]      port defaults to 26000
# A model that only the server has would keep players out, so this never uses run/id1: it copies id1 from the
# update folder (make-update-folder.sh) into run/beta-<revision> and links your own pak0.pak beside it.
# The engine is this checkout's build-drg; it must be built from the update folder's revision (checked below).
set -euo pipefail
[[ $# -ge 1 ]] || { echo "usage: $0 <update-folder> [port] [engine arguments]" >&2; exit 2; }
folder=$(realpath "$1"); shift
port=${1:-26000}; shift || true
cd "$(dirname "$0")/../.."
rev=$(sed -n 's/^engine revision //p' "$folder/utw-revision.txt")
git diff --quiet "$rev" -- Quake Shaders Misc/vq_pak meson.build || { echo "this checkout's engine sources differ from $rev" >&2; exit 1; }
base="$PWD/run/beta-${rev:0:12}"
mkdir -p "$base/id1/sessions"
rsync -a --checksum "$folder/id1/" "$base/id1/"
ln -sfn "$(realpath run/id1/pak0.pak)" "$base/id1/pak0.pak"
cp Packaging/utw/server.cfg "$base/id1/server-utw.cfg"
stamp="${TEL_SESSION:-$(date +%Y%m%d-%H%M%S)-server}"
mkdir -p "$base/id1/sessions/$stamp"
echo "server files and telemetry: $base"
exec nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$base" -dedicated 4 -port "$port" \
	+exec server-utw.cfg +tel_session "$stamp" "$@" +map workhub
