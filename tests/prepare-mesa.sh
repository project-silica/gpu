#!/usr/bin/env bash
# Reproduce a gitfile submodule under a workshop that is itself a repository.
set -euo pipefail
src=$(cd "$(dirname "$0")/.." && pwd -P)
tmp=$(mktemp -d)
trap 'rm -rf -- "${tmp:?}"' EXIT
export GIT_AUTHOR_NAME=test GIT_AUTHOR_EMAIL=test@example.invalid
export GIT_COMMITTER_NAME=test GIT_COMMITTER_EMAIL=test@example.invalid
git init -q "$tmp/upstream"
git init -q "$tmp/workshop"
gpu=$tmp/workshop/gpu
git init -q "$gpu"
mkdir -p "$tmp/upstream/src/virtio/vulkan" "$gpu"/{tools,src/venus,patches/mesa}
printf 'original\n' >"$tmp/upstream/src/virtio/vulkan/source.c"
git -C "$tmp/upstream" add .
git -C "$tmp/upstream" commit -qm original
git -C "$gpu" -c protocol.file.allow=always submodule add -q "$tmp/upstream" third_party/mesa
git -C "$gpu" commit -qm pinned
cp "$src/tools/prepare-mesa.sh" "$gpu/tools/"
printf 'driver\n' >"$gpu/src/venus/vn_renderer_silica.c"
cat >"$gpu/patches/mesa/0001-silica-venus-and-zink-support.patch" <<'PATCH'
--- a/src/virtio/vulkan/source.c
+++ b/src/virtio/vulkan/source.c
@@ -1 +1 @@
-original
+patched
PATCH
mesa=$gpu/third_party/mesa
test -f "$mesa/.git"
printf 'local\n' >"$mesa/src/virtio/vulkan/source.c"
touch "$mesa/untracked"
out="$tmp/workshop/target with space"
"$gpu/tools/prepare-mesa.sh" "$out"
test ! -e "$out/.git" && test ! -e "$out/untracked" || exit 1
grep -Fxq patched "$out/src/virtio/vulkan/source.c"
grep -Fxq local "$mesa/src/virtio/vulkan/source.c"
cmp "$gpu/src/venus/vn_renderer_silica.c" "$out/src/virtio/vulkan/vn_renderer_silica.c"
git -C "$mesa" commit -qam changed
if "$gpu/tools/prepare-mesa.sh" "$out.other" 2>"$tmp/log"; then
  echo 'ERROR: accepted a different submodule revision' >&2
  exit 1
fi
grep -q 'initialize Mesa' "$tmp/log"
test ! -e "$out.other"
