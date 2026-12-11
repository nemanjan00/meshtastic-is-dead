#!/usr/bin/env bash
# Build the aarch64 hackmesh-linux binary in a Debian-trixie arm64 container
# (qemu binfmt). Output: build/hm-radio, deployable straight to the Cardputer.
set -euo pipefail
cd "$(dirname "$0")"
IMG=hackmesh-arm64-build

docker build --platform linux/arm64 -t "$IMG" -f Dockerfile.build . 1>&2

# Mount the parent hackmesh/ tree so the build can reach ../src and ../include
# (reused portable modules like meshcrypto). Workdir is the linux/ subdir.
docker run --rm --platform linux/arm64 \
  --user "$(id -u):$(id -g)" -e HOME=/tmp \
  -v "$PWD/..":/parent -w /parent/linux "$IMG" bash -c '
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo 1>&2 &&
  cmake --build build -j"$(nproc)" 1>&2
'
echo "== built =="
file build/hm-radio
