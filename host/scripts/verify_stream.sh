#!/usr/bin/env bash
# Validate an encode_smoke stream (S07). ffmpeg/ffprobe are used as command-line validators only.
#
# Usage: verify_stream.sh <file.hevc> <file.csv> <WxH> [--levels]
#        verify_stream.sh <file.hevc> --no-csv <WxH>      (checks 1-3 only, no sidecar)
#
# CSV format: line 1 "# p_cap=<B> idr_cap=<B> refine_cap=<B> mode=<WxH> coded=<WxH> crop_r=<n>
# crop_b=<n>", line 2 "idx,kind,idr,qp,bytes,import_us,vpp_us,encode_us,total_us"
# (kind Normal|Refinement, idr 0|1), then one row per encoded frame.
#
# Checks (each failure prints a message and exits 1):
#   1. ffprobe: hevc / Main / visible size == WxH (proves the conformance window is honoured)
#   2. ffprobe frames: only I and P (no B); with CSV: count, I positions, pkt_size == CSV bytes
#   3. ffmpeg decode: no errors
#   4. SPS (trace_headers): reorder 0, dpb 1, latency 0, full range, BT.709 colour, coded size, crop
#   5. CSV caps: Normal P <= p_cap, IDR <= idr_cap, Refinement <= refine_cap; summary
#   6. --levels: signalstats YMAX >= 253 and YMIN <= 2 (full range survives the whole chain)
set -euo pipefail

usage() {
  echo "usage: ${0##*/} <file.hevc> <file.csv|--no-csv> <WxH> [--levels]" >&2
  exit 2
}

