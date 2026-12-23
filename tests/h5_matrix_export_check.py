#!/usr/bin/env python3
"""Loom, Cell Ranger and AnnData CSC matrices read and export in full.

Builds, with h5py, a Loom file (250 genes × 1200 cells, int32 /matrix and a
float32 layer; a repeated gene name gets its Accession appended) and a Cell
Ranger v3 file (300 features × 1500 barcodes, CSC by barcode). Both are
larger than the 1000 × 200 preview they once had: their matrix tabs hold every
row and column, `--tab matrix --tsv` (and the layer) writes every cell and
gene with values equal to the stored matrix transposed, and `--select` of a
few columns (a projected read, as a viewer does) gives the same columns. An AnnData file whose X is a CSC matrix
(1200 cells × 300 genes, written with h5py in AnnData's on-disk layout) must
export as cells × genes equal to the dense matrix (transposed to CSR in
memory by vv when its columns exceed the column cache, VV_CSC_CACHE_BYTES),
and its tab "X" holds every row: a `--select` of a few columns reads each
column once, sorted by row (also when the stored indices are not), and
equals the same columns of the dense matrix.
An AnnData CSR X of 300 genes holds all 300 as columns, a repeated gene
name made unique with " #<index>" and named by --filter.

`--matrix long` on the same tabs must give, row for row, the non-zero cells
of the wide export as (row label, column label, value).

Usage: h5_matrix_export_check.py <vv-binary> <tmpdir>
Exit 0 on success, 1 on failure.
"""
import csv, io, os, subprocess, sys

import h5py
import numpy as np
import scipy.sparse as sp


def export(vv, tab, path, env=None):
    r = subprocess.run([vv, "--tab", tab, "--tsv", path], capture_output=True, text=True,
                       env=dict(os.environ, **(env or {})))
    if r.returncode != 0:
        raise SystemExit("h5_matrix_export: %s %s: exit %d: %s" % (path, tab, r.returncode, r.stderr))
    rows = list(csv.reader(io.StringIO(r.stdout), delimiter="\t"))
    return rows[0], [row[0] for row in rows[1:]], np.array([[float(v) for v in row[1:]] for row in rows[1:]])


def projection_matches(vv, tab, path, head, vals, seed):
    """`--select` of a few scattered and adjacent columns reads only those
    (the viewer's path); they must equal the same columns of the full export."""
    r = np.random.default_rng(seed)
    cols = sorted(set(r.choice(len(head) - 1, 6, replace=False).tolist()) | {len(head) - 2, len(head) - 3})
    names = [head[0]] + [head[c + 1] for c in cols]
    out = subprocess.run([vv, "--tab", tab, "--select", ",".join(names), "--tsv", path],
                         capture_output=True, text=True)
    rows = list(csv.reader(io.StringIO(out.stdout), delimiter="\t"))
    if out.returncode != 0 or not rows or rows[0] != names:
        return "exit %d, header %r (%s)" % (out.returncode, rows[0] if rows else None, out.stderr.strip())
    got = np.array([[float(v) for v in row[1:]] for row in rows[1:]])
    return "" if got.shape == vals[:, cols].shape and np.array_equal(got, vals[:, cols]) else "values differ"


def long_matches_wide(vv, tab, path, env=None):
    head, labels, vals = export(vv, tab, path)
    r = subprocess.run([vv, "--matrix", "long", "--tab", tab, "--tsv", path], capture_output=True, text=True,
                       env=dict(os.environ, **(env or {})))
    if r.returncode != 0:
        return "exit %d: %s" % (r.returncode, r.stderr)
    rows = list(csv.reader(io.StringIO(r.stdout), delimiter="\t"))[1:]
    got = [(a, b, float(c)) for a, b, c in rows]
    want = [(labels[i], head[j + 1], vals[i, j]) for i in range(vals.shape[0])
            for j in range(vals.shape[1]) if vals[i, j] != 0]
    return "" if got == want else "%d long rows, %d non-zero wide cells" % (len(got), len(want))


