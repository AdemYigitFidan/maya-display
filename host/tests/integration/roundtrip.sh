#!/usr/bin/env bash
# Loopback round trip: maya-testsend -> maya-testrecv. Usage: roundtrip.sh TESTSEND TESTRECV CLIP
set -u
SEND=$1
RECV=$2
CLIP=$3
VPORT=37183
CPORT=37184

TMP=$(mktemp -d)
SEND_PID=
cleanup() {
    [ -n "$SEND_PID" ] && kill -9 "$SEND_PID" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT
fail() { echo "roundtrip FAIL: $*" >&2; exit 1; }

port_busy() {
    # bash /dev/tcp connect succeeds only if something listens.
    (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null
}
for p in $VPORT $CPORT; do
    port_busy "$p" && fail "port $p is already in use (stale maya-testsend?)"
done

run_pair() { # name, send-args..., -- recv-args...
    local name=$1
    shift
    local sargs=() rargs=()
    while [ "$#" -gt 0 ] && [ "$1" != "--" ]; do sargs+=("$1"); shift; done
    shift
    rargs=("$@")
    "$SEND" --file "$CLIP" --size 1472x920 --video-port $VPORT --control-port $CPORT \
        "${sargs[@]}" >"$TMP/$name.send.out" 2>"$TMP/$name.send.err" &
    SEND_PID=$!
    "$RECV" --out "$TMP/$name.hevc" --video-port $VPORT --control-port $CPORT \
        "${rargs[@]}" >"$TMP/$name.recv.out" 2>"$TMP/$name.recv.err"
    RECV_RC=$?
    wait "$SEND_PID"
    SEND_RC=$?
    SEND_PID=
    echo "[$name] $(cat "$TMP/$name.send.out")"
    echo "[$name] $(cat "$TMP/$name.recv.out")"
    if [ "$RECV_RC" -ne "${EXPECT_RECV_RC:-0}" ] || [ "$SEND_RC" -ne "${EXPECT_SEND_RC:-0}" ]; then
        sed 's/^/  send: /' "$TMP/$name.send.err" >&2
        sed 's/^/  recv: /' "$TMP/$name.recv.err" >&2
        fail "$name: recv rc=$RECV_RC send rc=$SEND_RC"
    fi
}

# Round 1: whole clip at 240 fps, output must be byte-identical.
run_pair full --fps 240 -- --expect-frames 180
cmp "$CLIP" "$TMP/full.hevc" || fail "full: output differs from input"

# Round 2: throttled link, first 60 AUs, sequence must stay continuous (testrecv exits 1 on gaps).
run_pair throttled --fps 240 --frames 60 -- --throttle-bps 2000000 --expect-frames 60
cmp -n "$(stat -c %s "$TMP/throttled.hevc")" "$CLIP" "$TMP/throttled.hevc" ||
    fail "throttled: output is not a prefix of the input"

# Round 2b: every 20th non-IRAP AU damaged; same size, content differs, sender reports corrupted=3.
run_pair corrupt --fps 240 --frames 60 --corrupt-every 20 -- --expect-frames 60
grep -q 'corrupted=3' "$TMP/corrupt.send.out" || fail "corrupt: expected corrupted=3"
[ "$(stat -c %s "$TMP/corrupt.hevc")" -eq "$(stat -c %s "$TMP/throttled.hevc")" ] ||
    fail "corrupt: output size changed (slice damage must keep size)"
if cmp -s -n "$(stat -c %s "$TMP/corrupt.hevc")" "$CLIP" "$TMP/corrupt.hevc"; then
    fail "corrupt: output identical to input"
fi
"$SEND" --file "$CLIP" --size 1472x920 --corrupt-every abc >/dev/null 2>&1
[ "$?" -eq 2 ] || fail "corrupt-every abc: expected exit 2"

# Round 3: sender killed mid-stream; receiver must end cleanly with exit 1 (no hang, no crash).
"$SEND" --file "$CLIP" --size 1472x920 --video-port $VPORT --control-port $CPORT \
    --fps 30 --loop >/dev/null 2>&1 &
SEND_PID=$!
( sleep 1; kill -9 "$SEND_PID" 2>/dev/null ) &
KILLER=$!
timeout 20 "$RECV" --out "$TMP/killed.hevc" --video-port $VPORT --control-port $CPORT \
    >"$TMP/killed.recv.out" 2>"$TMP/killed.recv.err"
RC=$?
wait "$KILLER" 2>/dev/null
wait "$SEND_PID" 2>/dev/null
SEND_PID=
echo "[killed] $(cat "$TMP/killed.recv.out") rc=$RC"
[ "$RC" -eq 1 ] || fail "killed: expected receiver exit 1 on abrupt EOF, got $RC"

echo "roundtrip OK"
