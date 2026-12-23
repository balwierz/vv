#!/usr/bin/env python3
"""Check C/F-order leading-axis slices through both NPY and NPZ readers."""
import base64
import pathlib
import re
import subprocess
import sys
import zipfile


def main():
    vv, fixture, scratch = sys.argv[1:4]
    tui = "--tui" in sys.argv[4:]
    expected = {
        "cube": "0\t1\t2\n10\t11\t12\n",
        "tensor": "0\t1\t2\t10\t11\t12\n100\t101\t102\t110\t111\t112\n",
    }
    with zipfile.ZipFile(fixture) as archive:
        for name in archive.namelist():
            member = pathlib.Path(name).stem
            bare = pathlib.Path(scratch) / name
            bare.write_bytes(archive.read(name))
            try:
                for args in ([str(bare)], ["--tab", member, fixture]):
                    if member.startswith("empty_"):
                        result = subprocess.run(
                            [vv, "--count", *args], capture_output=True,
                            text=True, timeout=15, check=True)
                        rows = "2\n" if member == "empty_cols_f" else "0\n"
                        assert result.stdout == rows, (member, result.stdout)
                    else:
                        result = subprocess.run(
                            [vv, "--tsv", "--no-header", *args],
                            capture_output=True, text=True, timeout=15, check=True)
                        first = expected[member.rsplit("_", 1)[0]]
                        assert result.stdout == first, (member, args, result.stdout)
                        # --slice N: the arrays hold 100 or 1000 more per slice.
                        step = 100 if member.startswith("cube_") else 1000
                        second = "".join("\t".join(str(int(v) + step) for v in row.split("\t")) + "\n"
                                         for row in first.splitlines())
                        for n, want in ((0, first), (1, second)):
                            result = subprocess.run(
                                [vv, "--tsv", "--no-header", "--slice", str(n), *args],
                                capture_output=True, text=True, timeout=15, check=True)
                            assert result.stdout == want and not result.stderr, (member, n, result)
                        result = subprocess.run([vv, "--count", "--slice", "2", *args],
                                                capture_output=True, text=True, timeout=15)
                        assert result.returncode == 1 and "has 2 slices (0 to 1)" in result.stderr, result
                if tui and not member.startswith("empty_"):
                    from tui_cursor_check import run

                    # Yank the last cell in row 1 after changing to slice 1,
                    # then jump back to slice 0. Use each container type.
                    width = 3 if member.startswith("cube_") else 6
                    cell = [b"j"] + [b"l"] * (width - 1) + [b"y"]
                    keys = [b"]", *cell, b":slice 0\n", *cell]
                    args = [str(bare)] if width == 3 else [
                        "--tab", member, fixture]
                    text, raw, hung = run(vv, args, keys, budget=12)
                    copied = re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]+)", raw)
                    values = [int(base64.b64decode(value)) for value in copied]
                    want = [112, 12] if width == 3 else [1112, 112]
                    assert not hung and values == want, (member, values, text[-1000:])
                    # The copied command and :w are of the slice shown.
                    out = pathlib.Path(scratch) / "slice1.tsv"
                    out.unlink(missing_ok=True)      # :w asks before overwriting
                    text, raw, hung = run(vv, ["--slice", "1", *args],
                                          [b"Y", f":w {out}\n".encode(), b"[", b"Y"], budget=12)
                    copied = [base64.b64decode(v).decode()
                              for v in re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]+)", raw)]
                    assert not hung and len(copied) == 2, (member, copied, text[-1000:])
                    assert "--slice 1" in copied[0] and "--slice" not in copied[1], copied
                    assert out.read_text().split("\n", 1)[1] == second, out.read_text()
                    out.unlink()
            finally:
                bare.unlink()
    result = subprocess.run([vv, "--slice", "1", "--count", fixture], capture_output=True, text=True, timeout=15)
    assert result.returncode == 1 and "has no axis to slice" in result.stderr, result
    print("NumPy C/F 3D/4D slices and empty axes passed")


if __name__ == "__main__":
    main()
