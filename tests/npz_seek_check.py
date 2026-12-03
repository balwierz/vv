#!/usr/bin/env python3
"""Deflated .npz members are inflated with checkpoints: a range behind the
stream restarts from one. Every read must equal the same read of the .npy.

    npz_seek_check.py VV TMPDIR [--tui]
"""
import base64
import os
import re
import struct
import subprocess
import sys
import zlib

import numpy as np

SPAN = "VV_NPZ_CHECKPOINT_BYTES"


def vv_run(vv, args, span=None):
    env = dict(os.environ)
    env.pop(SPAN, None)
    if span is not None:
        env[SPAN] = str(span)
    return subprocess.run([vv, *args], capture_output=True, env=env, timeout=120)


def npy_bytes(a):
    import io
    buf = io.BytesIO()
    np.save(buf, a)
    return buf.getvalue()


def stored_deflate(data, blocks=None, bad_block=None):
    """`data` as a raw deflate stream of stored blocks. `blocks`: keep that
    many and mark the last one final (a stream that ends early). `bad_block`:
    that block's length check does not match."""
    step = 60000
    parts = [data[i:i + step] for i in range(0, len(data), step)]
    if blocks is not None:
        parts = parts[:blocks]
    out = bytearray()
    for i, p in enumerate(parts):
        nlen = ~len(p) & 0xFFFF
        if i == bad_block:
            nlen ^= 0x0101
        out += struct.pack("<BHH", 1 if i == len(parts) - 1 else 0, len(p), nlen) + p
    return bytes(out)


def zip_one(path, name, comp, raw):
    """A ZIP with one deflated member whose compressed bytes are `comp`."""
    fn = name.encode()
    crc = zlib.crc32(raw)
    local = struct.pack("<IHHHHHIIIHH", 0x04034b50, 20, 0, 8, 0, 0x21, crc,
                        len(comp), len(raw), len(fn), 0) + fn
    cd = struct.pack("<IHHHHHHIIIHHHHHII", 0x02014b50, 20, 20, 0, 8, 0, 0x21, crc,
                     len(comp), len(raw), len(fn), 0, 0, 0, 0, 0, 0) + fn
    eocd = struct.pack("<IHHHHIIH", 0x06054b50, 0, 0, 1, 1, len(cd), len(local) + len(comp), 0)
    with open(path, "wb") as f:
        f.write(local + comp + cd + eocd)


def main():
    vv, tmp = sys.argv[1], sys.argv[2]
    tui = "--tui" in sys.argv[3:]
    rng = np.random.default_rng(11)
    p = os.path.join(tmp, "npzseek_")

    # |S values: the column types need a scan of the whole member, so a
    # --tail of two blocks then reads behind the stream. 14,000 rows of 256
    # columns are four 4,096-row blocks.
    s = rng.integers(97, 123, (14000, 256, 2), dtype=np.uint8).view("S2").reshape(14000, 256)
    np.save(p + "s.npy", s)
    np.savez_compressed(p + "s.npz", s=s)
    for args in (["--tail", "6000"], ["--tail", "9000", "--select", "c3,c200"], []):
        want = vv_run(vv, [*args, "--tsv", "--no-header", p + "s.npy"])
        assert want.returncode == 0, want.stderr
        for span in (None, 65536, 1):
            got = vv_run(vv, ["--tab", "s", *args, "--tsv", "--no-header", p + "s.npz"], span)
            assert got.returncode == 0 and got.stdout == want.stdout, (args, span, got.stderr[-300:])

    # A member of stored deflate blocks: whole, ending early, and with a
    # block that fails its length check.
    a = rng.integers(-1000, 1000, (3000, 100)).astype(np.int32)
    raw = npy_bytes(a)
    np.save(p + "a.npy", a)
    zip_one(p + "a.npz", "a.npy", stored_deflate(raw), raw)
    zip_one(p + "short.npz", "a.npy", stored_deflate(raw, blocks=10), raw)
    zip_one(p + "bad.npz", "a.npy", stored_deflate(raw, bad_block=12), raw)
    want = vv_run(vv, ["--tsv", p + "a.npy"])
    for span in (None, 1):
        got = vv_run(vv, ["--tab", "a", "--tsv", p + "a.npz"], span)
        assert got.returncode == 0 and got.stdout == want.stdout, (span, got.stderr[-300:])
    short = vv_run(vv, ["--tab", "a", "--tsv", p + "short.npz"], 1)
    assert short.returncode == 1 and b"ends at byte 600000, before its data does" in short.stderr, short.stderr
    bad = vv_run(vv, ["--tab", "a", "--tsv", p + "bad.npz"], 1)
    assert bad.returncode == 1 and b"read error in 'a'" in bad.stderr, bad.stderr

    if tui:
        from tui_cursor_check import run

        # Slices visited out of order: each jump back restores a checkpoint
        # in the middle of the member. The first cell of slice i is 1000 + i.
        c = rng.integers(0, 50, (8, 300, 200)).astype(np.int32)
        c[:, 0, 0] = 1000 + np.arange(8)
        np.savez_compressed(p + "c.npz", c=c)
        os.environ[SPAN] = "4096"
        try:
            keys = [b":slice 7\n", b"y", b":slice 3\n", b"y", b"[", b"y", b":slice 6\n", b"y"]
            text, out, hung = run(vv, ["--tab", "c", p + "c.npz"], keys, budget=12)
        finally:
            del os.environ[SPAN]
        copied = re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]+)", out)
        values = [int(base64.b64decode(v).decode().replace("_", "")) for v in copied]
        assert not hung and values == [1007, 1003, 1002, 1006], (values, text[-600:])
    print("deflated .npz members: checkpoint restores match the .npy")
    return 0


if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    sys.exit(main())
