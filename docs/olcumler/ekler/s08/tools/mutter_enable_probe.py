#!/usr/bin/env python3
"""S08 spike D: enable/disable the forced DP-5 output through Mutter's DisplayConfig D-Bus API
(the API GNOME Settings uses) instead of RandR behind Mutter's back, and measure:
  - when Mutter lists the new monitor after `status=on`,
  - whether Mutter enables it by itself,
  - DPMS/enabled and time to the first live vblank after ApplyMonitorsConfig.
One cycle per run. Disable order: Mutter config without the monitor -> wait -> sysfs off.
Usage: mutter_enable_probe.py <vbl_probe_bin> <out_dir> [--probe]
  --storm: after enable, re-probe RandR continuously during the observation (spike F).
  --probe: one explicit RandR re-probe right after status=on and after status=off (spike E).
"""
import subprocess
import sys
import time

from gi.repository import Gio, GLib

CONN = "DisplayPort-4"
STATUS = "/sys/class/drm/card2-DP-5/status"
SYS = "/sys/class/drm/card2-DP-5"
probe_bin, out_dir = sys.argv[1], sys.argv[2]

bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)


def call(method, args=None):
    r = bus.call_sync("org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
                      "org.gnome.Mutter.DisplayConfig", method, args, None,
                      Gio.DBusCallFlags.NONE, 10000, None)
    return r.unpack()


def state():
    serial, monitors, logical, props = call("GetCurrentState")
    return serial, monitors, logical, props


def find_monitor(monitors):
    for spec, modes, _props in monitors:
        if spec[0] == CONN:
            return spec, modes
    return None, None


def in_logical(logical):
    return any(m[0] == CONN for lm in logical for m in lm[5])


def edp_entry(monitors, logical):
    for lm in logical:
        for m in lm[5]:
            if m[0].startswith("eDP"):
                for spec, modes, _ in monitors:
                    if spec[0] == m[0]:
                        cur = [md[0] for md in modes if md[6].get("is-current")]
                        return lm, m[0], cur[0]
    raise SystemExit("eDP not found in Mutter state")


def apply(serial, logical_list):
    call("ApplyMonitorsConfig",
         GLib.Variant("(uua(iiduba(ssa{sv}))a{sv})", (serial, 1, logical_list, {})))


def read(p):
    with open(p) as f:
        return f.read().strip()


def write(p, v):
    with open(p, "w") as f:
        f.write(v)


log = open(f"{out_dir}/mutter_probe.log", "w")


def note(msg):
    line = f"{(time.monotonic() - T0) * 1000:8.0f} ms  {msg}"
    print(line)
    log.write(line + "\n")
    log.flush()


assert read(STATUS) == "disconnected", "DP-5 must be off at start"
vbl = open(f"{out_dir}/mutter_vbl.log", "w")
T0 = time.monotonic()
probe_args = [probe_bin, "/dev/dri/card2", "1", "40"] if probe_bin.endswith("_ev") else [probe_bin, "/dev/dri/card2", "1", "400", "100"]
probe = subprocess.Popen(probe_args, stdout=vbl)
write(STATUS, "on")
note("status=on written")
if "--probe" in sys.argv:
    subprocess.run(["xrandr"], stdout=subprocess.DEVNULL)  # one explicit RandR re-probe
    note("one xrandr re-probe done")

listed = auto = False
for _ in range(40):  # up to 10 s: does Mutter list / enable it by itself?
    serial, monitors, logical, _ = state()
    spec, modes = find_monitor(monitors)
    if spec and not listed:
        listed = True
        note(f"Mutter lists {CONN}: {len(modes)} modes, serial {serial}")
    if spec and in_logical(logical):
        auto = True
        note("Mutter enabled it by itself (logical monitor present)")
        break
    time.sleep(0.25)

if listed and not auto:
    serial, monitors, logical, _ = state()
    spec, modes = find_monitor(monitors)
    pref = [m for m in modes if m[6].get("is-preferred")] or modes
    mode_id = pref[0][0]
    edp_lm, edp_name, edp_mode = edp_entry(monitors, logical)
    cfg = [
        (edp_lm[0], edp_lm[1], 1.0, 0, True, [(edp_name, edp_mode, {})]),
        (edp_lm[0] + 1920, 0, 1.0, 0, False, [(CONN, mode_id, {})]),
    ]
    note(f"ApplyMonitorsConfig: {edp_name} {edp_mode} + {CONN} {mode_id} at +1920+0")
    apply(serial, cfg)

storm = None
if "--storm" in sys.argv:  # spike F: keep re-probing like maya-hostd settle did
    storm = subprocess.Popen(["bash", "-c", "for i in $(seq 40); do xrandr >/dev/null; sleep 0.5; done"])
    note("xrandr re-probe storm started (every ~0.5 s + probe time)")
for i in range(16):  # 8 s observation
    time.sleep(0.5)
    if i in (1, 4, 15):
        note(f"dpms={read(SYS + '/dpms')} enabled={read(SYS + '/enabled')}")

if storm:
    storm.terminate()
    storm.wait()
    note("storm stopped")
# Disable through Mutter first, then the sysfs force.
serial, monitors, logical, _ = state()
if in_logical(logical):
    edp_lm, edp_name, edp_mode = edp_entry(monitors, logical)
    apply(serial, [(0, 0, 1.0, 0, True, [(edp_name, edp_mode, {})])])
    note("ApplyMonitorsConfig: eDP only")
time.sleep(3)
write(STATUS, "off")
note("status=off written")
if "--probe" in sys.argv:
    subprocess.run(["xrandr"], stdout=subprocess.DEVNULL)
    note("one xrandr re-probe done (after off)")
time.sleep(2)
probe.terminate()
probe.wait()
first = None
with open(f"{out_dir}/mutter_vbl.log") as f:
    for line in f:
        p = line.split()
        if len(p) > 2 and p[2] == "rc=0":
            first = p[0]
            break
note(f"first live vblank at probe t={first} ms (probe started at ~0)")
