#!/usr/bin/env bash
# Development helper: generate continuous screen activity on the virtual
# output (to the right of the 1920-wide eDP) so capture has changing frames.
#
# Usage: gen_activity.sh scroll|levels|stop
#   scroll  open an xterm at +2000+100 running a fast-scrolling command and
#           record its PID in $XDG_RUNTIME_DIR/maya-activity.pid
#   levels  open two static xterms (pure white at +2000+100, pure black at
#           +2000+700) for the full-range check; PIDs go to the same pid file
#   stop    kill exactly those PIDs and remove the pid file
set -euo pipefail

pid_file="${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is not set}/maya-activity.pid"

# True only if the pid is alive AND is an xterm (guards against pid reuse).
is_our_xterm() {
  [[ "$1" =~ ^[0-9]+$ ]] && [[ "$(cat "/proc/$1/comm" 2>/dev/null)" == xterm ]]
}

case "${1:-}" in
  scroll)
    if [[ -f "${pid_file}" ]] && is_our_xterm "$(head -n1 "${pid_file}")"; then
      echo "already running (pid $(head -n1 "${pid_file}")); use stop first" >&2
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
  levels)
    if [[ -f "${pid_file}" ]] && is_our_xterm "$(head -n1 "${pid_file}")"; then
      echo "already running (pid $(head -n1 "${pid_file}")); use stop first" >&2
      exit 1
    fi
    xterm -bg '#ffffff' -fg '#000000' -geometry 100x25+2000+100 -e sleep 3600 >/dev/null 2>&1 &
    pid_white=$!
    xterm -bg '#000000' -fg '#ffffff' -geometry 100x25+2000+700 -e sleep 3600 >/dev/null 2>&1 &
    pid_black=$!
    sleep 0.3
    if ! is_our_xterm "${pid_white}" || ! is_our_xterm "${pid_black}"; then
      kill "${pid_white}" "${pid_black}" 2>/dev/null || true
      echo "xterm did not stay alive; is DISPLAY set and xterm installed?" >&2
      exit 1
    fi
    printf '%s\n%s\n' "${pid_white}" "${pid_black}" >"${pid_file}"
    echo "started xterms pid ${pid_white} ${pid_black}"
    ;;
  stop)
    if [[ ! -f "${pid_file}" ]]; then
      echo "no pid file; nothing to stop" >&2
      exit 0
    fi
    while read -r pid; do
      if is_our_xterm "${pid}"; then
        kill "${pid}" 2>/dev/null || true
      fi
    done <"${pid_file}"
    rm -f "${pid_file}"
    echo "stopped"
    ;;
  *)
    echo "usage: ${0##*/} scroll|levels|stop" >&2
    exit 2
    ;;
esac
