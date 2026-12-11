#!/usr/bin/env bash
# Compile-check the shared screen.cpp for the Linux board (run in the arm64 img).
set -uo pipefail
IMG=hackmesh-arm64-build
docker run --rm --platform linux/arm64 --user "$(id -u):$(id -g)" -e HOME=/tmp \
  -v "$PWD/..":/parent -w /parent/linux "$IMG" \
  g++ -std=gnu++17 -fsyntax-only \
    -D HAS_SCREEN -D HACKMESH_BOARD_LINUX -D HACKMESH_LINUX -D LV_CONF_INCLUDE_SIMPLE \
    -I platform -I src -I ../include -I ../src -I ../tools -I ../src/ogpb \
    -I third_party/lvgl -I third_party \
    -I ../.pio/libdeps/tlora-pager/Nanopb \
    -I ../.pio/build/tlora-pager/nanopb/generated-src \
    ../src/screen.cpp 2>&1
