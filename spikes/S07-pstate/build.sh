#!/bin/sh
# Builds pstate_bench against the product static libs (host/build/relwithdebinfo is NOT rebuilt).
set -e
D=$(cd "$(dirname "$0")" && pwd); R=$D/../..; B=$R/host/build/relwithdebinfo
mkdir -p "$D/build"
g++ -std=c++20 -O2 -g -I$R/host/src/encode -I$R/host/src/common -I$R/host/src/output -I$R/host/src/capture -I$R/host/src/clock -I$R/protocol \
  $(pkg-config --cflags libva libva-drm libdrm libdrm_amdgpu) "$D/pstate_bench.cpp" \
  $B/libmaya_encode.a $B/libmaya_hw.a $B/libmaya_core.a \
  $(pkg-config --libs libva libva-drm libdrm libdrm_amdgpu xcb xcb-randr xcb-damage) -lpthread -o "$D/build/pstate_bench"
