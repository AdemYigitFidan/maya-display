#!/usr/bin/env bash
# Development helper: generate continuous screen activity on the virtual
# output (to the right of the 1920-wide eDP) so capture has changing frames.
#
# Usage: gen_activity.sh scroll|stop
#   scroll  open an xterm at +2000+100 running a fast-scrolling command and
#           record its PID in $XDG_RUNTIME_DIR/maya-activity.pid
#   stop    kill exactly that PID and remove the pid file
set -euo pipefail

pid_file="${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is not set}/maya-activity.pid"

# True only if the pid is alive AND is an xterm (guards against pid reuse).
is_our_xterm() {
  [[ "$1" =~ ^[0-9]+$ ]] && [[ "$(cat "/proc/$1/comm" 2>/dev/null)" == xterm ]]
}

case "${1:-}" in
  scroll)
    if [[ -f "${pid_file}" ]] && is_our_xterm "$(<"${pid_file}")"; then
      echo "already running (pid $(<"${pid_file}")); use stop first" >&2
      exit 1
    fi
    xterm -geometry +2000+100 -e yes "maya_mirror activity" >/dev/null 2>&1 &
    pid=$!
    sleep 0.3
    if ! is_our_xterm "${pid}"; then
      echo "xterm (pid ${pid}) did not stay alive; is DISPLAY set and xterm installed?" >&2
      exit 1
    fi
    echo "${pid}" >"${pid_file}"
    echo "started xterm pid ${pid}"
    ;;
  stop)
    if [[ ! -f "${pid_file}" ]]; then
      echo "no pid file; nothing to stop" >&2
      exit 0
    fi
    pid=$(<"${pid_file}")
    if is_our_xterm "${pid}"; then
      kill "${pid}" 2>/dev/null || true
    fi
    rm -f "${pid_file}"
    echo "stopped"
    ;;
  *)
    echo "usage: ${0##*/} scroll|stop" >&2
    exit 2
    ;;
esac
