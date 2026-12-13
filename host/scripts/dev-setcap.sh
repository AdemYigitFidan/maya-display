#!/usr/bin/env bash
# Development helper: grant file capabilities to freshly built test binaries.
#
# What it does:
#   sudo setcap cap_sys_admin,cap_sys_nice+ep <build-dir>/<binary> ...
#   (CAP_SYS_ADMIN is needed by drmModeGetFB2 / drmPrimeHandleToFD.)
#   Capabilities are dropped on every rebuild, so re-run after building.
# It shows the exact sudo command and asks for confirmation first.
# Undo: sudo setcap -r <binary>
#
# Usage: dev-setcap.sh <build-dir> [binary...]
#   each name is looked up in <build-dir> first, then in <build-dir>/tests/hw
#   default binaries: maya_capture_smoke maya_hw_tests maya_encode_smoke maya-hostd
#                     maya_hostd_local_10min maya_backpressure
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "usage: ${0##*/} <build-dir> [binary...]" >&2
  exit 2
fi

build_dir=$1
shift
if [[ $# -eq 0 ]]; then
  set -- maya_capture_smoke maya_hw_tests maya_encode_smoke maya-hostd \
    maya_hostd_local_10min maya_backpressure
fi

paths=()
for name in "$@"; do
  path=""
  for dir in "${build_dir}" "${build_dir}/tests/hw"; do
    if [[ -f "${dir}/${name}" && -x "${dir}/${name}" ]]; then
      path="${dir}/${name}"
      break
    fi
  done
  if [[ -z "${path}" ]]; then
    echo "error: binary not found or not executable: ${name} (looked in ${build_dir} and ${build_dir}/tests/hw)" >&2
    echo "hint: build first (it is created by the host build)." >&2
    exit 1
  fi
  paths+=("${path}")
done

caps="cap_sys_admin,cap_sys_nice+ep"
# setcap wants the capability text before EACH file.
set_args=()
undo_args=()
for p in "${paths[@]}"; do
  set_args+=("${caps}" "${p}")
  undo_args+=("-r" "${p}")
done
echo "About to run:"
echo "  sudo setcap ${set_args[*]}"
echo "Undo with:"
echo "  sudo setcap ${undo_args[*]}"
read -r -p "Proceed? [y/N] " answer
if [[ "${answer}" != "y" && "${answer}" != "Y" ]]; then
  echo "aborted." >&2
  exit 1
fi

sudo setcap "${set_args[@]}"
getcap "${paths[@]}"
