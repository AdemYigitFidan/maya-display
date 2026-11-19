#!/usr/bin/env python3
"""Smoke-test host for the bench app (adb mode). Not the real tbench."""
import socket, struct, subprocess, time, os, threading
ADB = os.path.expanduser("~/Android/Sdk/platform-tools/adb")
for p in (27183, 27184):
    subprocess.check_call([ADB, "reverse", f"tcp:{p}", f"tcp:{p}"])
ls = []
for p in (27183, 27184):
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", p)); s.listen(1); ls.append(s)
print("listening; start the app with --es mode adb")
v, _ = ls[0].accept(); c, _ = ls[1].accept()
for s in (v, c): s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
print("connected")
now = lambda: int(time.monotonic() * 1e6)
sent = {}
def rd(n):
    b = b""
    while len(b) < n:
        r = c.recv(n - len(b))
        if not r: raise EOFError
        b += r
    return b
def ack():
    magic, id_, t = struct.unpack("<IIQ", rd(16))
    ch = magic & 0xff
    assert magic >> 8 == 0x4B4341, hex(magic)
    return ch, id_, (now() - t) / 1000.0
def send(ch, seq, size, chunk=65536):
    t = now(); sent_id = None
    off = 0
    while True:
        n = min(chunk, size - off); off += n
        last = off >= size
        id_ = (ch << 28) | (seq & 0x7ffffff) | ((1 << 27) if last and ch == 0 else 0)
        v.sendall(struct.pack("<IIQ", n, id_, t) + b"\xa5" * n) if ch == 0 else c.sendall(struct.pack("<IIQ", n, id_, t) + b"\xa5" * n)
        if last: return id_
for i in range(10):
    sid = send(1, i, 64); ch, id_, rtt = ack()
    print(f"ctrl seq={i} ack ch={ch} id_match={id_==sid} rtt={rtt:.3f} ms")
for i in range(5):
    sid = send(0, i, 256000); ch, id_, rtt = ack()
    print(f"video seq={i} ack ch={ch} id_match={id_==sid} rtt={rtt:.3f} ms")