[[ $# -ge 3 ]] || usage
file=$1
csv=$2
want=$3
levels=0
if [[ $# -ge 4 ]]; then
  [[ "$4" == "--levels" ]] || usage
  levels=1
fi
no_csv=0
if [[ "${csv}" == "--no-csv" ]]; then
  no_csv=1
  [[ ${levels} -eq 0 ]] || { echo "FAIL: --levels cannot be combined with --no-csv" >&2; exit 2; }
fi
[[ -f "${file}" ]] || { echo "FAIL: no such stream: ${file}" >&2; exit 1; }
if [[ ${no_csv} -eq 0 && ! -f "${csv}" ]]; then
  echo "FAIL: no such CSV: ${csv}" >&2
  exit 1
fi
[[ "${want}" =~ ^[0-9]+x[0-9]+$ ]] || usage
for tool in ffprobe ffmpeg python3; do
  command -v "${tool}" >/dev/null || { echo "FAIL: ${tool} not found" >&2; exit 1; }
done

tmp=$(mktemp -d)
trap 'rm -rf "${tmp}"' EXIT
fail() {
  echo "FAIL: $*" >&2
  exit 1
}

# --- 1. stream properties ---
ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,profile,width,height \
  -of default=nw=1 "${file}" </dev/null >"${tmp}/stream.txt" || fail "ffprobe could not read ${file}"
codec=$(sed -n 's/^codec_name=//p' "${tmp}/stream.txt")
profile=$(sed -n 's/^profile=//p' "${tmp}/stream.txt")
w=$(sed -n 's/^width=//p' "${tmp}/stream.txt")
h=$(sed -n 's/^height=//p' "${tmp}/stream.txt")
[[ "${codec}" == "hevc" ]] || fail "codec is '${codec}', expected hevc"
[[ "${profile}" == "Main" ]] || fail "profile is '${profile}', expected Main"
[[ "${w}x${h}" == "${want}" ]] || fail "visible size ${w}x${h}, expected ${want} (conformance window?)"
echo "ok 1: hevc Main ${w}x${h}"

# --- 2. frame types / sizes ---
# ffprobe prints pkt_size,pict_type per frame.
ffprobe -v error -select_streams v:0 -show_frames -show_entries frame=pict_type,pkt_size \
  -of csv=p=0 "${file}" </dev/null >"${tmp}/frames.csv" || fail "ffprobe -show_frames failed"
python3 -I - "${tmp}/frames.csv" "$([[ ${no_csv} -eq 1 ]] && echo - || echo "${csv}")" <<'PY'
import sys

frames = []
for line in open(sys.argv[1]):
    line = line.strip()
    if line:
        size, kind = line.split(",")
        frames.append((int(size), kind))
if not frames:
    sys.exit("FAIL: no frames in the stream")
kinds = [k for _, k in frames]
bad = sorted(set(kinds) - {"I", "P"})
if bad:
    sys.exit("FAIL: unexpected picture types %s (B-frames / unknown)" % bad)
if kinds[0] != "I":
    sys.exit("FAIL: first frame is %s, expected I" % kinds[0])
print("ok 2a: %d frames, %d I, %d P, no B" % (len(frames), kinds.count("I"), kinds.count("P")))
if sys.argv[2] == "-":
    sys.exit(0)

rows = []
for line in open(sys.argv[2]):
    if line.startswith("#") or line.startswith("idx,"):
        continue
    f = line.strip().split(",")
    if len(f) >= 5:
        rows.append((f[1], int(f[2]), int(f[4])))
if len(rows) != len(frames):
    sys.exit("FAIL: CSV has %d rows but the stream has %d frames" % (len(rows), len(frames)))
for i, ((size, kind), (_, idr, nbytes)) in enumerate(zip(frames, rows)):
    if (kind == "I") != (idr == 1):
        sys.exit("FAIL: frame %d is %s in the stream but idr=%d in the CSV" % (i, kind, idr))
    if size != nbytes:
        sys.exit("FAIL: frame %d pkt_size %d != CSV bytes %d" % (i, size, nbytes))
print("ok 2b: I positions and pkt_size match the CSV exactly")
PY

# --- 3. decode ---
ffmpeg -nostdin -v error -i "${file}" -f null - >"${tmp}/decode.txt" 2>&1 || fail "ffmpeg decode returned an error"
if [[ -s "${tmp}/decode.txt" ]]; then
  head -5 "${tmp}/decode.txt" >&2
  fail "ffmpeg reported decode errors"
fi
echo "ok 3: decodes without errors"

if [[ ${no_csv} -eq 1 ]]; then
  echo "VERIFY PASS (checks 1-3 only, --no-csv)"
  exit 0
fi

# --- 4. SPS fields ---
ffmpeg -nostdin -v trace -i "${file}" -c copy -bsf:v trace_headers -frames:v 1 -f null - >"${tmp}/trace.txt" 2>&1 \
  || fail "ffmpeg trace_headers failed"
python3 -I - "${tmp}/trace.txt" "${csv}" <<'PY'
import re
import sys

hdr = open(sys.argv[2]).readline()
if not hdr.startswith("#"):
    sys.exit("FAIL: CSV first line is not a '# key=value' header")
meta = dict(kv.split("=", 1) for kv in hdr[1:].split())
want = {
    "sps_max_num_reorder_pics[0]": 0,
    "sps_max_dec_pic_buffering_minus1[0]": 1,
    "sps_max_latency_increase_plus1[0]": 0,
    "video_full_range_flag": 1,
    "colour_primaries": 1,
    "transfer_characteristics": 1,
    "matrix_coefficients": 1,
}
cw, ch = (int(x) for x in meta["coded"].split("x"))
want["pic_width_in_luma_samples"] = cw
want["pic_height_in_luma_samples"] = ch
want["conf_win_right_offset"] = int(meta["crop_r"])
want["conf_win_bottom_offset"] = int(meta["crop_b"])

# First occurrence of each syntax element (the first SPS); a missing conf_win_* means offset 0.
got = {}
pat = re.compile(r"\s(\S+)\s+[01]*\s*=\s*(-?\d+)\s*$")
for line in open(sys.argv[1], errors="replace"):
    if "trace_headers" not in line:
        continue
    m = pat.search(line)
    if m and m.group(1) in want and m.group(1) not in got:
        got[m.group(1)] = int(m.group(2))
for k in ("conf_win_right_offset", "conf_win_bottom_offset"):
    if k not in got and want[k] == 0:
        got[k] = 0
errs = []
for k, v in want.items():
    if got.get(k) != v:
        errs.append("%s = %s, expected %d" % (k, got.get(k), v))
if errs:
    sys.exit("FAIL: SPS mismatch:\n  " + "\n  ".join(errs))
print("ok 4: SPS fields as expected (coded %dx%d, crop r=%d b=%d, full range, BT.709, no reorder)"
      % (cw, ch, want["conf_win_right_offset"], want["conf_win_bottom_offset"]))
PY

# --- 5. CSV caps + summary ---
python3 -I - "${csv}" <<'PY'
import sys

lines = open(sys.argv[1]).read().splitlines()
meta = dict(kv.split("=", 1) for kv in lines[0][1:].split())
p_cap, idr_cap, refine_cap = (int(meta[k]) for k in ("p_cap", "idr_cap", "refine_cap"))
rows = []
for line in lines[1:]:
    if line.startswith("idx,") or not line.strip():
        continue
    f = line.split(",")
    rows.append((f[1], int(f[2]), int(f[3]), int(f[4])))
if not rows:
    sys.exit("FAIL: CSV has no frame rows")
normal_p = [b for k, idr, _, b in rows if k == "Normal" and idr == 0]
idrs = [b for _, idr, _, b in rows if idr == 1]
refine = [b for k, idr, _, b in rows if k == "Refinement" and idr == 0]
errs = []
if normal_p and max(normal_p) > p_cap:
    errs.append("max Normal P %d > p_cap %d" % (max(normal_p), p_cap))
if idrs and max(idrs) > idr_cap:
    errs.append("max IDR %d > idr_cap %d" % (max(idrs), idr_cap))
if refine and max(refine) > refine_cap:
    errs.append("max Refinement %d > refine_cap %d" % (max(refine), refine_cap))
if errs:
    sys.exit("FAIL: cap exceeded: " + "; ".join(errs))
total = sum(r[3] for r in rows)
qps = [r[2] for r in rows]
print("ok 5: %d frames (%d IDR, %d Refinement, %d Normal P); avg %.2f Mbit/s at 60 fps pacing; "
      "QP %d..%d; max Normal P %d B (cap %d); max IDR %d B (cap %d); max Refinement %d B (cap %d)"
      % (len(rows), len(idrs), len(refine), len(normal_p), total * 8 / (len(rows) / 60.0) / 1e6,
         min(qps), max(qps), max(normal_p or [0]), p_cap, max(idrs or [0]), idr_cap,
         max(refine or [0]), refine_cap))
PY

# --- 6. full-range levels ---
if [[ ${levels} -eq 1 ]]; then
  ffmpeg -nostdin -v error -i "${file}" -vf "signalstats,metadata=mode=print:file=${tmp}/stats.txt" -f null - \
    || fail "signalstats pass failed"
  python3 -I - "${tmp}/stats.txt" <<'PY'
import sys

ymax, ymin = [], []
for line in open(sys.argv[1]):
    if "lavfi.signalstats.YMAX=" in line:
        ymax.append(int(line.rsplit("=", 1)[1]))
    elif "lavfi.signalstats.YMIN=" in line:
        ymin.append(int(line.rsplit("=", 1)[1]))
if not ymax or not ymin:
    sys.exit("FAIL: signalstats produced no YMAX/YMIN values")
print("levels: %d frames, max(YMAX)=%d, min(YMIN)=%d" % (len(ymax), max(ymax), min(ymin)))
if max(ymax) < 253 or min(ymin) > 2:
    sys.exit("FAIL: levels not full range (need max(YMAX) >= 253 and min(YMIN) <= 2)")
print("ok 6: full range preserved (white >= 253, black <= 2)")
PY
fi
echo "VERIFY PASS"
