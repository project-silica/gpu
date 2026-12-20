#!/usr/bin/env bash
# Materialize the gitlink, never the checkout's Git metadata, generated
# files or local edits. The destination must be new.
set -euo pipefail
gpu=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd -P)
mesa=$gpu/third_party/mesa
dest=${1:?usage: prepare-mesa.sh <new directory>}
pin=$(git -C "$gpu" rev-parse --verify HEAD:third_party/mesa)
if [ ! -e "$mesa/.git" ] || [ "$(git -C "$mesa" rev-parse --verify HEAD)" != "$pin" ]; then
  echo "error: initialize Mesa at $pin with git submodule update --init third_party/mesa" >&2
  exit 1
fi
mkdir -- "$dest"
git -C "$mesa" archive --format=tar "$pin" | tar -xf - -C "$dest"
(
  cd -P "$dest"
  # A workshop can itself be a repository. Do not apply the patch relative
  # to that unrelated work tree (which can silently skip every hunk).
  GIT_CEILING_DIRECTORIES=$(dirname "$PWD") git apply "$gpu/patches/mesa/0001-silica-venus-and-zink-support.patch"
)
cp "$gpu/src/venus/vn_renderer_silica.c" "$dest/src/virtio/vulkan/vn_renderer_silica.c"
