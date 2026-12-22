#!/usr/bin/env bash
# Build the portable linux-x64 runtime (Ubuntu 22.04 / glibc 2.35, bundled libs) for
# Under the Workshop with the repo's own Packaging/Linux recipe, using rootless podman
# from nix instead of docker. Usage: build-linux-portable.sh <git-rev> <out-dir>
#   out-dir/package/   the staged runtime (bin/ lib/ share/ quakespasm-openvr)
# Env: UTW_CACHE (default ~/.cache/utw-dist) holds podman storage + dependency cache.
#      UTW_WERROR=true keeps meson's werror=true (default: false, so a stray gcc-11
#      warning cannot fail a release build).
set -Eeuo pipefail
[[ $# == 2 ]] || { echo "usage: $0 <git-rev> <out-dir>" >&2; exit 2; }
repo=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
rev=$(git -C "$repo" rev-parse --verify "$1^{commit}")
out=$(mkdir -p "$2" && realpath "$2")
cache=${UTW_CACHE:-$HOME/.cache/utw-dist}
mkdir -p "$cache/podman/cfg/containers" "$cache/podman/root" "$cache/podman/run" "$cache/native-cache"
[[ -e "$cache/CACHEDIR.TAG" ]] || printf 'Signature: 8a477f597d28d172789f06886806bc55\n# regenerable build cache\n' > "$cache/CACHEDIR.TAG"
cfg="$cache/podman/cfg/containers"
echo '{"default":[{"type":"insecureAcceptAnything"}]}' > "$cfg/policy.json"
cat > "$cfg/storage.conf" <<EOS
[storage]
driver = "vfs"
graphroot = "$cache/podman/root"
runroot = "$cache/podman/run"
EOS
printf '[engine]\nevents_logger = "file"\ncgroup_manager = "cgroupfs"\n[containers]\ncgroups = "disabled"\n' > "$cfg/containers.conf"
printf 'unqualified-search-registries = ["docker.io"]\n' > "$cfg/registries.conf"

work=$(mktemp -d "$cache/work.XXXXXX")
trap 'rm -rf "$work"' EXIT
git -C "$repo" archive --format=tar "$rev" > "$work/product.tar"
mkdir "$work/src" "$work/native" "$work/package"
tar -xf "$work/product.tar" -C "$work/src"
# Optional werror relaxation: a patched copy of the recipe is mounted over the baked one.
patched="$work/build-native.sh"
cp "$work/src/Packaging/Linux/build-native.sh" "$patched"
if [[ "${UTW_WERROR:-false}" != true ]]; then
	sed -i 's|^MESON_OPTIONS=(--prefix=/ |MESON_OPTIONS=(-Dwerror=false --prefix=/ |' "$patched"
	grep -q '^MESON_OPTIONS=(-Dwerror=false' "$patched" || { echo "werror patch did not apply" >&2; exit 1; }
fi
pm() { nix shell nixpkgs#podman nixpkgs#fuse-overlayfs nixpkgs#slirp4netns nixpkgs#crun -c env XDG_CONFIG_HOME="$cache/podman/cfg" podman "$@"; }
image="utw-linux-builder:${rev:0:12}"
# --cache-ttl: older layers hold package versions Ubuntu no longer serves (404s in package.py).
pm build --network=host -t "$image" --cache-ttl 12h "$work/src/Packaging/Linux"
pm run --rm --network=host -e QSVR_BUILD_CACHE=/cache -v "$cache/native-cache:/cache" \
	-v "$work:/input:ro" -v "$patched:/usr/local/bin/build-native.sh:ro" -v "$work/native:/output" \
	"$image" /input/product.tar "$rev" /output
# stage copies the recipe from /usr/local/bin again, so it needs the patched one too or verify sees a changed source.
pm run --rm --network=host --entrypoint python3 -v "$work/native:/output:ro" -v "$work/package:/package" \
	-v "$patched:/usr/local/bin/build-native.sh:ro" \
	"$image" /usr/local/bin/package.py stage /output /package
pm run --rm --network=none --entrypoint python3 -v "$work/package:/package:ro" \
	"$image" /usr/local/bin/package.py verify /package
rm -rf "$out/package" && mkdir -p "$out" && cp -a "$work/package" "$out/package"
echo "$rev" > "$out/REVISION"
echo "linux-x64 runtime staged at $out/package ($rev)"
