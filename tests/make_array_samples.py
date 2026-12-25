#!/usr/bin/env python3
"""HDF5, AnnData, MuData, Zarr and NumPy files with what the fixtures lack:
boolean matrices, no X, joint MuData matrices, a uint64 fill value, float16.

Usage: make_array_samples.py DIR
"""
import json
import os
import sys

import h5py
import numpy as np

d = sys.argv[1]
txt = h5py.string_dtype()
m = np.array([[1, 0, 1], [0, 0, 1], [1, 1, 0], [0, 1, 0]], dtype=bool)

def enc(o, kind, version="0.2.0"):
    o.attrs["encoding-type"], o.attrs["encoding-version"] = kind, version
    return o
def frame(p, name, index, **cols):
    g = enc(p.create_group(name), "dataframe")
    g.attrs["_index"], g.attrs["column-order"] = "_index", np.array(list(cols), dtype=txt)
    enc(g.create_dataset("_index", data=np.array(index, dtype=object), dtype=txt), "string-array")
    for k, v in cols.items(): g[k] = v
def group(p, name): return enc(p.create_group(name), "dict", "0.1.0")
def csr(p, name, a):
    rows, cols = np.nonzero(a)
    g = enc(p.create_group(name), "csr_matrix", "0.1.0")
    g.attrs["shape"] = a.shape
    g["data"], g["indices"] = a[rows, cols], cols.astype("i4")
    g["indptr"] = np.concatenate([[0], np.cumsum((a != 0).sum(1))]).astype("i4")
def anndata(p, x=None):
    enc(p, "anndata", "0.1.0")
    frame(p, "obs", list("wxyz"), a=[1, 2, 3, 4])
    frame(p, "var", ["g1", "g2", "g3"], g=[1, 2, 3])
    if x is not None: p["X"] = x

with h5py.File(f"{d}/bool.h5", "w") as f:
    f["mask"] = m
    f["big"] = np.arange(4, dtype="u8").reshape(2, 2) + 2**63
with h5py.File(f"{d}/bool.h5ad", "w") as f:
    anndata(f, m)
    group(f, "obsm")["flags"] = m[:, :2]
    u = group(f, "uns")
    u["on"], u["off"], u["both"] = True, False, np.array([True, False])
with h5py.File(f"{d}/nox.h5ad", "w") as f:
    anndata(f)
    group(f, "obsm")["pca"] = np.arange(8.0).reshape(4, 2)
with h5py.File(f"{d}/joint.h5mu", "w") as f:
    enc(f, "MuData", "0.1.0")
    mod = f.create_group("mod")
    anndata(mod.create_group("rna"), np.arange(12, dtype="f4").reshape(4, 3))
    anndata(mod.create_group("prot"), m.astype("f4"))
    frame(f, "obs", list("wxyz"), j=[5, 6, 7, 8])
    frame(f, "var", ["g1", "g2", "g3"], k=[1, 2, 3])
    o = group(f, "obsm")
    o["X_wnn"], o["rna"] = np.arange(8.0).reshape(4, 2), np.ones(4, bool)
    csr(group(f, "obsp"), "conn", np.eye(4))
    group(f, "uns")["k"] = 5

# Zarr v2 by hand: the second chunk is not stored, so it holds the fill value.
os.makedirs(f"{d}/fill.zarr/u")
json.dump({"zarr_format": 2}, open(f"{d}/fill.zarr/.zgroup", "w"))
json.dump({"zarr_format": 2, "shape": [4], "chunks": [2], "dtype": "<u8", "fill_value": 2**64 - 1, "order": "C",
           "compressor": None, "filters": None}, open(f"{d}/fill.zarr/u/.zarray", "w"))
np.array([1, 2**63 + 5], dtype="<u8").tofile(f"{d}/fill.zarr/u/0")

np.save(f"{d}/half.npy", np.array([[0.5, 1.5], [np.nan, 65504], [2, -np.inf]], dtype="<f2"))