def main():
    vv, tmp = sys.argv[1], sys.argv[2]
    rng = np.random.default_rng(1)
    bad = []

    G, C = 250, 1200
    loom = os.path.join(tmp, "big.loom")
    m = rng.poisson(0.5, (G, C)).astype(np.int32)
    layer = rng.random((G, C)).astype(np.float32)
    with h5py.File(loom, "w") as f:
        f["matrix"] = m
        f.create_group("row_attrs")["Gene"] = np.array([("g%d" % (i % 240)).encode() for i in range(G)])
        f["row_attrs"]["Accession"] = np.array([("ENSG%d" % i).encode() for i in range(G)])
        f.create_group("col_attrs")["CellID"] = np.array([("c%d" % i).encode() for i in range(C)])
        f.create_group("layers")["spliced"] = layer
    head, labels, vals = export(vv, "matrix", loom)
    if head[:2] != ["CellID", "g0 (ENSG0)"] or head[11] != "g10" or len(head) != G + 1:
        bad.append("loom header %r ... (%d columns)" % (head[:3], len(head)))
    if labels[:2] != ["c0", "c1"] or len(labels) != C or not np.array_equal(vals, m.T):
        bad.append("loom matrix values / cell labels")
    if why := projection_matches(vv, "matrix", loom, head, vals, 1):
        bad.append("loom --select: " + why)
    _, _, lv = export(vv, "layers[spliced]", loom)
    if not np.allclose(lv, layer.T.astype(np.float64)):
        bad.append("loom layer values")

    nf, nb = 300, 1500
    tenx = os.path.join(tmp, "big10x.h5")
    X = sp.random(nf, nb, density=0.05, format="csc", random_state=2, dtype=np.float64)
    X.data = np.ceil(X.data * 10)
    with h5py.File(tenx, "w") as f:
        g = f.create_group("matrix")
        g["barcodes"] = np.array([("BC%d" % i).encode() for i in range(nb)])
        g["data"] = X.data.astype(np.int32)
        g["indices"] = X.indices.astype(np.int64)
        g["indptr"] = X.indptr.astype(np.int64)
        g["shape"] = np.array([nf, nb], dtype=np.int32)
        fe = g.create_group("features")
        fe["id"] = np.array([("ID%d" % i).encode() for i in range(nf)])
        fe["name"] = np.array([("G%d" % (i % 290)).encode() for i in range(nf)])
        fe["feature_type"] = np.array([b"Gene Expression"] * nf)
        fe["genome"] = np.array([b"GRCh38"] * nf)
    head, labels, vals = export(vv, "matrix", tenx)
    if head[:2] != ["barcode", "G0 (ID0)"] or head[11] != "G10" or len(set(head)) != nf + 1:
        bad.append("10x header %r ... (%d unique of %d)" % (head[:3], len(set(head)), len(head)))
    if labels[:2] != ["BC0", "BC1"] or len(labels) != nb or not np.array_equal(vals, X.toarray().T):
        bad.append("10x matrix values / barcodes")
    if why := projection_matches(vv, "matrix", tenx, head, vals, 2):
        bad.append("10x --select: " + why)
    # The matrix tabs themselves hold every row and column.
    for path, rows, cols in ((loom, C, G), (tenx, nb, nf)):
        foot = subprocess.run([vv, "--tab", "matrix", "--schema", path], capture_output=True, text=True).stdout
        if "Rows: %d  |  Cols: %d" % (rows, cols) not in foot or "preview" in foot:
            bad.append("%s matrix tab footer: %r" % (os.path.basename(path), foot.strip().split("\n")[-1]))

    nc, ng = 1200, 300
    h5ad = os.path.join(tmp, "csc.h5ad")
    Y = sp.random(nc, ng, density=0.05, format="csc", random_state=4, dtype=np.float64)
    def index_frame(grp, names):
        grp.attrs["encoding-type"] = "dataframe"
        grp.attrs["encoding-version"] = "0.2.0"
        grp.attrs["_index"] = "_index"
        grp.attrs["column-order"] = np.array([], dtype="S")
        grp.create_dataset("_index", data=np.array(names, dtype="S"))
    with h5py.File(h5ad, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f.attrs["encoding-version"] = "0.1.0"
        x = f.create_group("X")
        x.attrs["encoding-type"] = "csc_matrix"
        x.attrs["encoding-version"] = "0.1.0"
        x.attrs["shape"] = np.array([nc, ng])
        x["data"] = Y.data; x["indices"] = Y.indices.astype(np.int32); x["indptr"] = Y.indptr.astype(np.int64)
        index_frame(f.create_group("obs"), ["c%d" % i for i in range(nc)])
        index_frame(f.create_group("var"), ["g%d" % i for i in range(ng)])
    head, labels, vals = export(vv, "X", h5ad)
    if head[:3] != ["obs", "g0", "g1"] or len(head) != ng + 1 or labels[:2] != ["c0", "c1"] \
            or len(labels) != nc or not np.array_equal(vals, Y.toarray()):
        bad.append("anndata CSC X: header %r, %d rows" % (head[:3], len(labels)))
    if why := projection_matches(vv, "X", h5ad, head, vals, 3):
        bad.append("anndata CSC X --select: " + why)

    # The same export through the whole-matrix stream (the column cache
    # holds less than the request's columns).
    head2, labels2, vals2 = export(vv, "X", h5ad, {"VV_CSC_CACHE_BYTES": "1"})
    if head2 != head or labels2 != labels or not np.array_equal(vals2, Y.toarray()):
        bad.append("anndata CSC X through the stream: %d rows" % len(labels2))

    # Every row of a CSC matrix is in its tab, which is not a preview.
    tabs = subprocess.run([vv, "--list-tabs", h5ad], capture_output=True, text=True).stdout.split("\n")
    if "X" not in tabs or "X (preview)" in tabs:
        bad.append("anndata CSC X of 1200 rows: tabs %r, want 'X'" % tabs)

    # A CSC matrix whose columns store their rows out of order reads the same.
    unsorted = os.path.join(tmp, "csc_unsorted.h5ad")
    with h5py.File(unsorted, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f.attrs["encoding-version"] = "0.1.0"
        x = f.create_group("X")
        x.attrs["encoding-type"] = "csc_matrix"
        x.attrs["encoding-version"] = "0.1.0"
        x.attrs["shape"] = np.array([nc, ng])
        ind, dat = Y.indices.copy(), Y.data.copy()
        for j in range(ng):
            a, b = Y.indptr[j], Y.indptr[j + 1]
            ind[a:b], dat[a:b] = ind[a:b][::-1], dat[a:b][::-1]
        x["data"] = dat; x["indices"] = ind.astype(np.int32); x["indptr"] = Y.indptr.astype(np.int64)
        index_frame(f.create_group("obs"), ["c%d" % i for i in range(nc)])
        index_frame(f.create_group("var"), ["g%d" % i for i in range(ng)])
    head3, labels3, vals3 = export(vv, "X", unsorted)
    if head3 != head or labels3 != labels or not np.array_equal(vals3, Y.toarray()):
        bad.append("anndata CSC X with unsorted indices: values differ")
    if why := projection_matches(vv, "X", unsorted, head, vals, 5):
        bad.append("anndata CSC X with unsorted indices, --select: " + why)

    # The transpose through its scratch file: the entries kept in memory are
    # capped below the matrix's 18,000 (12 bytes each), so rows come back a
    # band at a time: about 9 bands, then a band per row. The scratch file is
    # gone afterwards.
    scratch = os.path.join(tmp, "csc_scratch")
    os.makedirs(scratch, exist_ok=True)
    for cap in ("24000", "1"):
        spill = {"VV_CSC_CACHE_BYTES": "1", "VV_CSC_TRANSPOSE_BYTES": cap, "TMPDIR": scratch}
        for name, path in (("", h5ad), (" with unsorted indices", unsorted)):
            head4, labels4, vals4 = export(vv, "X", path, spill)
            if head4 != head or labels4 != labels or not np.array_equal(vals4, Y.toarray()):
                bad.append("anndata CSC X%s through the scratch file (%s bytes): values differ" % (name, cap))
        if why := long_matches_wide(vv, "X", h5ad, spill):
            bad.append("--matrix long of a CSC X through the scratch file (%s bytes): %s" % (cap, why))
    if os.listdir(scratch):
        bad.append("scratch files left behind: %r" % os.listdir(scratch))

    # Two stored entries for one cell add up, as scipy has it, through the
    # column cache, the in-memory transpose and the scratch file.
    dup = os.path.join(tmp, "csc_dup.h5ad")
    with h5py.File(dup, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f.attrs["encoding-version"] = "0.1.0"
        x = f.create_group("X")
        x.attrs["encoding-type"] = "csc_matrix"
        x.attrs["encoding-version"] = "0.1.0"
        x.attrs["shape"] = np.array([6, 3])
        x["data"] = np.array([1.0, 2.0, 9.0, 4.0, 5.0, 7.0])
        x["indices"] = np.array([1, 4, 1, 0, 5, 5], dtype=np.int32)
        x["indptr"] = np.array([0, 3, 4, 6], dtype=np.int64)
        index_frame(f.create_group("obs"), ["c%d" % i for i in range(6)])
        index_frame(f.create_group("var"), ["g%d" % i for i in range(3)])
    want_dup = sp.csc_matrix(([1.0, 2.0, 9.0, 4.0, 5.0, 7.0], [1, 4, 1, 0, 5, 5], [0, 3, 4, 6]), shape=(6, 3)).toarray()
    for name, env in (("the column cache", {}), ("the transpose", {"VV_CSC_CACHE_BYTES": "1"}),
                      ("the scratch file", {"VV_CSC_CACHE_BYTES": "1", "VV_CSC_TRANSPOSE_BYTES": "24",
                                            "TMPDIR": scratch})):
        _, _, vals5 = export(vv, "X", dup, env)
        if not np.array_equal(vals5, want_dup):
            bad.append("anndata CSC X with a repeated entry through %s: %r" % (name, vals5.tolist()))

    # The same entries by row: a CSR X, and a Cell Ranger matrix.
    dup_row = os.path.join(tmp, "csr_twice.h5ad")
    dup_10x = os.path.join(tmp, "twice10x.h5")
    data, indices = np.array([1.0, 2.0, 9.0, 4.0, 5.0, 7.0]), np.array([1, 4, 1, 0, 5, 5], dtype=np.int32)
    indptr = np.array([0, 3, 4, 6], dtype=np.int64)
    with h5py.File(dup_row, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        x = f.create_group("X")
        x.attrs["encoding-type"] = "csr_matrix"
        x.attrs["shape"] = np.array([3, 6])
        x["data"], x["indices"], x["indptr"] = data, indices, indptr
        index_frame(f.create_group("obs"), ["c%d" % i for i in range(3)])
        index_frame(f.create_group("var"), ["g%d" % i for i in range(6)])
    with h5py.File(dup_10x, "w") as f:
        g = f.create_group("matrix")
        g["data"], g["indices"], g["indptr"] = data.astype(np.int32), indices, indptr
        g["shape"] = np.array([6, 3], dtype=np.int32)
        g["barcodes"] = np.array([b"b0", b"b1", b"b2"])
        g["features/id"] = np.array([b"i%d" % i for i in range(6)])
        g["features/name"] = np.array([b"n%d" % i for i in range(6)])
    for tab, path in (("X", dup_row), ("matrix", dup_10x)):
        _, _, vals6 = export(vv, tab, path)
        if not np.array_equal(vals6, want_dup.T):
            bad.append("%s with a repeated entry: %r" % (os.path.basename(path), vals6.tolist()))

    # A CSR X holds every gene as a column; a repeated gene name gets
    # " #<index>", so --filter can name each copy.
    csr = os.path.join(tmp, "csr_dup.h5ad")
    Z = sp.random(5, 300, density=0.3, format="csr", random_state=5, dtype=np.float64)
    names = ["g%d" % i for i in range(300)]
    names[10] = names[250] = "gD"
    with h5py.File(csr, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f.attrs["encoding-version"] = "0.1.0"
        x = f.create_group("X")
        x.attrs["encoding-type"] = "csr_matrix"
        x.attrs["encoding-version"] = "0.1.0"
        x.attrs["shape"] = np.array([5, 300])
        x["data"] = Z.data; x["indices"] = Z.indices.astype(np.int32); x["indptr"] = Z.indptr.astype(np.int64)
        index_frame(f.create_group("obs"), ["c%d" % i for i in range(5)])
        index_frame(f.create_group("var"), names)
    head, labels, vals = export(vv, "X", csr)
    if len(head) != 301 or head[11] != "gD #10" or head[251] != "gD #250" or head[300] != "g299" \
            or not np.array_equal(vals, Z.toarray()):
        bad.append("anndata CSR X with a repeated gene: header %r ... %r" % (head[10:12], head[250:252]))
    r = subprocess.run([vv, "--tab", "X", "--filter", "`gD #250` > 0", "--count", csr],
                       capture_output=True, text=True)
    if r.stdout.strip() != str(int((Z.toarray()[:, 250] > 0).sum())):
        bad.append("--filter on 'gD #250': %r (%s), want %d" % (r.stdout.strip(), r.stderr.strip(),
                                                              int((Z.toarray()[:, 250] > 0).sum())))

    for tab, path in (("matrix", loom), ("layers[spliced]", loom), ("matrix", tenx), ("X", h5ad)):
        why = long_matches_wide(vv, tab, path)
        if why:
            bad.append("--matrix long %s %s: %s" % (os.path.basename(path), tab, why))

    for b in bad:
        sys.stderr.write("h5_matrix_export: %s\n" % b)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
