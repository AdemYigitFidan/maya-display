import shutil, subprocess, pytest
from gen_edid import build_edid, build_dtd, MODES

def test_length_and_checksums():
    e = build_edid()
    assert len(e) == 256
    assert sum(e[0:128]) % 256 == 0 and sum(e[128:256]) % 256 == 0

def test_header_and_extension_count():
    e = build_edid()
    assert e[0:8] == bytes([0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0])
    assert e[126] == 1
    assert e[20] & 0x80  # digital input

def test_dtd1_is_native_mode():
    d = build_edid()[54:72]
    assert int.from_bytes(d[0:2], "little") == 35225
    assert d[2] | ((d[4] & 0xF0) << 4) == 2944   # h active
    assert d[3] | ((d[4] & 0x0F) << 8) == 160    # h blank
    assert d[5] | ((d[7] & 0xF0) << 4) == 1840   # v active
    assert d[6] | ((d[7] & 0x0F) << 8) == 53     # v blank

def test_name_descriptor():
    e = build_edid()
    descs = [e[54 + 18*i: 72 + 18*i] for i in range(4)]
    names = [d[5:18].split(b"\n")[0] for d in descs if d[0:3] == b"\0\0\0" and d[3] == 0xFC]
    assert names == [b"MAYA-IDEATAB"]

def test_cta_block_has_two_dtds():
    c = build_edid()[128:256]
    assert c[0] == 0x02
    dtd_off = c[2]
    dtds = [c[dtd_off + 18*i: dtd_off + 18*(i+1)] for i in range(2)]
    assert all(int.from_bytes(d[0:2], "little") != 0 for d in dtds)

def test_dtd_roundtrip_all_modes():
    for m in MODES:
        d = build_dtd(m, (274, 171))
        assert len(d) == 18
        assert int.from_bytes(d[0:2], "little") * 10 == m.pclk_khz

@pytest.mark.skipif(shutil.which("edid-decode") is None, reason="edid-decode missing")
def test_edid_decode_check(tmp_path):
    p = tmp_path / "e.bin"; p.write_bytes(build_edid())
    r = subprocess.run(["edid-decode", "--check", str(p)], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr

def test_dtd_sync_fields_all_modes():
    for m in MODES:
        d = build_dtd(m, (274, 171))
        h_fp = d[8] | ((d[11] & 0xC0) << 2)
        h_sw = d[9] | ((d[11] & 0x30) << 4)
        v_fp = (d[10] >> 4) | ((d[11] & 0x0C) << 2)
        v_sw = (d[10] & 0x0F) | ((d[11] & 0x03) << 4)
        assert h_fp == m.h_sync_start - m.h_active
        assert h_sw == m.h_sync_end - m.h_sync_start
        assert v_fp == m.v_sync_start - m.v_active
        assert v_sw == m.v_sync_end - m.v_sync_start
        assert d[12] | ((d[14] & 0xF0) << 4) == 274
        assert d[13] | ((d[14] & 0x0F) << 8) == 171
        assert d[17] == 0x1A

def test_manufacturer_and_version():
    e = build_edid()
    assert e[8:10] == bytes([0x37, 0x21])  # "MYA" (M=13,Y=25,A=1)
    assert e[18:20] == bytes([1, 4]) and e[20] == 0xA5
