// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// HDF5, AnnData, Loom and 10x Cell Ranger HDF5.

#include "internal.hpp"
#include "store.hpp"

// ── HDF5 / AnnData viewer (`.h5ad` / `.h5` / `.hdf5` / `.loom`) ──────────────
//
// One Hdf5Source instance == one TUI tab. Tab 0 is either:
//   - For AnnData: a "summary" tab (shape, X encoding, layer count, …).
//   - For generic HDF5: a "hierarchy" tab — one row per H5Lvisit object
//     with path / kind / shape / dtype / compression / n_attrs columns.
// Sibling tabs (one per AnnData component or one per 1-/2-D HDF5 dataset)
// are constructed lazily via the existing WorkbookSource sibling-expansion
// path in main(). The HDF5 file handle is refcounted across siblings so
// the file stays open exactly as long as any tab references it (mirrors
// SqliteSource's shared_ptr<sqlite3> trick).
//
// All read-time densification happens through small helpers that build
// arrow::Tables column by column from hyperslab selections — Arrow
// columns become typed (int64 / double / utf8) per HDF5 datatype class,
// so `--filter`, `--describe`, sort, and search all work out of the box.

// ── LZF (HDF5 filter 32000) ────────────────────────────────────────────────
//
// h5py's `compression="lzf"` (used by `write_h5ad(compression="lzf")`) stores
// chunks with LZF, registered as HDF5 filter 32000 inside h5py's own process.
// libhdf5 does not include it, so vv registers a decoder for it (decoding only:
// vv never writes HDF5).
//
// LZF stream: a sequence of items, each starting with a control byte `c`.
//   c < 32   literal run: the next c+1 input bytes are copied to the output.
//   c >= 32  back reference: length L = c >> 5 (if 7, add the next byte), offset
//            ((c & 31) << 8) + next byte; copy L+2 bytes starting offset+1 bytes
//            back in the output (the source may overlap the destination).
namespace h5lzf {

// Decode `in` into `out`. Returns the decoded length, or 0 on failure: with
// *out_too_small set when `out` ran out of room, otherwise for a malformed
// stream (truncated item, or a back reference before the start of the output).
// Every access is bounds-checked; chunk bytes come from the file.
size_t decode(const uint8_t* in, size_t in_len, uint8_t* out, size_t out_len,
              bool* out_too_small) {
    *out_too_small = false;
    size_t ip = 0, op = 0;
    while (ip < in_len) {
        unsigned ctrl = in[ip++];
        if (ctrl < 32) {                              // literal run
            size_t n = (size_t)ctrl + 1;
            if (in_len - ip < n) return 0;
            if (out_len - op < n) { *out_too_small = true; return 0; }
            std::memcpy(out + op, in + ip, n);
            ip += n; op += n;
        } else {                                      // back reference
            size_t len = ctrl >> 5;
            size_t off = (size_t)(ctrl & 31) << 8;
            if (ip >= in_len) return 0;
            if (len == 7) {
                len += in[ip++];
                if (ip >= in_len) return 0;
            }
            off += in[ip++];
            len += 2;
            if (off >= op) return 0;                  // reference before output start
            if (out_len - op < len) { *out_too_small = true; return 0; }
            size_t ref = op - off - 1;
            for (size_t k = 0; k < len; ++k) out[op++] = out[ref++];
        }
    }
    return op;
}

}  // namespace h5lzf

namespace h5v {

// Look up a string attribute on an HDF5 object. Returns "" when absent
// or non-string.
std::string read_string_attr(hid_t obj, const char* name) {
    if (H5Aexists(obj, name) <= 0) return std::string{};
    hid_t a = H5Aopen(obj, name, H5P_DEFAULT);
    if (a < 0) return std::string{};
    // H5Aread writes one element per dataspace point, so an array-valued
    // attribute (npoints > 1) would overflow the single-element buffers below
    // (and, in the variable-length case, leak every pointer past the first).
    // We only support a scalar string here; treat anything else as absent.
    hid_t sp = H5Aget_space(a);
    hssize_t npoints = (sp >= 0) ? H5Sget_simple_extent_npoints(sp) : -1;
    if (sp >= 0) H5Sclose(sp);
    if (npoints != 1) { H5Aclose(a); return std::string{}; }
    hid_t t = H5Aget_type(a);
    H5T_class_t cls = H5Tget_class(t);
    std::string out;
    if (cls == H5T_STRING) {
        if (H5Tis_variable_str(t)) {
            char* buf = nullptr;
            hid_t mt = H5Tcopy(H5T_C_S1);
            H5Tset_size(mt, H5T_VARIABLE);
            H5Tset_cset(mt, H5T_CSET_UTF8);
            if (H5Aread(a, mt, &buf) >= 0 && buf) {
                out = buf;
                H5free_memory(buf);
            }
            H5Tclose(mt);
        } else {
            size_t sz = H5Tget_size(t);
            std::string buf(sz, '\0');
            if (H5Aread(a, t, buf.data()) >= 0) {
                size_t n = strnlen(buf.data(), sz);
                out.assign(buf.data(), n);
            }
        }
    }
    H5Tclose(t);
    H5Aclose(a);
    return out;
}

// Whether a child link exists directly under `parent`.
static bool link_exists(hid_t parent, const char* name) {
    return H5Lexists(parent, name, H5P_DEFAULT) > 0;
}

// Why `dset` cannot be read: the first filter in its pipeline that this HDF5
// build cannot decode (third-party codecs such as LZF or Blosc, which a Python
// writer registers in its own process), else a generic read failure.
static std::string h5_read_why(hid_t dset) {
    std::string why = "read failed";
    hid_t dcpl = H5Dget_create_plist(dset);
    if (dcpl < 0) return why;
    int nf = H5Pget_nfilters(dcpl);
    for (int i = 0; i < nf; ++i) {
        unsigned flags = 0, fcfg = 0;
        size_t nelm = 0;
        char fname[64] = {0};
        H5Z_filter_t id = H5Pget_filter2(dcpl, (unsigned)i, &flags, &nelm, nullptr,
                                         sizeof fname, fname, &fcfg);
        if (id >= 0 && H5Zfilter_avail(id) <= 0) {
            why = "compression filter '" + std::string(fname[0] ? fname : "unnamed") +
                  "' (HDF5 filter id " + std::to_string((int)id) +
                  ") is not available in this build";
            break;
        }
    }
    H5Pclose(dcpl);
    return why;
}

// "'<dataset path>': cannot read HDF5 dataset: <why>".
std::string h5_read_failure(hid_t dset) {
    std::string name = "?";
    ssize_t n = H5Iget_name(dset, nullptr, 0);
    if (n > 0) {
        std::string s((size_t)n + 1, '\0');
        H5Iget_name(dset, s.data(), s.size());
        s.resize((size_t)n);
        name = s;
    }
    return "'" + name + "': cannot read HDF5 dataset: " + h5_read_why(dset);
}

// First dataset-read failure while building the current tab (see build_table).
// A failed H5Dread leaves the caller's zero-initialised buffer untouched, so the
// readers stop and return an error; the failure is also recorded here because
// several callers treat a failed column read as "skip this column" and the
// obs/var row labels are read best-effort — build_table then fails the tab
// instead of showing a table with columns silently zeroed or missing.
static thread_local std::string t_h5_read_error;
// Set by a tab builder that reads only part of a dataset (the preview caps):
// the shown and full shape. Collected by Hdf5Source::build_table, the same way
// as t_h5_read_error, so the cap sites need no extra parameters.
static thread_local PreviewLimit t_h5_preview;
static void h5_note_preview(int64_t shown_rows, int64_t full_rows,
                            int64_t shown_cols, int64_t full_cols) {
    t_h5_preview = PreviewLimit{shown_rows, full_rows, shown_cols, full_cols};
}

// Make matrix column names unique, so every gene can be named (--select,
// --filter, --sort look a name up, and a repeated one is ambiguous): a name
// that repeats gets its second ID appended, " (<alt[i]>)" (Loom's Accession,
// gene_ids), or " #<i>" when there is none. Empty names are left as they are.
static void unique_column_names(std::vector<std::string>* names, const std::vector<std::string>& alt) {
    std::unordered_map<std::string, int> seen;
    for (const auto& n : *names) ++seen[n];
    for (size_t i = 0; i < names->size(); ++i) {
        std::string& n = (*names)[i];
        if (n.empty() || seen[n] < 2) continue;
        n += i < alt.size() && !alt[i].empty() ? " (" + alt[i] + ")" : " #" + std::to_string(i);
    }
}

// Floating-point data is read as double; a float32 dataset becomes a float32
// column again (the double holds each float exactly), so its type, its text
// (shortest float32 form) and its memory are the stored ones.
static bool is_float32(const ArrayInfo& ai) { return ai.cls == VClass::Float && ai.itemsize == 4; }

static bool is_uint64_dataset(hid_t d) {
    hid_t t = H5Dget_type(d);
    const bool u = H5Tget_class(t) == H5T_INTEGER && H5Tget_size(t) == 8 && H5Tget_sign(t) == H5T_SGN_NONE;
    H5Tclose(t);
    return u;
}

// Integer data is read as int64; uint64 data keeps its type, and the int64s a
// Store returns for it are its bits.
static bool is_uint64(const ArrayInfo& ai) { return ai.cls == VClass::Int && ai.dtype == "uint64"; }
static std::shared_ptr<arrow::DataType> int_type(bool u64) { return u64 ? arrow::uint64() : arrow::int64(); }
template <typename Get>
static arrow::Result<std::shared_ptr<arrow::Array>> int_column(int64_t n, bool u64, Get get) {
    arrow::TypedBufferBuilder<int64_t> b;
    ARROW_RETURN_NOT_OK(b.Reserve(n));
    for (int64_t i = 0; i < n; ++i) b.UnsafeAppend(get(i));
    ARROW_ASSIGN_OR_RAISE(auto buf, b.Finish());
    return arrow::MakeArray(arrow::ArrayData::Make(int_type(u64), n, {nullptr, buf}, 0));
}

template <typename Get>
static std::shared_ptr<arrow::Array> float_column(int64_t n, bool f32, Get get) {
    std::shared_ptr<arrow::Array> a;
    if (f32) {
        arrow::FloatBuilder b;
        (void)b.Reserve(n);
        for (int64_t i = 0; i < n; ++i) b.UnsafeAppend((float)get(i));
        (void)b.Finish(&a);
    } else {
        arrow::DoubleBuilder b;
        (void)b.Reserve(n);
        for (int64_t i = 0; i < n; ++i) b.UnsafeAppend(get(i));
        (void)b.Finish(&a);
    }
    return a;
}
static std::shared_ptr<arrow::DataType> float_type(bool f32) {
    return f32 ? arrow::float32() : arrow::float64();
}

// H5Dread that records the first failure in t_h5_read_error.
static herr_t h5_read(hid_t dset, hid_t memtype, hid_t ms, hid_t fs, void* buf) {
    herr_t st = H5Dread(dset, memtype, ms, fs, H5P_DEFAULT, buf);
    if (st < 0 && t_h5_read_error.empty()) t_h5_read_error = h5_read_failure(dset);
    return st;
}

// HDF5 filter callback (H5Z_func_t). h5py records the uncompressed chunk size
// as cd_values[2]; start from it and double the buffer while the chunk decodes
// larger, up to HDF5's 4 GiB chunk limit. Returns the decoded size, 0 on error
// (HDF5 then fails the read, which h5_read reports).
static size_t h5_lzf_filter(unsigned flags, size_t cd_nelmts,
                            const unsigned cd_values[], size_t nbytes,
                            size_t* buf_size, void** buf) {
    if (!(flags & H5Z_FLAG_REVERSE)) return 0;        // no encoder
    const size_t kMaxChunk = (size_t)0xFFFFFFFFu;
    size_t cap = (cd_nelmts >= 3 && cd_values[2] != 0) ? (size_t)cd_values[2]
                                                        : *buf_size;
    if (cap == 0) cap = nbytes * 2 + 64;
    for (;;) {
        void* out = H5allocate_memory(cap, false);
        if (!out) return 0;
        bool too_small = false;
        size_t n = h5lzf::decode(static_cast<const uint8_t*>(*buf), nbytes,
                                 static_cast<uint8_t*>(out), cap, &too_small);
        if (n > 0) {
            H5free_memory(*buf);
            *buf = out;
            *buf_size = cap;
            return n;
        }
        H5free_memory(out);
        if (!too_small || cap >= kMaxChunk) return 0;
        cap = (cap > kMaxChunk / 2) ? kMaxChunk : cap * 2;
    }
}

// Register the LZF decoder with libhdf5 once per process, unless a plugin for
// filter 32000 is already available (e.g. via HDF5_PLUGIN_PATH).
void register_hdf5_filters() {
    static const bool done = [] {
        static const H5Z_class2_t lzf = {
            H5Z_CLASS_T_VERS, (H5Z_filter_t)32000,
            /*encoder_present=*/0, /*decoder_present=*/1,
            "lzf", nullptr, nullptr, h5_lzf_filter,
        };
        if (H5Zfilter_avail(32000) <= 0) H5Zregister(&lzf);
        return true;
    }();
    (void)done;
}

// Human-readable description of an HDF5 datatype.
static std::string dtype_to_string(hid_t t) {
    H5T_class_t cls = H5Tget_class(t);
    size_t size = H5Tget_size(t);
    switch (cls) {
        case H5T_INTEGER: {
            H5T_sign_t s = H5Tget_sign(t);
            return (s == H5T_SGN_NONE ? "uint" : "int") +
                   std::to_string(size * 8);
        }
        case H5T_FLOAT:    return "float" + std::to_string(size * 8);
        case H5T_STRING:   return H5Tis_variable_str(t) ? "string"
                                                          : "string[" +
                              std::to_string(size) + "]";
        case H5T_COMPOUND: return "compound";
        case H5T_ENUM:     return "enum";
        case H5T_REFERENCE:return "ref";
        case H5T_OPAQUE:   return "opaque";
        case H5T_BITFIELD: return "bitfield";
        default:           return "?";
    }
}

// Format a dimension list like "10000 × 2" for the hierarchy table.
static std::string shape_to_string(const std::vector<hsize_t>& dims) {
    std::string s;
    for (size_t i = 0; i < dims.size(); ++i) {
        if (i) s += " \xc3\x97 ";   // ×
        s += std::to_string(dims[i]);
    }
    return s;
}

// Read all immediate children of a group. Order: as returned by HDF5.
static std::vector<std::string> list_children(hid_t group) {
    std::vector<std::string> names;
    H5G_info_t info;
    if (H5Gget_info(group, &info) < 0) return names;
    for (hsize_t i = 0; i < info.nlinks; ++i) {
        ssize_t len = H5Lget_name_by_idx(group, ".", H5_INDEX_NAME,
                                           H5_ITER_INC, i, nullptr, 0,
                                           H5P_DEFAULT);
        if (len <= 0) continue;
        std::string nm((size_t)len, '\0');
        H5Lget_name_by_idx(group, ".", H5_INDEX_NAME, H5_ITER_INC, i,
                            nm.data(), len + 1, H5P_DEFAULT);
        names.push_back(std::move(nm));
    }
    return names;
}

// ── Generic-HDF5 hierarchy walker ───────────────────────────────────────────
//
// One row per object reachable from the root via H5Lvisit_by_name. Skips
// soft-link cycles.

struct HierarchyState {
    std::vector<HierarchyRow> rows;
    int max_depth = 1024;     // safety
};

static herr_t hierarchy_cb(hid_t loc_id, const char* name,
                            const VV_H5L_INFO_T* /*linfo*/, void* data) {
    auto* st = static_cast<HierarchyState*>(data);
    if ((int)st->rows.size() > 1000000) return -1;  // 1 M nodes hard cap
    VV_H5O_INFO_T info;
    if (VV_H5Oget_info_by_name(loc_id, name, &info, H5O_INFO_BASIC | H5O_INFO_NUM_ATTRS,
                              H5P_DEFAULT) < 0) return 0;
    HierarchyRow row;
    row.path = std::string("/") + name;
    row.n_attrs = (int)info.num_attrs;
    if (info.type == H5O_TYPE_GROUP) {
        row.kind = "Group";
    } else if (info.type == H5O_TYPE_DATASET) {
        row.kind = "Dataset";
        hid_t d = H5Dopen2(loc_id, name, H5P_DEFAULT);
        if (d >= 0) {
            hid_t s = H5Dget_space(d);
            int   nd = H5Sget_simple_extent_ndims(s);
            std::vector<hsize_t> dims((size_t)nd);
            if (nd > 0) H5Sget_simple_extent_dims(s, dims.data(), nullptr);
            row.shape = shape_to_string(dims);
            for (hsize_t x : dims) row.dims.push_back((int64_t)x);
            hid_t t = H5Dget_type(d);
            row.dtype = dtype_to_string(t);
            H5Tclose(t);
            H5Sclose(s);
            H5Dclose(d);
        }
    } else {
        row.kind = "Other";
    }
    st->rows.push_back(std::move(row));
    return 0;
}

// The hierarchy tab: the root, then every node of the store.
static std::shared_ptr<arrow::Table> build_hierarchy_table(const Store& store) {
    std::vector<HierarchyRow> rows = store.hierarchy();
    arrow::StringBuilder b_path, b_kind, b_shape, b_dtype;
    arrow::Int32Builder  b_attrs;
    for (const auto& r : rows) {
        (void)b_path.Append(r.path);
        (void)b_kind.Append(r.kind);
        (void)b_shape.Append(r.shape);
        (void)b_dtype.Append(r.dtype);
        (void)b_attrs.Append(r.n_attrs);
    }
    std::shared_ptr<arrow::Array> a_path, a_kind, a_shape, a_dtype, a_attrs;
    (void)b_path.Finish(&a_path);
    (void)b_kind.Finish(&a_kind);
    (void)b_shape.Finish(&a_shape);
    (void)b_dtype.Finish(&a_dtype);
    (void)b_attrs.Finish(&a_attrs);
    auto schema = arrow::schema({
        arrow::field("path",    arrow::utf8()),
        arrow::field("kind",    arrow::utf8()),
        arrow::field("shape",   arrow::utf8()),
        arrow::field("dtype",   arrow::utf8()),
        arrow::field("n_attrs", arrow::int32()),
    });
    return arrow::Table::Make(schema, {a_path, a_kind, a_shape, a_dtype, a_attrs});
}

// ── Hdf5Store: the Store interface over libhdf5 ─────────────────────────────

class Hdf5Store : public Store {
    hid_t fid_;
    struct Dataset {
        std::string path;
        hid_t       id;
    };
    mutable std::list<Dataset> datasets_;
    // The raw chunk cache a dataset gets: one band of chunks across its whole
    // width (every chunk a block of rows touches), between 2 and 64 MiB. A
    // row block of a chunked matrix is read in several pieces (one per
    // viewer block, column run or export batch); when the chunks it touches
    // fit, each is decompressed once per pass instead of once per piece
    // (a gzip 50,000 x 3,000 float matrix in 1,024 x 1,024 chunks: 8 times).
    static void chunk_cache_for(hid_t id, size_t* bytes, size_t* slots) {
        *bytes = 2 << 20;
        *slots = 521;
        hid_t dcpl = H5Dget_create_plist(id);
        if (dcpl < 0) return;
        hsize_t chunk[H5S_MAX_RANK];
        const int rank = H5Pget_layout(dcpl) == H5D_CHUNKED ? H5Pget_chunk(dcpl, H5S_MAX_RANK, chunk) : -1;
        H5Pclose(dcpl);
        if (rank < 1) return;
        hid_t s = H5Dget_space(id), t = H5Dget_type(id);
        hsize_t dims[H5S_MAX_RANK];
        const int nd = s >= 0 ? H5Sget_simple_extent_dims(s, dims, nullptr) : -1;
        const size_t item = t >= 0 ? H5Tget_size(t) : 0;
        if (s >= 0) H5Sclose(s);
        if (t >= 0) H5Tclose(t);
        if (nd != rank || item == 0) return;
        // Chunks in one band: those sharing the first dimension's chunk index.
        double band = (double)item, nchunks = 1;
        for (int d = 0; d < rank; ++d) {
            band *= (double)chunk[d];
            if (d > 0 && chunk[d] > 0) {
                const double across = std::ceil((double)dims[d] / (double)chunk[d]);
                band *= across;
                nchunks *= across;
            }
        }
        constexpr double kMax = 64 << 20;
        *bytes = (size_t)std::clamp(band, (double)(2 << 20), kMax);
        // HDF5 suggests about 100 slots per cached chunk; a prime limits collisions.
        static constexpr size_t kPrimes[] = {521, 2053, 8209, 32771, 131101};
        for (size_t p : kPrimes) {
            *slots = p;
            if ((double)p >= 10 * std::min(nchunks, 13107.0)) break;
        }
    }
    // At most 16 open datasets, each with the raw chunk cache above, shared
    // by sibling sources.
    hid_t dataset(const std::string& path) const {
        for (auto it = datasets_.begin(); it != datasets_.end(); ++it) {
            if (it->path != path) continue;
            datasets_.splice(datasets_.begin(), datasets_, it);
            return datasets_.front().id;
        }
        hid_t probe = H5Dopen2(fid_, path.c_str(), H5P_DEFAULT);
        if (probe < 0) return probe;
        size_t cache_bytes, cache_slots;
        chunk_cache_for(probe, &cache_bytes, &cache_slots);
        H5Dclose(probe);
        hid_t dapl = H5Pcreate(H5P_DATASET_ACCESS);
        if (dapl < 0) return -1;
        if (H5Pset_chunk_cache(dapl, cache_slots, cache_bytes, 0.75) < 0) {
            H5Pclose(dapl);
            return -1;
        }
        hid_t id = H5Dopen2(fid_, path.c_str(), dapl);
        H5Pclose(dapl);
        if (id < 0) return id;
        datasets_.push_front({path, id});
        if (datasets_.size() > 16) {
            H5Dclose(datasets_.back().id);
            datasets_.pop_back();
        }
        return id;
    }

public:
    explicit Hdf5Store(hid_t fid) : fid_(fid) {}
    ~Hdf5Store() override {
        for (const auto& d : datasets_) H5Dclose(d.id);
        if (fid_ >= 0) H5Fclose(fid_);
    }
    Hdf5Store(const Hdf5Store&) = delete;
    Hdf5Store& operator=(const Hdf5Store&) = delete;
    hid_t fid() const { return fid_; }

    NodeKind kind(const std::string& path) const override {
        if (path == "/" || path.empty()) return NodeKind::Group;
        if (!link_exists(fid_, path.c_str())) return NodeKind::Missing;
        VV_H5O_INFO_T info;
        if (VV_H5Oget_info_by_name(fid_, path.c_str(), &info, H5O_INFO_BASIC, H5P_DEFAULT) < 0)
            return NodeKind::Missing;
        return info.type == H5O_TYPE_GROUP ? NodeKind::Group
             : info.type == H5O_TYPE_DATASET ? NodeKind::Array : NodeKind::Other;
    }
    std::vector<std::string> children(const std::string& group) const override {
        hid_t g = H5Gopen2(fid_, group.empty() ? "/" : group.c_str(), H5P_DEFAULT);
        if (g < 0) return {};
        auto v = list_children(g);
        H5Gclose(g);
        return v;
    }
    // Attributes live on groups and datasets alike: H5Oopen opens either.
    template <typename F>
    auto with_object(const std::string& path, F&& f, decltype(f(hid_t{})) dflt) const {
        hid_t o = H5Oopen(fid_, path.empty() ? "/" : path.c_str(), H5P_DEFAULT);
        if (o < 0) return dflt;
        auto r = f(o);
        H5Oclose(o);
        return r;
    }
    bool has_attr(const std::string& path, const char* name) const override {
        return with_object(path, [&](hid_t o) { return H5Aexists(o, name) > 0; }, false);
    }
    std::string attr_string(const std::string& path, const char* name) const override {
        return with_object(path, [&](hid_t o) { return read_string_attr(o, name); }, std::string());
    }
    std::vector<int64_t> attr_ints(const std::string& path, const char* name) const override {
        return with_object(path, [&](hid_t o) {
            std::vector<int64_t> out;
            if (H5Aexists(o, name) <= 0) return out;
            hid_t a = H5Aopen(o, name, H5P_DEFAULT);
            if (a < 0) return out;
            hid_t sp = H5Aget_space(a);
            hssize_t n = (sp >= 0) ? H5Sget_simple_extent_npoints(sp) : -1;
            if (sp >= 0) H5Sclose(sp);
            // A real shape has a handful of dims; reject empty / negative /
            // absurd counts rather than allocate on an attacker-controlled length.
            if (n >= 1 && n <= 1024) {
                out.assign((size_t)n, 0);
                if (H5Aread(a, H5T_NATIVE_INT64, out.data()) < 0) out.clear();
            }
            H5Aclose(a);
            return out;
        }, std::vector<int64_t>{});
    }
    // A scalar boolean attribute (anndata writes `ordered` as a numpy bool,
    // i.e. an int8 / enum); false when absent or unreadable.
    bool attr_bool(const std::string& path, const char* name) const override {
        return with_object(path, [&](hid_t o) {
            if (H5Aexists(o, name) <= 0) return false;
            hid_t a = H5Aopen(o, name, H5P_DEFAULT);
            if (a < 0) return false;
            int8_t v = 0;
            const bool ok = H5Aread(a, H5T_NATIVE_INT8, &v) >= 0;
            H5Aclose(a);
            return ok && v != 0;
        }, false);
    }
    std::optional<ArrayInfo> info(const std::string& path) const override {
        hid_t d = dataset(path);
        if (d < 0) return std::nullopt;
        ArrayInfo ai;
        hid_t s = H5Dget_space(d);
        const int nd = H5Sget_simple_extent_ndims(s);
        std::vector<hsize_t> dims(nd > 0 ? (size_t)nd : 0);
        if (nd > 0) H5Sget_simple_extent_dims(s, dims.data(), nullptr);
        for (hsize_t x : dims) ai.shape.push_back((int64_t)x);
        H5Sclose(s);
        hid_t t = H5Dget_type(d);
        switch (H5Tget_class(t)) {
            case H5T_INTEGER: ai.cls = VClass::Int; break;
            case H5T_FLOAT:   ai.cls = VClass::Float; break;
            case H5T_STRING:  ai.cls = VClass::String; break;
            case H5T_ENUM:    ai.cls = VClass::Enum; break;
            default:          ai.cls = VClass::Other; break;
        }
        ai.dtype = dtype_to_string(t);
        ai.itemsize = H5Tget_size(t);
        H5Tclose(t);
        return ai;
    }
    arrow::Result<std::shared_ptr<arrow::Array>> read_column(const std::string& path, int64_t off,
                                                             int64_t len) const override;
    arrow::Status read_i64(const std::string& path, int64_t off, int64_t len, int64_t* out) const override {
        return read_slab(path, off, len, 0, 0, H5T_NATIVE_INT64, out, false);
    }
    arrow::Status read_f64(const std::string& path, int64_t off, int64_t len, double* out) const override {
        return read_slab(path, off, len, 0, 0, H5T_NATIVE_DOUBLE, out, false);
    }
    arrow::Status read_block_i64(const std::string& path, int64_t r0, int64_t nr, int64_t c0, int64_t nc,
                                 int64_t* out) const override {
        return read_slab(path, r0, nr, c0, nc, H5T_NATIVE_INT64, out, true);
    }
    arrow::Status read_block_f64(const std::string& path, int64_t r0, int64_t nr, int64_t c0, int64_t nc,
                                 double* out) const override {
        return read_slab(path, r0, nr, c0, nc, H5T_NATIVE_DOUBLE, out, true);
    }
    std::optional<StorageInfo> storage(const std::string& path) const override;
    std::vector<HierarchyRow> hierarchy() const override {
        HierarchyState st;
        HierarchyRow root{"/", "Group", "", "", 0, {}};
        VV_H5O_INFO_T rinfo;
        if (VV_H5Oget_info(fid_, &rinfo, H5O_INFO_BASIC | H5O_INFO_NUM_ATTRS) >= 0)
            root.n_attrs = (int)rinfo.num_attrs;
        st.rows.push_back(std::move(root));
        VV_H5Lvisit(fid_, H5_INDEX_NAME, H5_ITER_NATIVE, hierarchy_cb, &st);
        return std::move(st.rows);
    }
    int64_t total_bytes() const override {
        hsize_t fsz = 0;
        return H5Fget_filesize(fid_, &fsz) >= 0 ? (int64_t)fsz : -1;
    }
    std::string format_name() const override { return "HDF5"; }
    std::string read_why(const std::string& path) const override {
        hid_t d = dataset(path);
        if (d < 0) return "cannot open";
        std::string w = h5_read_why(d);
        return w;
    }

private:
    // A hyperslab read: 1-D [a, a + na) or 2-D [a, a + na) × [b, b + nb).
    arrow::Status read_slab(const std::string& path, int64_t a, int64_t na, int64_t b, int64_t nb,
                            hid_t memtype, void* out, bool two_d) const {
        if (na <= 0 || (two_d && nb <= 0)) return arrow::Status::OK();
        hid_t d = dataset(path);
        if (d < 0) return arrow::Status::IOError("cannot open dataset ", path);
        if (memtype == H5T_NATIVE_INT64 && is_uint64_dataset(d)) memtype = H5T_NATIVE_UINT64;
        hid_t fs = H5Dget_space(d);
        hsize_t start[2] = {(hsize_t)a, (hsize_t)b}, count[2] = {(hsize_t)na, (hsize_t)nb};
        H5Sselect_hyperslab(fs, H5S_SELECT_SET, start, nullptr, count, nullptr);
        hid_t ms = H5Screate_simple(two_d ? 2 : 1, count, nullptr);
        const herr_t st = H5Dread(d, memtype, ms, fs, H5P_DEFAULT, out);
        std::string err = st < 0 ? h5_read_failure(d) : std::string();
        H5Sclose(ms);
        H5Sclose(fs);
        return st < 0 ? arrow::Status::IOError(err) : arrow::Status::OK();
    }
};

// Render a small dataset's value(s) as a display string for the uns tab:
// scalars and short 1-D arrays show their actual values (joined with ", "),
// anything larger / multi-dimensional shows a "<dtype>  <shape>" descriptor.
// Mirrors read_1d_dataset_table's type handling but also accepts 0-D (scalar)
// datasets — which uns is full of (a title string, an int n_pcs, a float
// threshold) and read_1d_dataset_table rejects.
static std::string h5_value_to_string(const Store& store, const std::string& path,
                                      int max_elems = 10) {
    auto ai = store.info(path);
    if (!ai) return "?";
    const int nd = (int)ai->shape.size();
    int64_t np = 1;
    for (int64_t x : ai->shape) np = (x < 0 || np > INT64_MAX / std::max<int64_t>(x, 1)) ? -1 : np * x;
    auto descriptor = [&]() {
        std::string d = ai->dtype;
        if (nd > 0) {
            std::vector<hsize_t> dims;
            for (int64_t x : ai->shape) dims.push_back((hsize_t)x);
            d += "  " + shape_to_string(dims);
        }
        return d;
    };
    if (np < 0 || np > max_elems || nd > 1) return descriptor();
    const VClass cls = ai->cls;
    if (cls != VClass::Int && cls != VClass::Float && cls != VClass::String) return descriptor();
    // uns is informational: an entry that cannot be decoded shows why in its
    // value cell instead of failing the whole tab.
    std::string out;
    if (np > 0) {
        auto col = store.read_column(path, 0, np);
        if (!col.ok()) return descriptor() + "  (unreadable: " + store.read_why(path) + ")";
        const auto& a = **col;
        for (int64_t i = 0; i < a.length(); ++i) {
            if (i) out += ", ";
            if (cls == VClass::Float && a.type_id() == arrow::Type::DOUBLE) {
                char tmp[32];
                std::snprintf(tmp, sizeof tmp, "%.6g", static_cast<const arrow::DoubleArray&>(a).Value(i));
                out += tmp;
            } else if (!a.IsNull(i)) {
                out += cell_to_string(a, i);
            }
        }
    }
    if (out.empty() && np == 0) out = "(empty)";
    return out;
}

// Walk an AnnData /uns group recursively, collecting (dotted-key, value) rows:
// scalars / short arrays show their values, plain nested dicts recurse, and an
// encoded sub-object (dataframe / categorical / sparse …) shows its
// encoding-type rather than being expanded. Bounded by depth + a row cap.
static void walk_uns(const Store& store, const std::string& group, const std::string& prefix,
                     std::vector<std::pair<std::string, std::string>>* rows,
                     int depth) {
    if (depth > 16 || rows->size() >= 10000) return;
    for (const auto& name : store.children(group)) {
        std::string key = prefix.empty() ? name : prefix + "." + name;
        const std::string child = group + "/" + name;
        const NodeKind k = store.kind(child);
        if (k == NodeKind::Group) {
            std::string enc = store.attr_string(child, "encoding-type");
            if (enc.empty() || enc == "dict")
                walk_uns(store, child, key, rows, depth + 1);    // recurse into plain dicts
            else
                rows->push_back({key, enc});                     // dataframe / categorical / …
        } else if (k == NodeKind::Array) {
            std::string v = h5_value_to_string(store, child);
            for (char& c : v) if (c == '\n' || c == '\t' || c == '\r') c = ' ';
            rows->push_back({key, v});
        }
    }
}

static std::shared_ptr<arrow::Table> build_uns_table(const Store& store, const std::string& uns) {
    std::vector<std::pair<std::string, std::string>> rows;
    walk_uns(store, uns, "", &rows, 0);
    arrow::StringBuilder kb, vb;
    for (auto& kv : rows) { (void)kb.Append(kv.first); (void)vb.Append(kv.second); }
    std::shared_ptr<arrow::Array> ka, va;
    (void)kb.Finish(&ka); (void)vb.Finish(&va);
    auto sch = arrow::schema({arrow::field("key",   arrow::utf8()),
                              arrow::field("value", arrow::utf8())});
    return arrow::Table::Make(sch, {ka, va});
}

// ── Forward declarations ────────────────────────────────────────────────────
struct OpenSpec;
class Hdf5Source;
// Preview row caps. AnnData components can be enormous (a Tahoe-100M plate has
// ~4.7M-row obs and a 4.7M×62k X); reading one in full stalls for minutes on a
// slow mount and burns GBs of RAM. Cap every component to a head preview (the
// CSR X path already did); the real row count is still reported in the footer.
static constexpr int64_t kDense2DColCap   = 200;    // dense 2-D matrix cols
// A categorical column whose dictionary exceeds this is shown as integer codes
// rather than decoded to strings: a per-cell-unique categorical (e.g. a barcode
// column with millions of categories) would otherwise force reading the whole
// dictionary — minutes over a slow mount — just to render a preview. The default
// (1,000,000) comfortably covers real high-cardinality categoricals.
inline int64_t category_dict_cap() {
    static const int64_t cap = [] {
        if (const char* e = std::getenv("VV_CATEGORY_DICT_CAP")) {
            long long v = std::atoll(e);
            if (v > 0) return (int64_t)v;
        }
        return (int64_t)1000000;
    }();
    return cap;
}
// `row_cap` < 0 means "all rows"; otherwise only the first row_cap rows are
// read (HDF5 hyperslab). The full pre-cap length is reported via full_rows.
static arrow::Result<std::shared_ptr<arrow::Table>>
read_anndata_dataframe(const Store& store, const std::string& group, int64_t row_cap = -1,
                       int64_t* full_rows = nullptr);
static arrow::Result<std::shared_ptr<arrow::Table>>
read_1d_dataset_table(const Store& store, const std::string& path, int64_t row_cap = -1,
                      int64_t* full_rows = nullptr);
static int64_t h5_len_1d(const Store& store, const std::string& path);
static void read_shape2(const Store& store, const std::string& path, int64_t out[2]);
struct OpenSpec;
static std::string build_tenx_table(const Store& store, const OpenSpec& spec,
                                    int64_t row_cap,
                                    std::shared_ptr<arrow::Table>* out,
                                    std::string* footer);
static std::string build_loom_table(const Store& store, const OpenSpec& spec,
                                    int64_t row_cap,
                                    std::shared_ptr<arrow::Table>* out,
                                    std::string* footer);
// Which AnnData axes a dense 2-D tab is indexed by. X and layers/* are
// (n_obs x n_var), but obsm/* is (n_obs x d) and varm/* is (n_var x d), where
// d is an embedding dimension — not a gene. Labelling all three the same way
// put gene names on UMAP coordinates.
enum class AnnMatrixAxes { ObsByVar, ObsByDim, VarByDim,
                           ObsByRawVar };   // raw/X: genes from raw/var


// Tab specification: identifies which named object inside the HDF5 file
// this tab should view, and how to render it.
struct OpenSpec {
    enum class Kind { Hierarchy, DataFrame, Matrix2D, Sparse, Dataset1D,
                      TenxMatrix, TenxFeatures, TenxBarcodes, LoomMatrix, LoomAttrs,
                      Dataset2D, Summary, Uns,
                      EdgeList };   // obsp / varp graph: streamed (i, j, weight)
    Kind        kind;
    std::string h5_path;     // group / dataset path inside the file
    std::string display;     // tab label
    std::string footer_hint; // additional footer text
    // Matrix2D only: how to label the axes, and the obsm/varm key whose name
    // the dimension columns are derived from ("X_umap" -> X_umap1, X_umap2).
    AnnMatrixAxes axes = AnnMatrixAxes::ObsByVar;
    std::string   key;       // EdgeList: the labelled axis, "obs" or "var"
    bool          long_form = false;  // --matrix long: shown as entry rows
    // Summary only: how the matrices are stored (file size, each matrix's
    // encoding, chunks, filters, sizes), as summary lines, deferred ones
    // included. Shown by Details ▸ File / --info, not the summary tab.
    std::string   storage;
};

// A summary line starting with kSummaryDefer is a placeholder,
// "<kSummaryDefer>profile|storage\t<path>\t<label>", for rows read from the
// matrices only when the summary tab is built (profile) or the file's
// details are asked for (storage); expand_summary_rows replaces each with the
// rows it stands for.
static constexpr const char* kSummaryDefer = "\x01";
static std::string expand_summary_rows(const Store& store, const std::string& text);
static std::string summary_about(const std::string& key, const std::string& format);

// A summary tab's columns: the file's own name for a part, what it holds
// (counts, shapes, layout) and, in plain words, what that part is.
static std::shared_ptr<arrow::Schema> summary_schema() {
    static const auto sch = arrow::schema({arrow::field("key", arrow::utf8()),
                                           arrow::field("value", arrow::utf8()),
                                           arrow::field("about", arrow::utf8())});
    return sch;
}

// The AnnData a dataset belongs to: "/mod/<name>" for a modality of a MuData
// (.h5mu) file, "" for a plain AnnData. Its obs / var label the dataset.
static std::string anndata_root(const std::string& h5_path) {
    if (h5_path.rfind("/mod/", 0) != 0) return "";
    const size_t e = h5_path.find('/', 5);
    return e == std::string::npos ? h5_path : h5_path.substr(0, e);
}

// An obsp / varp graph tab streams its edges from the sparse matrix rather than
// materialising a table, so it is a separate source class (H5EdgeListSource,
// defined below); Hdf5Source creates it for Kind::EdgeList siblings.
static std::unique_ptr<TabularSource> make_edge_list_source(const std::string& path,
                                                            StorePtr file,
                                                            const OpenSpec& spec);

// Read the AnnData layout and produce one OpenSpec per visible tab.
static std::vector<OpenSpec> scan_anndata(const Store& store, const std::string& root = "");
// Same but for a generic store (one spec per 1D/2D dataset).
static std::vector<OpenSpec> scan_generic(const Store& store);

// ── Hdf5Source: one tab's view of the file ──────────────────────────────────

struct OpenSpec;
static std::unique_ptr<TabularSource> make_h5_matrix_stream(const StorePtr& file,
                                                           const std::string& path,
                                                           const OpenSpec& spec);
static std::unique_ptr<TabularSource> make_h5_long_matrix(const StorePtr& file,
                                                         const std::string& path,
                                                         const OpenSpec& spec);
static bool                           has_viewport_reader(const OpenSpec& spec) {
    using K = OpenSpec::Kind;
    return spec.kind == K::DataFrame || spec.kind == K::Dataset1D || spec.kind == K::Matrix2D ||
           spec.kind == K::Dataset2D || spec.kind == K::Sparse;
}
static arrow::Result<std::unique_ptr<TabularSource>> make_h5_viewport(const StorePtr&    file,
                                                                      const std::string& path,
                                                                      const OpenSpec&    spec);
class Hdf5Source : public WorkbookSource {
    StorePtr    file_;
    std::string h5_path_;
    OpenSpec    spec_;
    // Every sibling tab's OpenSpec, shared across the original + sibling
    // instances. The original holds the full list; siblings keep it
    // alive for symmetry / future drill-down.
    std::shared_ptr<std::vector<OpenSpec>> all_specs_;
    // Sibling specs *other* than this one — emitted via
    // open_sibling_sheets().
    std::vector<OpenSpec> siblings_;
    // Lazy materialization: a sibling tab's table is built only on first
    // access (ensure_built). The eager constructor sets built_ = true so its
    // overrides are no-ops; the lazy constructor leaves it false.
    mutable bool built_ = true;
    // Set when the lazy build fails: the tab then shows a one-cell error table,
    // and read_status() reports the failure so a scripted export exits non-zero.
    mutable arrow::Status build_status_;
    // Appended to the footer a lazy build produces ("  |  +N more tab(s)" on
    // a lazily built first tab).
    std::string footer_suffix_;
    // Row cap for DataFrame (obs/var) tabs: the preview cap for the TUI/table
    // view, or -1 (all) / an explicit -n for a delimited dump — set from cfg in
    // open_source and inherited by sibling tabs. Matrix / sparse X ignore it.
    int64_t df_row_cap_ = kDataFrameRowCap;
    // The shown / full shape when this tab is a capped preview (preview_limit).
    mutable PreviewLimit limit_;
    mutable std::unique_ptr<TabularSource> viewport_;

    Hdf5Source(std::shared_ptr<arrow::Table> tbl,
                std::string path,
                std::string footer,
                StorePtr file,
                OpenSpec spec,
                std::shared_ptr<std::vector<OpenSpec>> all_specs,
                std::vector<OpenSpec> siblings,
                int64_t df_row_cap = kDataFrameRowCap)
        : WorkbookSource(std::move(tbl), std::move(path), std::move(footer)),
          file_(std::move(file)),
          h5_path_(spec.h5_path),
          spec_(std::move(spec)),
          all_specs_(std::move(all_specs)),
          siblings_(std::move(siblings)),
          df_row_cap_(df_row_cap) {}

    // Lazy constructor: no table yet. ensure_built() reads it from `spec` on
    // first access, so opening a multi-component file (e.g. AnnData) doesn't
    // materialise every component up-front — only the tab(s) actually viewed.
    Hdf5Source(std::string path,
                StorePtr file,
                OpenSpec spec,
                std::shared_ptr<std::vector<OpenSpec>> all_specs,
                int64_t df_row_cap = kDataFrameRowCap)
        : WorkbookSource(nullptr, std::move(path), std::string{}),
          file_(std::move(file)),
          h5_path_(spec.h5_path),
          spec_(std::move(spec)),
          all_specs_(std::move(all_specs)),
          built_(false),
          df_row_cap_(df_row_cap) {}

    // Build this tab's table from its spec on first access (lazy ctor only).
    void ensure_built() const {
        if (built_) return;
        built_ = true;
        auto* self = const_cast<Hdf5Source*>(this);
        std::shared_ptr<arrow::Table> tbl;
        std::string footer;
        std::string                   err;
        if (has_viewport_reader(spec_)) {
            auto v = make_h5_viewport(file_, path(), spec_);
            if (v.ok()) {
                viewport_ = std::move(*v);
                return;
            }
            err = v.status().ToString();
        } else if (spec_.kind == OpenSpec::Kind::TenxMatrix || spec_.kind == OpenSpec::Kind::LoomMatrix) {
            // Every row and column, a block of rows and the requested
            // columns at a time.
            if (auto m = make_h5_matrix_stream(file_, path(), spec_)) {
                viewport_ = std::move(m);
                return;
            }
            err = "Cannot read matrix " + spec_.h5_path + " (not numeric)";
        } else {
            err = build_table(*file_, spec_, &tbl, &footer, df_row_cap_, &self->limit_);
        }
        if (!err.empty() || !tbl) {
            // Surface the failure as a one-cell table instead of crashing a
            // null-table access (matches the eager path's graceful skip).
            std::string msg = err.empty()
                ? ("'" + spec_.h5_path + "': decoded to empty table") : err;
            arrow::StringBuilder b; (void)b.Append(msg);
            std::shared_ptr<arrow::Array> a; (void)b.Finish(&a);
            tbl = arrow::Table::Make(
                arrow::schema({arrow::field("error", arrow::utf8())}), {a});
            footer = "Format: " + file_->format_name() + " " + spec_.display + "  |  error: " + msg;
            self->build_status_ = arrow::Status::IOError(msg);
        }
        self->replace_table(std::move(tbl), std::move(footer + footer_suffix_));
    }

    // Resolve an OpenSpec to a populated arrow::Table. A dataset read that
    // fails anywhere during the build — including a column a reader would
    // otherwise skip, or the obs/var row labels — fails the whole tab with
    // that read's message rather than returning a partial or zeroed table.
    static std::string build_table(const Store& file_id,
                                    const OpenSpec& spec,
                                    std::shared_ptr<arrow::Table>* out,
                                    std::string* footer,
                                    int64_t df_row_cap = kDataFrameRowCap,
                                    PreviewLimit* limit = nullptr) {
        t_h5_read_error.clear();
        t_h5_preview = PreviewLimit{};
        std::string err = build_table_impl(file_id, spec, out, footer, df_row_cap);
        if (limit) *limit = t_h5_preview;
        std::string read_err;
        read_err.swap(t_h5_read_error);
        if (!read_err.empty()) {
            out->reset();
            return read_err;
        }
        return err;
    }

    static std::string build_table_impl(const Store& file_id,
                                         const OpenSpec& spec,
                                         std::shared_ptr<arrow::Table>* out,
                                         std::string* footer,
                                         int64_t df_row_cap) {
        switch (spec.kind) {
            case OpenSpec::Kind::Hierarchy: {
                *out = build_hierarchy_table(file_id);
                *footer = "Format: " + file_id.format_name() + " (hierarchy)";
                if (!spec.footer_hint.empty())
                    *footer += "  |  " + spec.footer_hint;
                return "";
            }
            case OpenSpec::Kind::Summary: {
                // The summary table is built directly by scan_anndata
                // and stuffed into spec.footer_hint as JSON-ish text;
                // we just turn it back into rows here.
                arrow::StringBuilder kb, vb, ab;
                std::stringstream ss(expand_summary_rows(file_id, spec.footer_hint));
                std::string line, format;
                while (std::getline(ss, line)) {
                    auto eq = line.find('\t');
                    if (eq == std::string::npos) continue;
                    const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
                    if (key == "format" && format.empty()) format = value;
                    (void)kb.Append(key);
                    (void)vb.Append(value);
                    (void)ab.Append(summary_about(key, format));
                }
                std::shared_ptr<arrow::Array> ka, va, aa;
                (void)kb.Finish(&ka); (void)vb.Finish(&va); (void)ab.Finish(&aa);
                *out = arrow::Table::Make(summary_schema(), {ka, va, aa});
                *footer = spec.footer_hint.rfind("format\tMuData\n", 0) == 0
                              ? "Format: MuData (summary)" : "Format: AnnData (summary)";
                return "";
            }
            case OpenSpec::Kind::Uns: {
                if (file_id.kind(spec.h5_path) != NodeKind::Group)
                    return "Cannot open group " + spec.h5_path;
                *out = build_uns_table(file_id, spec.h5_path);
                *footer = "Format: AnnData (uns)  |  " +
                          std::to_string(*out ? (*out)->num_rows() : 0) +
                          " entries";
                return "";
            }
            // Frames, 1-D datasets, dense and sparse matrices are read by
            // H5ViewportSource (has_viewport_reader); no table is built here.
            case OpenSpec::Kind::DataFrame:
            case OpenSpec::Kind::Dataset1D:
            case OpenSpec::Kind::Matrix2D:
            case OpenSpec::Kind::Dataset2D:
            case OpenSpec::Kind::Sparse:
                return "read by the viewport source";
            case OpenSpec::Kind::TenxMatrix:
            case OpenSpec::Kind::TenxFeatures:
            case OpenSpec::Kind::TenxBarcodes:
                return build_tenx_table(file_id, spec, df_row_cap, out, footer);
            case OpenSpec::Kind::LoomMatrix:
            case OpenSpec::Kind::LoomAttrs:
                return build_loom_table(file_id, spec, df_row_cap, out, footer);
            case OpenSpec::Kind::EdgeList:   // streamed by H5EdgeListSource
                return "graph '" + spec.h5_path + "' is read as an edge list";
        }
        return "Unknown OpenSpec kind";
    }

    static std::string build_one(const std::string& path,
                                  StorePtr file,
                                  OpenSpec spec,
                                  std::shared_ptr<std::vector<OpenSpec>> all,
                                  std::vector<OpenSpec> siblings,
                                  std::unique_ptr<Hdf5Source>* out,
                                  int64_t df_row_cap = kDataFrameRowCap) {
        // A summary tab is built when it is first read, like a sibling tab:
        // its profile rows read the matrices (expand_summary_rows),
        // which --list-tabs, --tab X or a export of obs never shows.
        if (spec.kind == OpenSpec::Kind::Summary || has_viewport_reader(spec) ||
            spec.kind == OpenSpec::Kind::TenxMatrix || spec.kind == OpenSpec::Kind::LoomMatrix) {
            std::unique_ptr<Hdf5Source> src(new Hdf5Source(path, std::move(file), std::move(spec),
                                                           std::move(all), df_row_cap));
            if (!siblings.empty())
                src->footer_suffix_ = "  |  +" + std::to_string(siblings.size()) + " more tab(s)";
            src->siblings_ = std::move(siblings);
            *out = std::move(src);
            return "";
        }
        std::shared_ptr<arrow::Table> tbl;
        std::string footer;
        PreviewLimit limit;
        std::string err = build_table(*file, spec, &tbl, &footer, df_row_cap, &limit);
        if (!err.empty()) return err;
        if (!tbl)
            return "'" + spec.h5_path + "': decoded to empty table";
        if (!siblings.empty()) {
            footer += "  |  +" + std::to_string(siblings.size()) +
                       " more tab(s)";
        }
        out->reset(new Hdf5Source(std::move(tbl), path, std::move(footer),
                                    std::move(file), std::move(spec),
                                    std::move(all), std::move(siblings),
                                    df_row_cap));
        (*out)->limit_ = limit;
        return "";
    }

public:
    // `matrix_long`: --matrix long — matrix tabs open as entry rows.
    static std::string open_first(const std::string& path,
                                    std::unique_ptr<Hdf5Source>* out,
                                    int64_t df_row_cap = kDataFrameRowCap,
                                    bool matrix_long = false);
    // The tabs of an opened store (any backend).
    static std::string open_store(StorePtr store, const std::string& path,
                                  std::unique_ptr<Hdf5Source>* out,
                                  int64_t df_row_cap, bool matrix_long);

    // tab_label() reads only the spec — no build, so the tab strip and the
    // --tab selector can list/match components without materialising them.
    std::string tab_label() const override { return spec_.display; }
    // Details ▸ File / --info: the file's storage rows (AnnData / MuData:
    // file size, each matrix's encoding, chunks, filters, sizes), read from
    // the matrices' chunk indexes when asked.
    void add_details(FileDetails& d) const override {
        if (!all_specs_) return;
        for (const OpenSpec& sp : *all_specs_) {
            if (sp.kind != OpenSpec::Kind::Summary || sp.storage.empty()) continue;
            // A file's size is in the File section already; a Zarr
            // directory's total is not.
            bool sized = false;
            if (const DetailItem* f = find_detail(d, "File"))
                for (const DetailItem& r : f->children) sized |= r.key == "Size";
            DetailItem sec{"Storage", "", {}};
            std::stringstream ss(expand_summary_rows(*file_, sp.storage));
            for (std::string line; std::getline(ss, line);) {
                const size_t tab = line.find('\t');
                if (tab == std::string::npos || (sized && line.compare(0, tab, "file size") == 0)) continue;
                sec.children.push_back({line.substr(0, tab), line.substr(tab + 1), {}});
            }
            if (!sec.children.empty()) d.push_back(std::move(sec));
            return;
        }
    }

    arrow::Status read_status() const override {
        ensure_built();
        return viewport_ ? viewport_->read_status() : build_status_;
    }

    // Data accessors force the lazy build first; for an eagerly-built source
    // (built_ == true) ensure_built() is a no-op.
    std::shared_ptr<arrow::Schema> schema() const override {
        // A summary is always key / value / about text: answered without building it,
        // since open_source looks at every source's schema (VCF samples).
        if (!built_ && spec_.kind == OpenSpec::Kind::Summary) {
            return summary_schema();
        }
        ensure_built();
        return viewport_ ? viewport_->schema() : MemoryTableSource::schema();
    }
    int64_t total_rows() const override {
        ensure_built();
        return viewport_ ? viewport_->total_rows() : MemoryTableSource::total_rows();
    }
    int num_chunks() const override {
        ensure_built();
        return viewport_ ? viewport_->num_chunks() : MemoryTableSource::num_chunks();
    }
    ChunkMeta chunk_meta(int i) const override {
        ensure_built();
        return viewport_ ? viewport_->chunk_meta(i) : MemoryTableSource::chunk_meta(i);
    }
    arrow::Status read_chunk(int i, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        ensure_built();
        return viewport_ ? viewport_->read_chunk(i, cols, out)
                         : MemoryTableSource::read_chunk(i, cols, out);
    }
    arrow::Status read_first(int64_t rows, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        ensure_built();
        return viewport_ ? viewport_->read_first(rows, cols, out)
                         : MemoryTableSource::read_first(rows, cols, out);
    }
    bool random_access() const override {
        ensure_built();
        return viewport_ ? viewport_->random_access() : MemoryTableSource::random_access();
    }
    std::string footer() const override {
        ensure_built();
        return viewport_ ? viewport_->footer() + footer_suffix_ : MemoryTableSource::footer();
    }
    std::vector<std::string> hidden_for_display() const override {
        ensure_built(); return MemoryTableSource::hidden_for_display();
    }
    // The summary's key / value rows are short and read whole.
    bool show_cells_in_full() const override { return spec_.kind == OpenSpec::Kind::Summary; }
    // The tabs --matrix long turns into entry rows (open_store).
    bool is_matrix_tab() const override {
        using K = OpenSpec::Kind;
        return spec_.kind == K::Matrix2D || spec_.kind == K::Dataset2D || spec_.kind == K::Sparse ||
               spec_.kind == K::TenxMatrix || spec_.kind == K::LoomMatrix;
    }
    PreviewLimit preview_limit() const override {
        ensure_built();
        return viewport_ ? viewport_->preview_limit() : limit_;
    }
    // A capped dense matrix or CSR preview streams in full for an export.
    std::unique_ptr<TabularSource> full_matrix() const override {
        ensure_built();
        if (!preview_limit().capped()) return nullptr;
        return make_h5_matrix_stream(file_, path(), spec_);
    }

    std::vector<std::unique_ptr<TabularSource>>
    open_sibling_sheets() const override {
        std::vector<std::unique_ptr<TabularSource>> result;
        // Construct each sibling lazily: its table is read only when the tab is
        // first viewed (ensure_built), so opening a 14-component AnnData file
        // over a slow mount doesn't read every component up-front.
        for (const auto& sp : siblings_) {
            if (sp.kind == OpenSpec::Kind::EdgeList) {
                result.push_back(make_edge_list_source(path(), file_, sp));
                continue;
            }
            if (sp.long_form)
                if (auto lm = make_h5_long_matrix(file_, path(), sp)) {
                    result.push_back(std::move(lm));
                    continue;
                }
            result.push_back(std::unique_ptr<TabularSource>(
                new Hdf5Source(path(), file_, sp, all_specs_, df_row_cap_)));
        }
        return result;
    }
};

std::recursive_mutex& hdf5_mutex() {
    static std::recursive_mutex m;
    return m;
}

namespace {
// Forwards every TabularSource call to the wrapped HDF5-backed source with
// hdf5_mutex() held; sources it hands out (siblings, the full matrix) are
// wrapped too. Destroying it closes the inner source's handles under the lock.
class H5LockedSource final : public TabularSource {
    std::unique_ptr<TabularSource> in_;
    const bool workbook_;
    using Lock = std::lock_guard<std::recursive_mutex>;

public:
    explicit H5LockedSource(std::unique_ptr<TabularSource> in)
        : in_(std::move(in)),
          workbook_(dynamic_cast<const WorkbookSource*>(in_.get()) != nullptr) {}
    ~H5LockedSource() override { Lock l(hdf5_mutex()); in_.reset(); }
    bool workbook() const { return workbook_; }

    std::shared_ptr<arrow::Schema> schema() const override { Lock l(hdf5_mutex()); return in_->schema(); }
    int64_t total_rows() const override { Lock l(hdf5_mutex()); return in_->total_rows(); }
    int num_chunks() const override { Lock l(hdf5_mutex()); return in_->num_chunks(); }
    ChunkMeta chunk_meta(int i) const override { Lock l(hdf5_mutex()); return in_->chunk_meta(i); }
    arrow::Status read_chunk(int i, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        Lock l(hdf5_mutex()); return in_->read_chunk(i, cols, out);
    }
    arrow::Status read_first(int64_t rows, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        Lock l(hdf5_mutex()); return in_->read_first(rows, cols, out);
    }
    void ensure(int i) override { Lock l(hdf5_mutex()); in_->ensure(i); }
    void set_retain_all(bool r) override { Lock l(hdf5_mutex()); in_->set_retain_all(r); }
    bool random_access() const override { Lock l(hdf5_mutex()); return in_->random_access(); }
    bool evicted_any() const override { Lock l(hdf5_mutex()); return in_->evicted_any(); }
    int64_t chunk_bytes(int i) const override { Lock l(hdf5_mutex()); return in_->chunk_bytes(i); }
    bool region_applied() const override { Lock l(hdf5_mutex()); return in_->region_applied(); }
    arrow::Status read_status() const override { Lock l(hdf5_mutex()); return in_->read_status(); }
    bool is_text() const override { Lock l(hdf5_mutex()); return in_->is_text(); }
    bool change_slice(int delta, bool absolute, int64_t target) override {
        Lock l(hdf5_mutex()); return in_->change_slice(delta, absolute, target);
    }
    bool has_slices() const override { Lock l(hdf5_mutex()); return in_->has_slices(); }
    bool is_matrix_tab() const override { Lock l(hdf5_mutex()); return in_->is_matrix_tab(); }
    const std::string& path() const override { Lock l(hdf5_mutex()); return in_->path(); }
    std::string tab_label() const override { Lock l(hdf5_mutex()); return in_->tab_label(); }
    std::string footer() const override { Lock l(hdf5_mutex()); return in_->footer(); }
    std::string created_by() const override { Lock l(hdf5_mutex()); return in_->created_by(); }
    void add_details(FileDetails& d) const override { Lock l(hdf5_mutex()); in_->add_details(d); }
    std::vector<std::string> preamble_above() const override { Lock l(hdf5_mutex()); return in_->preamble_above(); }
    std::string top_banner() const override { Lock l(hdf5_mutex()); return in_->top_banner(); }
    std::vector<std::string> preamble_below() const override { Lock l(hdf5_mutex()); return in_->preamble_below(); }
    std::vector<std::string> source_header() const override { Lock l(hdf5_mutex()); return in_->source_header(); }
    std::string format_cell(int col, std::string val) const override {
        Lock l(hdf5_mutex()); return in_->format_cell(col, std::move(val));
    }
    int min_col_width(int col) const override { Lock l(hdf5_mutex()); return in_->min_col_width(col); }
    bool show_cells_in_full() const override { Lock l(hdf5_mutex()); return in_->show_cells_in_full(); }
    std::vector<std::string> hidden_for_display() const override { Lock l(hdf5_mutex()); return in_->hidden_for_display(); }
    PreviewLimit preview_limit() const override { Lock l(hdf5_mutex()); return in_->preview_limit(); }
    std::unique_ptr<TabularSource> full_matrix() const override {
        Lock l(hdf5_mutex());
        auto m = in_->full_matrix();
        return m ? lock_hdf5_source(std::move(m)) : nullptr;
    }
    std::vector<std::unique_ptr<TabularSource>> expand_tabs() const override {
        Lock l(hdf5_mutex());
        auto tabs = in_->expand_tabs();
        for (auto& t : tabs) t = lock_hdf5_source(std::move(t));
        return tabs;
    }
};
}  // namespace

std::unique_ptr<TabularSource> lock_hdf5_source(std::unique_ptr<TabularSource> src) {
    if (!src || dynamic_cast<const H5LockedSource*>(src.get())) return src;
    return std::make_unique<H5LockedSource>(std::move(src));
}

std::string open_hdf5_source(const std::string& path, std::unique_ptr<TabularSource>* out,
                             int64_t df_row_cap, bool matrix_long) {
    std::lock_guard<std::recursive_mutex> l(hdf5_mutex());
    std::unique_ptr<Hdf5Source> s;
    std::string e = Hdf5Source::open_first(path, &s, df_row_cap, matrix_long);
    if (e.empty()) *out = lock_hdf5_source(std::move(s));
    return e;
}

// ── Read helpers — defined after Hdf5Source so they can be referenced
// from build_table. ─────────────────────────────────────────────────────────

// Record the first read failure of the tab being built (see build_table).
static void note_read_error(const arrow::Status& st) {
    if (!st.ok() && t_h5_read_error.empty()) t_h5_read_error = st.message();
}

// [n_rows, n_cols] from a `shape` attribute; {0, 0} when absent.
static void read_shape2(const Store& store, const std::string& path, int64_t out[2]) {
    out[0] = 0; out[1] = 0;
    auto v = store.attr_ints(path, "shape");
    if (!v.empty()) out[0] = v[0];
    if (v.size() >= 2) out[1] = v[1];
}

// Number of elements in a 1-D array (0 if not rank-1 / absent).
static int64_t h5_len_1d(const Store& store, const std::string& path) {
    auto ai = store.info(path);
    return ai && ai->shape.size() == 1 ? ai->shape[0] : 0;
}

// Elements [off, off + len) of an HDF5 1-D dataset (a scalar: its value) as
// an Arrow column: int64, float64, utf8 (variable or fixed-length strings),
// enum member names (h5py's {FALSE, TRUE} as booleans), "?" otherwise.
arrow::Result<std::shared_ptr<arrow::Array>> Hdf5Store::read_column(const std::string& path,
                                                                    int64_t off, int64_t len) const {
    hid_t dset = dataset(path);
    if (dset < 0) return arrow::Status::IOError("cannot open dataset ", path);
    hid_t space = H5Dget_space(dset);
    const int nd = H5Sget_simple_extent_ndims(space);
    H5Sclose(space);
    if (nd > 1) return arrow::Status::Invalid("expected 1-D dataset");
    const bool scalar = nd == 0;
    const hsize_t n = scalar ? 1 : (hsize_t)std::max<int64_t>(len, 0);
    if (n == 0 && h5_read_why(dset) != "read failed")
        return arrow::Status::IOError(h5_read_failure(dset));

    // Read elements [off, off + n) of `dset` into `buf` via a hyperslab; `ms`
    // (the matching memory dataspace) is returned so vlen strings can be
    // reclaimed against it.
    herr_t rd_st = 0;   // a failed read is reported after the type branches
    auto read_n = [&](hid_t memtype, void* buf) -> hid_t {
        hid_t fs = H5Dget_space(dset);
        hsize_t start = (hsize_t)off, count = n;
        hid_t ms;
        if (scalar) {
            ms = H5Screate(H5S_SCALAR);
        } else {
            H5Sselect_hyperslab(fs, H5S_SELECT_SET, &start, nullptr, &count, nullptr);
            ms = H5Screate_simple(1, &count, nullptr);
        }
        if (n > 0 && H5Dread(dset, memtype, ms, fs, H5P_DEFAULT, buf) < 0) rd_st = -1;
        H5Sclose(fs);
        return ms;   // caller closes
    };

    hid_t t = H5Dget_type(dset);
    H5T_class_t cls = H5Tget_class(t);
    size_t tsz = H5Tget_size(t);
    std::shared_ptr<arrow::Array> arr;
    if (cls == H5T_INTEGER) {
        std::vector<int64_t> buf((size_t)n);
        const bool u64 = tsz == 8 && H5Tget_sign(t) == H5T_SGN_NONE;
        hid_t ms = read_n(u64 ? H5T_NATIVE_UINT64 : H5T_NATIVE_INT64, buf.data()); H5Sclose(ms);
        if (auto a = int_column((int64_t)n, u64, [&](int64_t i) { return buf[(size_t)i]; }); a.ok()) arr = *a;
    } else if (cls == H5T_FLOAT) {
        std::vector<double> buf((size_t)n);
        hid_t ms = read_n(H5T_NATIVE_DOUBLE, buf.data()); H5Sclose(ms);
        arr = float_column(n, tsz == 4, [&](int64_t i) { return buf[(size_t)i]; });
    } else if (cls == H5T_STRING) {
        arrow::StringBuilder b;
        if (H5Tis_variable_str(t)) {
            std::vector<char*> ptrs((size_t)n, nullptr);
            hid_t mt = H5Tcopy(H5T_C_S1);
            H5Tset_size(mt, H5T_VARIABLE);
            H5Tset_cset(mt, H5T_CSET_UTF8);
            hid_t ms = read_n(mt, ptrs.data());
            for (auto* p : ptrs) (void)b.Append(p ? std::string(p) : std::string{});
            // Free the vlens read into the buffer.
            if (n > 0 && rd_st >= 0) H5Dvlen_reclaim(mt, ms, H5P_DEFAULT, ptrs.data());
            H5Sclose(ms);
            H5Tclose(mt);
        } else {
            std::vector<char> buf((size_t)n * tsz, '\0');
            hid_t ms = read_n(t, buf.data()); H5Sclose(ms);
            for (hsize_t i = 0; i < n; ++i) {
                size_t l = strnlen(buf.data() + i * tsz, tsz);
                (void)b.Append(std::string(buf.data() + i * tsz, l));
            }
        }
        (void)b.Finish(&arr);
    } else if (cls == H5T_ENUM) {
        // Map enum codes to their member names — h5py stores a bool column as
        // an int enum {FALSE=0, TRUE=1}, which otherwise hit the "?" fallback.
        //
        // H5Tget_member_value writes one value in the enum's BASE type, i.e.
        // H5Tget_size(t) bytes, and that width comes from the file: an enum
        // whose base is a 256-byte integer is well-formed HDF5 and makes the
        // library write 256 bytes. Reading into a bare int64 therefore let a
        // crafted file scribble over the stack with bytes it chose. Size the
        // buffer from the type, and convert to int64 through HDF5 instead of
        // assuming a little-endian layout. H5Tconvert works in place and needs
        // room for the wider of source and destination.
        std::map<int64_t, std::string> names;
        int nmem = H5Tget_nmembers(t);
        hid_t base = H5Tget_super(t);
        size_t esz = H5Tget_size(t);
        for (int m = 0; base >= 0 && esz > 0 && m < nmem; ++m) {
            std::vector<unsigned char> raw(std::max(esz, sizeof(int64_t)), 0);
            if (H5Tget_member_value(t, (unsigned)m, raw.data()) < 0) continue;
            if (H5Tconvert(base, H5T_NATIVE_INT64, 1, raw.data(), nullptr,
                           H5P_DEFAULT) < 0)
                continue;   // value does not fit an int64 — it cannot match a
                            // datum read below as int64 either, so drop the name
            int64_t val = 0;
            std::memcpy(&val, raw.data(), sizeof(val));
            char* mn = H5Tget_member_name(t, (unsigned)m);
            if (mn) { names[val] = mn; H5free_memory(mn); }
        }
        if (base >= 0) H5Tclose(base);
        std::vector<int64_t> buf((size_t)n);
        hid_t ms = read_n(H5T_NATIVE_INT64, buf.data()); H5Sclose(ms);
        // h5py's bool: exactly {FALSE = 0, TRUE = 1}. A boolean column, not
        // the text "TRUE" / "FALSE".
        const bool h5py_bool = names.size() == 2 && names.count(0) && names.count(1) &&
                               names[0] == "FALSE" && names[1] == "TRUE";
        if (h5py_bool) {
            arrow::BooleanBuilder b;
            for (auto v : buf) (void)b.Append(v != 0);
            (void)b.Finish(&arr);
        } else {
            arrow::StringBuilder b;
            for (auto v : buf) {
                auto it = names.find(v);
                (void)b.Append(it != names.end() ? it->second : std::to_string(v));
            }
            (void)b.Finish(&arr);
        }
    } else {
        // Fallback: unsupported type (compound, opaque, …).
        arrow::StringBuilder b;
        for (hsize_t i = 0; i < n; ++i) (void)b.Append("?");
        (void)b.Finish(&arr);
    }
    H5Tclose(t);
    if (rd_st < 0) return arrow::Status::IOError(h5_read_failure(dset));
    return arr;
}

// Read a 1-D dataset as a single-column Arrow table. Only the first `row_cap`
// elements are read (a hyperslab) when row_cap >= 0; the full length is
// reported via full_rows. Bounds the read for huge obs/var columns.
static arrow::Result<std::shared_ptr<arrow::Table>>
read_1d_dataset_table(const Store& store, const std::string& path, int64_t row_cap,
                      int64_t* full_rows) {
    auto ai = store.info(path);
    if (!ai) return arrow::Status::IOError("cannot open dataset ", path);
    if (ai->shape.size() != 1) return arrow::Status::Invalid("expected 1-D dataset");
    const int64_t dim = ai->shape[0];
    if (full_rows) *full_rows = dim;
    int64_t n = dim;
    if (row_cap >= 0 && row_cap < dim) n = row_cap;
    auto col = store.read_column(path, 0, n);
    if (!col.ok()) {
        note_read_error(col.status());
        return col.status();
    }
    auto arr = *col;
    return arrow::Table::Make(arrow::schema({arrow::field("value", arr->type())}), {arr});
}

// Is the mask true (= NA) at row i? The mask is an HDF5 bool, which vv decodes
// to its enum member name ("TRUE"/"FALSE") — so accept the string form as well
// as a genuine Arrow boolean.
static bool anndata_mask_bit(const arrow::Array& m, int64_t i) {
    if (i >= m.length() || m.IsNull(i)) return false;
    if (m.type_id() == arrow::Type::BOOL)
        return static_cast<const arrow::BooleanArray&>(m).Value(i);
    std::string s = cell_to_string(m, i);
    return s == "TRUE" || s == "True" || s == "true" || s == "1";
}

// Null out `values` where the `mask` is true (anndata's nullable encodings: mask
// bit set = NA), whatever the type of the values: the column keeps its buffers
// and gets a validity bitmap.
static std::shared_ptr<arrow::Array> anndata_apply_null_mask(
        const std::shared_ptr<arrow::Array>& values,
        const std::shared_ptr<arrow::Array>& mask) {
    if (!mask) return values;
    bool any = false;
    for (int64_t i = 0; i < mask->length(); ++i)
        if (anndata_mask_bit(*mask, i)) { any = true; break; }
    if (!any) return values;
    arrow::TypedBufferBuilder<bool> valid;
    if (!valid.Append(values->offset(), true).ok()) return values;
    for (int64_t i = 0; i < values->length(); ++i)
        if (!valid.Append(values->IsValid(i) && !anndata_mask_bit(*mask, i)).ok()) return values;
    auto bits = valid.Finish();
    if (!bits.ok()) return values;
    auto data = values->data()->Copy();
    data->buffers[0] = *bits;
    data->null_count = arrow::kUnknownNullCount;
    return arrow::MakeArray(data);
}

// A column stored as a group of `values` and a `mask` of the missing ones:
// anndata's nullable-integer, nullable-boolean and nullable-string-array (the
// form of string columns and the index since 0.13).
static bool is_masked_column(const Store& store, const std::string& group) {
    return store.kind(group + "/values") == NodeKind::Array &&
           (store.kind(group + "/mask") == NodeKind::Array ||
            store.attr_string(group, "encoding-type").rfind("nullable-", 0) == 0);
}

// The first `cap` rows of such a column (all when negative).
static arrow::Result<std::shared_ptr<arrow::Array>>
read_masked_column(const Store& store, const std::string& sub, int64_t cap,
                           int64_t* full_rows) {
    const NodeKind vk = store.kind(sub + "/values");
    if (vk == NodeKind::Missing)
        return arrow::Status::Invalid("masked column: no 'values'");
    if (vk != NodeKind::Array) return arrow::Status::Invalid("masked column: open 'values'");
    auto vt = read_1d_dataset_table(store, sub + "/values", cap, full_rows);
    if (!vt.ok() || (*vt)->num_columns() == 0)
        return arrow::Status::Invalid("masked column: empty 'values'");
    std::shared_ptr<arrow::Array> arr = (*vt)->column(0)->chunk(0);
    if (store.kind(sub + "/mask") == NodeKind::Array) {
        auto mt = read_1d_dataset_table(store, sub + "/mask", cap, nullptr);
        if (mt.ok() && (*mt)->num_columns() > 0)
            arr = anndata_apply_null_mask(arr, (*mt)->column(0)->chunk(0));
    }
    return arr;
}

// Read AnnData's obs / var DataFrame layout — one column per non-special
// child link, categoricals expanded via the codes / categories sub-group.

// Reserved children of an obs/var group that are metadata, not columns.
// anndata < 0.8 parks every categorical's lookup table in a `__categories`
// group beside the columns; the reader skipped `__categories__` (with the
// trailing underscores), which is a name anndata has never written, so the
// real one fell through and was counted as a column.
static bool anndata_reserved_child(const std::string& name) {
    return name == "__categories" || name == "__categories__";
}

// A child of an obs / var group that is in no encoding vv reads as a column:
// left out of the table, and said so.
static void note_skipped_column(const Store& store, const std::string& path) {
    static std::mutex mu;
    static std::set<std::string> said;
    std::lock_guard<std::mutex> g(mu);
    if (!said.insert(path).second) return;
    const auto enc = store.attr_string(path, "encoding-type");
    std::fprintf(stderr, "vv: column '%s' is left out: a group%s\n", path.c_str(),
                 enc.empty() ? "" : (" with encoding-type '" + enc + "'").c_str());
}

// Number of real columns in an obs/var group — i.e. children minus the
// reserved ones.
static int64_t anndata_column_count(const Store& store, const std::string& group) {
    int64_t n = 0;
    for (const auto& c : store.children(group))
        if (!anndata_reserved_child(c)) ++n;
    return n;
}

// An AnnData categorical as an Arrow dictionary column: the codes are the
// indices and the categories keep their own type (strings, booleans,
// numbers), so a categorical of booleans is category[bool], distinct from
// category[string] and from a plain bool column. Shared by both encodings:
// the modern {codes, categories} group and the pre-0.8 "integer dataset +
// __categories/<name>" layout. Out-of-range and negative codes (anndata's
// -1 = missing) become nulls.
static std::shared_ptr<arrow::Array> anndata_decode_codes(
        const std::shared_ptr<arrow::Array>& codes_arr,
        const std::shared_ptr<arrow::Array>& cats_arr, bool ordered = false) {
    if (!codes_arr || !cats_arr || !arrow::is_integer(codes_arr->type_id())) return nullptr;
    const int64_t n = codes_arr->length(), nc = cats_arr->length();
    arrow::Int32Builder b;
    for (int64_t i = 0; i < n; ++i) {
        int64_t code = -1;
        if (!array_value_as_int64(*codes_arr, i, &code) || code < 0 || code >= nc) (void)b.AppendNull();
        else                        (void)b.Append((int32_t)code);
    }
    std::shared_ptr<arrow::Array> idx;
    if (!b.Finish(&idx).ok()) return nullptr;
    auto dict = arrow::DictionaryArray::FromArrays(
        arrow::dictionary(arrow::int32(), cats_arr->type(), ordered), idx, cats_arr);
    if (!dict.ok()) return nullptr;
    return *dict;
}

static arrow::Result<std::shared_ptr<arrow::Table>>
read_anndata_dataframe(const Store& store, const std::string& group, int64_t row_cap,
                       int64_t* full_rows) {
    auto names = store.children(group);
    // Identify the index column from the _index attribute if present.
    std::string idx_name = store.attr_string(group, "_index");
    arrow::FieldVector fields;
    std::vector<std::shared_ptr<arrow::Array>> cols;
    int64_t maxfull = 0;   // longest pre-cap child length (the real row count)

    // Helper to convert one child into a (name, array) pair.
    auto add_child = [&](const std::string& name) -> arrow::Status {
        // Skip private / reserved children.
        if (anndata_reserved_child(name)) return arrow::Status::OK();
        std::string display = name;
        const std::string child = group + "/" + name;
        const NodeKind kind = store.kind(child);
        if (kind == NodeKind::Missing) return arrow::Status::OK();
        if (kind == NodeKind::Group) {
            // AnnData modern categorical: group with "categories" + "codes" datasets.
            const std::string& sub = child;
            std::string enc = store.attr_string(sub, "encoding-type");
            if (enc == "categorical" &&
                store.kind(sub + "/categories") != NodeKind::Missing &&
                store.kind(sub + "/codes") != NodeKind::Missing) {
                // `codes` is row-length (cap it); `categories` is the lookup
                // table — read in full only if it's small enough.
                int64_t cats_len = h5_len_1d(store, sub + "/categories");
                int64_t cf = 0;
                auto codes_t = read_1d_dataset_table(store, sub + "/codes", row_cap, &cf);
                maxfull = std::max(maxfull, cf);

                if (cats_len > category_dict_cap()) {
                    // High-cardinality (e.g. per-cell barcodes): decoding would
                    // require reading the whole multi-million-entry dictionary.
                    // Show the integer codes instead for the preview.
                    if (codes_t.ok() && (*codes_t)->num_columns() > 0) {
                        cols.push_back((*codes_t)->column(0)->chunk(0));
                        fields.push_back(arrow::field(
                            display + " (codes)",
                            (*codes_t)->schema()->field(0)->type()));
                    }
                    return arrow::Status::OK();
                }

                auto cats_t = read_1d_dataset_table(store, sub + "/categories");
                const bool ordered = store.attr_bool(sub, "ordered");
                if (cats_t.ok() && codes_t.ok()) {
                    auto a = anndata_decode_codes((*codes_t)->column(0)->chunk(0),
                                                  (*cats_t)->column(0)->chunk(0), ordered);
                    if (a) {
                        cols.push_back(a);
                        fields.push_back(arrow::field(display, a->type()));
                    }
                }
                return arrow::Status::OK();
            }
            if (is_masked_column(store, sub)) {
                int64_t cf = 0;
                auto a = read_masked_column(store, sub, row_cap, &cf);
                maxfull = std::max(maxfull, cf);
                if (a.ok()) {
                    cols.push_back(*a);
                    fields.push_back(arrow::field(display, (*a)->type()));
                }
                return arrow::Status::OK();
            }
            note_skipped_column(store, sub);
            return arrow::Status::OK();
        }
        if (kind != NodeKind::Array) return arrow::Status::OK();

        // anndata < 0.8 categorical: the column IS the integer code array, and
        // its `categories` attribute is an HDF5 object reference to the lookup
        // table, which that writer always parked at `__categories/<column>` in
        // the same group. Without this the codes render as raw integers — and
        // the digit-grouping formatter makes them look like measurements
        // (`gene = 1_157`, `strand = 0`), which is worse than useless on a
        // real dataset.
        //
        // Resolved by name rather than by dereferencing the attribute: H5R's
        // API changed shape across the HDF5 versions vv builds against (1.14
        // in the static image, 2.x on a current distro), and the by-name
        // layout is what the writer that produced these files emitted. The
        // attribute is still required, so a plain integer column is never
        // mistaken for a categorical.
        const std::string legacy_cats = group + "/__categories/" + name;
        if (store.has_attr(child, "categories") &&
            store.kind(group + "/__categories") == NodeKind::Group &&
            store.kind(legacy_cats) == NodeKind::Array) {
            int64_t cats_len = h5_len_1d(store, legacy_cats);
            int64_t cf2 = 0;
            auto codes_t = read_1d_dataset_table(store, child, row_cap, &cf2);
            maxfull = std::max(maxfull, cf2);
            // Same guard as the modern branch: a per-cell-barcode
            // dictionary would mean reading millions of strings
            // just to render a preview.
            if (cats_len > category_dict_cap()) {
                if (codes_t.ok() && (*codes_t)->num_columns() > 0) {
                    cols.push_back((*codes_t)->column(0)->chunk(0));
                    fields.push_back(arrow::field(
                        display + " (codes)",
                        (*codes_t)->schema()->field(0)->type()));
                }
                return arrow::Status::OK();
            }
            auto cats_t = read_1d_dataset_table(store, legacy_cats);
            if (cats_t.ok() && codes_t.ok()) {
                auto a = anndata_decode_codes(
                    (*codes_t)->column(0)->chunk(0),
                    (*cats_t)->column(0)->chunk(0));
                if (a) {
                    cols.push_back(a);
                    fields.push_back(arrow::field(display, a->type()));
                    return arrow::Status::OK();
                }
            }
            // Decode failed — fall back to the raw codes.
            if (codes_t.ok() && (*codes_t)->num_columns() > 0) {
                cols.push_back((*codes_t)->column(0)->chunk(0));
                fields.push_back(arrow::field(
                    display,
                    (*codes_t)->schema()->field(0)->type()));
            }
            return arrow::Status::OK();
        }

        int64_t cf = 0;
        auto t = read_1d_dataset_table(store, child, row_cap, &cf);
        maxfull = std::max(maxfull, cf);
        if (t.ok() && (*t)->num_columns() > 0) {
            cols.push_back((*t)->column(0)->chunk(0));
            fields.push_back(arrow::field(display, (*t)->schema()->field(0)->type()));
        }
        return arrow::Status::OK();
    };

    // Emit the _index column first if it exists, then the rest in
    // discovered order.
    if (!idx_name.empty()) {
        auto it = std::find(names.begin(), names.end(), idx_name);
        if (it != names.end()) {
            ARROW_RETURN_NOT_OK(add_child(*it));
            names.erase(it);
        }
    }
    for (const auto& n : names)
        ARROW_RETURN_NOT_OK(add_child(n));

    if (full_rows) *full_rows = maxfull;

    // Every column of a DataFrame must share the same length. A malformed
    // AnnData (children of differing sizes, or a categorical whose codes are a
    // different length than its siblings) would otherwise produce an invalid
    // Arrow table and out-of-bounds reads when the TUI pages a row that exists
    // in one column but not another. Normalise to the longest column: pad
    // short ones with trailing nulls, slice over-long ones.
    int64_t target = 0;
    for (const auto& a : cols) target = std::max(target, a->length());
    for (auto& a : cols) {
        if (a->length() == target) continue;
        if (a->length() > target) { a = a->Slice(0, target); continue; }
        auto nulls = arrow::MakeArrayOfNull(a->type(), target - a->length());
        if (!nulls.ok()) continue;
        auto cat = arrow::Concatenate({a, *nulls});
        if (cat.ok()) a = *cat;
    }
    return arrow::Table::Make(arrow::schema(fields), cols, target);
}

// Read up to `cap` values of an AnnData component group's index dataset (the
// dataset named by the group's `_index` attribute, e.g. obs/var cell & gene
// identifiers) as display strings. `*index_name` receives that dataset's name
// for use as a column header. Leaves the outputs empty on any problem.
static void read_anndata_index_labels(const Store& store, const std::string& group,
                                      int64_t cap,
                                      std::vector<std::string>* out,
                                      std::string* index_name) {
    out->clear();
    if (index_name) index_name->clear();
    if (store.kind(group) != NodeKind::Group) return;
    std::string idx = store.attr_string(group, "_index");
    if (idx.empty()) idx = "_index";           // anndata's conventional default
    const std::string ip = group + "/" + idx;
    const NodeKind ik = store.kind(ip);
    if (ik == NodeKind::Missing) return;
    // _index is a string dataset (legacy) or a nullable-string-array group
    // (anndata >= 0.13).
    std::shared_ptr<arrow::Array> col;
    if (ik == NodeKind::Group) {
        auto a = read_masked_column(store, ip, cap, nullptr);
        if (a.ok()) col = *a;
    } else if (ik == NodeKind::Array) {
        auto t = read_1d_dataset_table(store, ip, cap);
        if (t.ok() && (*t)->num_columns() > 0) col = (*t)->column(0)->chunk(0);
    }
    if (!col) return;
    if (index_name) *index_name = idx;
    for (int64_t i = 0; i < col->length(); ++i)
        out->push_back(cell_to_string(*col, i));
}

// Metadata-backed views share the Store API with Zarr. Logical blocks stay
// fixed even when a dense sparse row needs several bounded physical reads.
class H5ViewportSource final : public TabularSource {
    struct Column {
        std::string                      name, values, mask, categories;
        int64_t                          length = 0, category_count = 0;
        bool                             ordered = false;
        std::shared_ptr<arrow::DataType> type;
    };
    StorePtr                                             file_;
    std::string                                          path_;
    OpenSpec                                             spec_;
    std::shared_ptr<arrow::Schema>                       schema_;
    std::vector<Column>                                  columns_;
    std::optional<Column>                                row_label_;
    std::map<std::string, std::shared_ptr<arrow::Array>> dictionaries_;
    int64_t                                              dictionary_bytes_ = 0;
    int64_t       rows_ = 0, full_rows_ = 0, full_cols_ = 0, data_cols_ = 0;
    bool          frame_ = false, sparse_ = false, csr_ = false, ints_ = false, u64_ = false, f32_ = false;
    arrow::Status status_;
    static constexpr int64_t kBlock           = 128;
    static constexpr int64_t kSparseStep      = 65536;
    // Rows per chunk: kBlock for a CSR matrix (a row's width varies); a frame
    // or 1-D array takes 8,192 (a full export or --describe of a 100,000-row
    // obs read 782 blocks per column at 128); a dense matrix about 256 Ki
    // cells, 128 to 8,192 rows.
    int64_t block_ = kBlock;
    static constexpr int64_t kDictionaryBytes = 8 << 20;
    // CSC: the column pointers, and the columns read so far as their stored
    // (row, value) pairs sorted by row, within csc_cache_bytes() (the least
    // recently used go first): a block of rows is then a binary search in
    // each requested column. A request whose columns hold more than that
    // (a full-width export) reads csc_stream_, the whole-matrix source that
    // transposes the matrix to CSR once, as exports did before.
    struct CscColumn {
        std::vector<int64_t> rows;
        std::vector<double>  vals;
    };
    // 256 MiB; VV_CSC_CACHE_BYTES overrides it (the test suite sends a
    // small matrix through the stream that way).
    static int64_t csc_cache_bytes() {
        static const int64_t bytes = [] () -> int64_t {
            if (const char* e = std::getenv("VV_CSC_CACHE_BYTES")) {
                char*     end = nullptr;
                long long v   = std::strtoll(e, &end, 10);
                if (end != e && v > 0) return (int64_t)v;
            }
            return (int64_t)256 << 20;
        }();
        return bytes;
    }
    std::vector<int64_t>                                        csc_ptr_;
    std::list<std::pair<int64_t, CscColumn>>                    csc_cols_;
    std::map<int64_t, std::list<std::pair<int64_t, CscColumn>>::iterator> csc_index_;
    int64_t                                                     csc_bytes_ = 0;
    std::unique_ptr<TabularSource>                              csc_stream_;
    // The stream's chunks read last, with the columns they were read for.
    std::vector<std::tuple<int, std::vector<int>, std::shared_ptr<arrow::Table>>> stream_chunks_;

    arrow::Result<Column> describe_column(const std::string& name, const std::string& path) const {
        Column c;
        c.name   = name;
        c.values = path;
        if (file_->kind(path) == NodeKind::Group) {
            const auto enc = file_->attr_string(path, "encoding-type");
            if (enc == "categorical") {
                c.values     = path + "/codes";
                c.categories = path + "/categories";
                c.ordered    = file_->attr_bool(path, "ordered");
            } else if (is_masked_column(*file_, path)) {
                c.values = path + "/values";
                if (file_->kind(path + "/mask") == NodeKind::Array) c.mask = path + "/mask";
            } else {
                return arrow::Status::Invalid(path, ": unsupported column encoding ", enc);
            }
        } else {
            const auto        slash = path.find_last_of('/');
            const std::string legacy =
                path.substr(0, slash) + "/__categories/" + path.substr(slash + 1);
            if (file_->has_attr(path, "categories") && file_->kind(legacy) == NodeKind::Array)
                c.categories = legacy;
        }
        auto ai = file_->info(c.values);
        if (!ai || ai->shape.size() != 1 || ai->shape[0] < 0)
            return arrow::Status::Invalid(c.values, ": expected 1-D column");
        c.length = ai->shape[0];
        // A zero-length read obtains the converted type, including HDF5 enum
        // metadata, without reading values or inferring from a sample.
        ARROW_ASSIGN_OR_RAISE(auto empty, file_->read_column(c.values, 0, 0));
        c.type = empty->type();
        if (!c.categories.empty()) {
            auto cats = file_->info(c.categories);
            if (!cats || cats->shape.size() != 1 || cats->shape[0] < 0)
                return arrow::Status::Invalid(c.categories, ": expected 1-D categories");
            c.category_count = cats->shape[0];
            if (c.category_count > category_dict_cap()) {
                c.name += " (codes)";
                c.categories.clear();
            } else {
                ARROW_ASSIGN_OR_RAISE(auto ce, file_->read_column(c.categories, 0, 0));
                c.type = arrow::dictionary(arrow::int32(), ce->type(), c.ordered);
            }
        }
        return c;
    }

    arrow::Result<std::shared_ptr<arrow::Array>> read_column(const Column& c, int64_t off,
                                                             int64_t n) {
        const int64_t take = std::min(n, std::max<int64_t>(0, c.length - off));
        ARROW_ASSIGN_OR_RAISE(auto a, file_->read_column(c.values, std::min(off, c.length), take));
        if (!c.mask.empty()) {
            auto mi = file_->info(c.mask);
            if (!mi || mi->shape.size() != 1)
                return arrow::Status::Invalid(c.mask, ": expected 1-D mask");
            const int64_t mn = std::min(take, std::max<int64_t>(0, mi->shape[0] - off));
            ARROW_ASSIGN_OR_RAISE(auto mask,
                                  file_->read_column(c.mask, std::min(off, mi->shape[0]), mn));
            a = anndata_apply_null_mask(a, mask);
        }
        if (!c.categories.empty()) {
            auto                          it = dictionaries_.find(c.categories);
            std::shared_ptr<arrow::Array> cats;
            if (it != dictionaries_.end())
                cats = it->second;
            else {
                ARROW_ASSIGN_OR_RAISE(cats, file_->read_column(c.categories, 0, c.category_count));
                int64_t bytes = 0;
                for (const auto& b : cats->data()->buffers)
                    if (b) bytes += b->size();
                if (bytes <= kDictionaryBytes - dictionary_bytes_) {
                    dictionaries_.emplace(c.categories, cats);
                    dictionary_bytes_ += bytes;
                }
            }
            a = anndata_decode_codes(a, cats, c.ordered);
            if (!a) return arrow::Status::Invalid(c.values, ": cannot decode categorical codes");
        }
        if (take < n) {
            ARROW_ASSIGN_OR_RAISE(auto nulls, arrow::MakeArrayOfNull(a->type(), n - take));
            ARROW_ASSIGN_OR_RAISE(a, arrow::Concatenate({a, nulls}));
        }
        return a;
    }

    arrow::Status init() {
        using K = OpenSpec::Kind;
        frame_  = spec_.kind == K::DataFrame || spec_.kind == K::Dataset1D;
        arrow::FieldVector fields;
        if (frame_) {
            std::vector<std::string> names;
            if (spec_.kind == K::Dataset1D)
                names.push_back("value");
            else {
                names          = file_->children(spec_.h5_path);
                const auto idx = file_->attr_string(spec_.h5_path, "_index");
                auto       it  = std::find(names.begin(), names.end(), idx);
                if (it != names.end()) std::rotate(names.begin(), it, it + 1);
            }
            for (const auto& name : names) {
                if (anndata_reserved_child(name)) continue;
                const auto p =
                    spec_.kind == K::Dataset1D ? spec_.h5_path : spec_.h5_path + "/" + name;
                if (file_->kind(p) == NodeKind::Group &&
                    file_->attr_string(p, "encoding-type") != "categorical" &&
                    !is_masked_column(*file_, p)) {
                    note_skipped_column(*file_, p);
                    continue;
                }
                ARROW_ASSIGN_OR_RAISE(auto c, describe_column(name, p));
                rows_ = std::max(rows_, c.length);
                fields.push_back(arrow::field(c.name, c.type));
                columns_.push_back(std::move(c));
            }
            full_rows_ = rows_;
            full_cols_ = data_cols_ = fields.size();
        } else {
            sparse_ = spec_.kind == K::Sparse;
            if (sparse_) {
                const auto enc = file_->attr_string(spec_.h5_path, "encoding-type");
                csr_           = enc == "csr_matrix";
                if (!csr_ && enc != "csc_matrix")
                    return arrow::Status::Invalid(spec_.h5_path, ": expected CSR/CSC");
                int64_t shape[2] = {0, 0};
                read_shape2(*file_, spec_.h5_path, shape);
                full_rows_ = shape[0];
                full_cols_ = shape[1];
                auto ptr   = file_->info(spec_.h5_path + "/indptr");
                auto idx   = file_->info(spec_.h5_path + "/indices");
                auto data  = file_->info(spec_.h5_path + "/data");
                if (!ptr || ptr->shape.size() != 1 || ptr->shape[0] < 1 || !idx ||
                    idx->shape.size() != 1 || !data || data->shape.size() != 1)
                    return arrow::Status::Invalid(spec_.h5_path,
                                                  ": missing 1-D indptr/indices/data");
                auto& major = csr_ ? full_rows_ : full_cols_;
                major       = std::min(major, ptr->shape[0] - 1);
                f32_        = is_float32(*data);
            } else {
                auto ai = file_->info(spec_.h5_path);
                if (!ai || ai->shape.size() != 2)
                    return arrow::Status::Invalid(spec_.h5_path, ": expected 2-D array");
                if (ai->cls != VClass::Int && ai->cls != VClass::Float)
                    return arrow::Status::NotImplemented(spec_.h5_path, ": nonnumeric 2-D array");
                full_rows_ = ai->shape[0];
                full_cols_ = ai->shape[1];
                ints_      = ai->cls == VClass::Int;
                u64_       = is_uint64(*ai);
                f32_       = is_float32(*ai);
            }
            if (full_rows_ < 0 || full_cols_ < 0)
                return arrow::Status::Invalid(spec_.h5_path, ": negative matrix shape");
            // Every row and column: a viewer reads the columns it shows
            // (read_chunk's column list).
            rows_      = full_rows_;
            data_cols_ = full_cols_;
            std::vector<std::string> names;
            if (spec_.kind != K::Dataset2D) {
                const auto root   = anndata_root(spec_.h5_path);
                const bool by_var = spec_.axes == AnnMatrixAxes::VarByDim;
                const auto group  = root + (by_var ? "/var" : "/obs");
                auto       idx    = file_->attr_string(group, "_index");
                if (idx.empty()) idx = "_index";
                if (file_->kind(group + "/" + idx) != NodeKind::Missing) {
                    ARROW_ASSIGN_OR_RAISE(
                        auto c, describe_column(idx == "_index" ? (by_var ? "var" : "obs") : idx,
                                                group + "/" + idx));
                    row_label_ = std::move(c);
                    fields.push_back(arrow::field(row_label_->name, arrow::utf8()));
                }
                if (spec_.axes == AnnMatrixAxes::ObsByVar ||
                    spec_.axes == AnnMatrixAxes::ObsByRawVar) {
                    const auto vg =
                        root + (spec_.axes == AnnMatrixAxes::ObsByRawVar ? "/raw/var" : "/var");
                    auto vi = file_->attr_string(vg, "_index");
                    if (vi.empty()) vi = "_index";
                    if (file_->kind(vg + "/" + vi) != NodeKind::Missing) {
                        ARROW_ASSIGN_OR_RAISE(auto c, describe_column(vi, vg + "/" + vi));
                        ARROW_ASSIGN_OR_RAISE(auto a,
                                              read_column(c, 0, std::min(data_cols_, c.length)));
                        for (int64_t i = 0; i < a->length(); ++i)
                            names.push_back(cell_to_string(*a, i));
                        unique_column_names(&names, {});
                    }
                } else if (!spec_.key.empty()) {
                    for (int64_t i = 0; i < data_cols_; ++i)
                        names.push_back(spec_.key + std::to_string(i + 1));
                }
            }
            for (int64_t i = 0; i < data_cols_; ++i)
                fields.push_back(arrow::field(
                    i < (int64_t)names.size() ? names[(size_t)i] : "col" + std::to_string(i),
                    ints_ ? int_type(u64_) : float_type(f32_)));
        }
        if (frame_ || data_cols_ <= 1)
            block_ = 8192;
        else if (sparse_ && !csr_)
            // The whole-matrix stream's block (H5MatrixStreamSource), so a
            // full-width read is one of its chunks, not two stitched.
            block_ = std::clamp<int64_t>(4000000 / std::max<int64_t>(1, full_cols_), 1, 65536);
        else if (!sparse_)
            block_ = std::clamp<int64_t>((256 << 10) / std::max<int64_t>(1, data_cols_), kBlock, 8192);
        if (rows_ / block_ >= INT_MAX)
            return arrow::Status::CapacityError(spec_.h5_path, ": too many row blocks");
        schema_ = arrow::schema(fields);
        return arrow::Status::OK();
    }

    arrow::Status load_csc_pointers() {
        if (!csc_ptr_.empty()) return arrow::Status::OK();
        const auto    base = spec_.h5_path;
        const int64_t available =
            std::min(h5_len_1d(*file_, base + "/indices"), h5_len_1d(*file_, base + "/data"));
        std::vector<int64_t> ptr((size_t)full_cols_ + 1);
        ARROW_RETURN_NOT_OK(file_->read_i64(base + "/indptr", 0, full_cols_ + 1, ptr.data()));
        for (int64_t c = 0; c < full_cols_; ++c)
            if (ptr[(size_t)c] < 0 || ptr[(size_t)c + 1] < ptr[(size_t)c] ||
                ptr[(size_t)c + 1] > available)
                return arrow::Status::Invalid(base, ": invalid sparse pointers");
        csc_ptr_ = std::move(ptr);
        return arrow::Status::OK();
    }

    // Column `c` of a CSC matrix, from the cache or read and sorted by row.
    arrow::Result<const CscColumn*> csc_column(int64_t c) {
        if (auto it = csc_index_.find(c); it != csc_index_.end()) {
            csc_cols_.splice(csc_cols_.begin(), csc_cols_, it->second);
            return &csc_cols_.front().second;
        }
        ARROW_RETURN_NOT_OK(load_csc_pointers());
        const auto    base = spec_.h5_path;
        const int64_t p0 = csc_ptr_[(size_t)c], nnz = csc_ptr_[(size_t)c + 1] - p0;
        CscColumn     col;
        col.rows.resize((size_t)nnz);
        col.vals.resize((size_t)nnz);
        for (int64_t k = 0; k < nnz; k += kSparseStep) {
            const int64_t take = std::min(kSparseStep, nnz - k);
            ARROW_RETURN_NOT_OK(file_->read_i64(base + "/indices", p0 + k, take, col.rows.data() + k));
            ARROW_RETURN_NOT_OK(file_->read_f64(base + "/data", p0 + k, take, col.vals.data() + k));
        }
        for (int64_t r : col.rows)
            if (r < 0 || r >= full_rows_)
                return arrow::Status::Invalid(base, ": sparse index out of range");
        if (!std::is_sorted(col.rows.begin(), col.rows.end())) {
            std::vector<size_t> order(col.rows.size());
            std::iota(order.begin(), order.end(), size_t(0));
            std::stable_sort(order.begin(), order.end(),
                             [&](size_t a, size_t b) { return col.rows[a] < col.rows[b]; });
            CscColumn sorted;
            sorted.rows.reserve(order.size());
            sorted.vals.reserve(order.size());
            for (size_t k : order) {
                sorted.rows.push_back(col.rows[k]);
                sorted.vals.push_back(col.vals[k]);
            }
            col = std::move(sorted);
        }
        csc_bytes_ += nnz * 16;
        csc_cols_.emplace_front(c, std::move(col));
        csc_index_[c] = csc_cols_.begin();
        while (csc_bytes_ > csc_cache_bytes() && csc_cols_.size() > 1) {
            csc_bytes_ -= (int64_t)csc_cols_.back().second.rows.size() * 16;
            csc_index_.erase(csc_cols_.back().first);
            csc_cols_.pop_back();
        }
        return &csc_cols_.front().second;
    }

    // True when the CSC columns `cols` (schema indexes) not yet cached hold
    // more than the cache: such a read goes through csc_stream_.
    arrow::Result<bool> csc_too_wide(const std::vector<int>& cols) {
        ARROW_RETURN_NOT_OK(load_csc_pointers());
        const int shift = row_label_ ? 1 : 0;
        int64_t   bytes = 0;
        for (int c : cols) {
            const int64_t d = c - shift;
            if (d < 0 || csc_index_.count(d)) continue;
            bytes += (csc_ptr_[(size_t)d + 1] - csc_ptr_[(size_t)d]) * 16;
            if (bytes > csc_cache_bytes()) return true;
        }
        return false;
    }

    // Rows [off, off + n) of columns `cols` from the whole-matrix stream.
    arrow::Status read_csc_stream(int64_t off, int64_t n, const std::vector<int>& cols,
                                  std::shared_ptr<arrow::Table>* out) {
        if (!csc_stream_) {
            csc_stream_ = make_h5_matrix_stream(file_, path_, spec_);
            if (!csc_stream_ || !csc_stream_->schema()->Equals(*schema_))
                return arrow::Status::Invalid(spec_.h5_path, ": cannot stream the CSC matrix");
        }
        std::vector<std::shared_ptr<arrow::Table>> parts;
        for (int i = 0; i < csc_stream_->num_chunks(); ++i) {
            const auto m = csc_stream_->chunk_meta(i);
            if (m.first_row + m.num_rows <= off) continue;
            if (m.first_row >= off + n) break;
            std::shared_ptr<arrow::Table> t;
            for (const auto& [ci, cc, ct] : stream_chunks_)
                if (ci == i && cc == cols) t = ct;
            if (!t) {
                ARROW_RETURN_NOT_OK(csc_stream_->read_chunk(i, cols, &t));
                if (stream_chunks_.size() >= 2) stream_chunks_.erase(stream_chunks_.begin());
                stream_chunks_.emplace_back(i, cols, t);
            }
            const int64_t a = std::max(off, m.first_row) - m.first_row;
            const int64_t b = std::min(off + n, m.first_row + m.num_rows) - m.first_row;
            parts.push_back(t->Slice(a, b - a));
        }
        if (parts.size() == 1) {
            *out = parts.front();
            return arrow::Status::OK();
        }
        ARROW_ASSIGN_OR_RAISE(auto joined, arrow::ConcatenateTables(parts));
        ARROW_ASSIGN_OR_RAISE(*out, joined->CombineChunks());
        return arrow::Status::OK();
    }

    arrow::Status read_matrix(int64_t off, int64_t n, const std::vector<int>& cols,
                              std::vector<std::shared_ptr<arrow::Array>>* arrays) {
        const int        shift = row_label_ ? 1 : 0;
        std::vector<int> selected;
        for (int c : cols)
            if (c >= shift) selected.push_back(c - shift);
        std::sort(selected.begin(), selected.end());
        selected.erase(std::unique(selected.begin(), selected.end()), selected.end());
        std::map<int, std::shared_ptr<arrow::Array>> values;
        if (sparse_ && !csr_ && !selected.empty()) {
            for (int c : selected) {
                ARROW_ASSIGN_OR_RAISE(const CscColumn* col, csc_column(c));
                std::vector<double> dense((size_t)n, 0);
                auto lo = std::lower_bound(col->rows.begin(), col->rows.end(), off);
                auto hi = std::lower_bound(lo, col->rows.end(), off + n);
                // Entries stored twice for one cell add up, as in scipy.
                for (auto it = lo; it != hi; ++it)
                    dense[(size_t)(*it - off)] += col->vals[(size_t)(it - col->rows.begin())];
                values[c] = float_column(n, f32_, [&](int64_t i) { return dense[(size_t)i]; });
            }
        } else if (sparse_ && !selected.empty()) {        // CSR: the block's rows
            std::vector<std::vector<double>> dense(selected.size(),
                                                   std::vector<double>((size_t)n, 0));
            const auto                       base = spec_.h5_path;
            const int64_t                    available =
                std::min(h5_len_1d(*file_, base + "/indices"), h5_len_1d(*file_, base + "/data"));
            std::vector<int64_t> ptr((size_t)n + 1);
            ARROW_RETURN_NOT_OK(file_->read_i64(base + "/indptr", off, n + 1, ptr.data()));
            for (int64_t r = 0; r < n; ++r)
                if (ptr[(size_t)r] < 0 || ptr[(size_t)r + 1] < ptr[(size_t)r] ||
                    ptr[(size_t)r + 1] > available)
                    return arrow::Status::Invalid(base, ": invalid sparse pointers");
            std::vector<int64_t> idx;
            std::vector<double>  data;
            int64_t              row = 0;
            for (int64_t k = ptr.front(); k < ptr.back();) {
                const int64_t take = std::min(kSparseStep, ptr.back() - k);
                idx.resize((size_t)take);
                data.resize((size_t)take);
                ARROW_RETURN_NOT_OK(file_->read_i64(base + "/indices", k, take, idx.data()));
                ARROW_RETURN_NOT_OK(file_->read_f64(base + "/data", k, take, data.data()));
                for (int64_t j = 0; j < take; ++j) {
                    const int64_t v = idx[(size_t)j];
                    if (v < 0 || v >= full_cols_)
                        return arrow::Status::Invalid(base, ": sparse index out of range");
                    while (row + 1 < n && k + j >= ptr[(size_t)row + 1]) ++row;
                    auto it = std::lower_bound(selected.begin(), selected.end(), v);
                    if (it != selected.end() && *it == v)
                        dense[(size_t)(it - selected.begin())][(size_t)row] += data[(size_t)j];
                }
                k += take;
            }
            for (size_t j = 0; j < selected.size(); ++j)
                values[selected[j]] =
                    float_column(n, f32_, [&](int64_t i) { return dense[j][(size_t)i]; });
        } else if (!sparse_) {
            for (size_t i = 0; i < selected.size();) {
                size_t end = i + 1;
                while (end < selected.size() && selected[end] == selected[end - 1] + 1) ++end;
                const int64_t nc = end - i;
                if (ints_) {
                    std::vector<int64_t> buf((size_t)(n * nc));
                    ARROW_RETURN_NOT_OK(
                        file_->read_block_i64(spec_.h5_path, off, n, selected[i], nc, buf.data()));
                    for (size_t j = i; j < end; ++j) {
                        ARROW_ASSIGN_OR_RAISE(values[selected[j]], int_column(n, u64_, [&](int64_t r) {
                            return buf[(size_t)(r * nc) + j - i]; }));
                    }
                } else {
                    std::vector<double> buf((size_t)(n * nc));
                    ARROW_RETURN_NOT_OK(
                        file_->read_block_f64(spec_.h5_path, off, n, selected[i], nc, buf.data()));
                    for (size_t j = i; j < end; ++j)
                        values[selected[j]] = float_column(
                            n, f32_, [&](int64_t r) { return buf[(size_t)(r * nc) + j - i]; });
                }
                i = end;
            }
        }
        std::shared_ptr<arrow::Array> labels;
        if (row_label_ && std::find(cols.begin(), cols.end(), 0) != cols.end()) {
            ARROW_ASSIGN_OR_RAISE(auto a, read_column(*row_label_, off, n));
            arrow::StringBuilder b;
            for (int64_t r = 0; r < n; ++r) {
                if (a->IsNull(r))
                    ARROW_RETURN_NOT_OK(b.AppendNull());
                else
                    ARROW_RETURN_NOT_OK(b.Append(cell_to_string(*a, r)));
            }
            ARROW_RETURN_NOT_OK(b.Finish(&labels));
        }
        for (int c : cols) arrays->push_back(c < shift ? labels : values.at(c - shift));
        return arrow::Status::OK();
    }

    arrow::Status read_range(int64_t off, int64_t n, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) {
        if (!status_.ok()) return status_;
        arrow::FieldVector                         fields;
        std::vector<std::shared_ptr<arrow::Array>> arrays;
        for (int c : cols) {
            if (c < 0 || c >= schema_->num_fields())
                return status_ = arrow::Status::IndexError("column ", c);
            fields.push_back(schema_->field(c));
        }
        if (frame_) {
            for (int c : cols) {
                auto a = read_column(columns_[(size_t)c], off, n);
                if (!a.ok()) return status_ = a.status();
                arrays.push_back(*a);
            }
        } else {
            if (sparse_ && !csr_) {
                auto wide = csc_too_wide(cols);
                if (!wide.ok()) return status_ = wide.status();
                if (*wide) {
                    auto st = read_csc_stream(off, n, cols, out);
                    if (!st.ok()) return status_ = st;
                    return arrow::Status::OK();
                }
            }
            auto st = read_matrix(off, n, cols, &arrays);
            if (!st.ok()) return status_ = st;
        }
        *out = arrow::Table::Make(arrow::schema(fields), arrays, n);
        return arrow::Status::OK();
    }

public:
    static arrow::Result<std::unique_ptr<TabularSource>> make(StorePtr           file,
                                                              const std::string& path,
                                                              const OpenSpec&    spec) {
        auto s   = std::make_unique<H5ViewportSource>();
        s->file_ = std::move(file);
        s->path_ = path;
        s->spec_ = spec;
        ARROW_RETURN_NOT_OK(s->init());
        return std::unique_ptr<TabularSource>(std::move(s));
    }
    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t                        total_rows() const override { return rows_; }
    int       num_chunks() const override { return (int)(rows_ / block_ + (rows_ % block_ != 0)); }
    ChunkMeta chunk_meta(int i) const override {
        if (i < 0 || i >= num_chunks()) return {rows_, 0};
        return {(int64_t)i * block_, std::min(block_, rows_ - (int64_t)i * block_)};
    }
    bool               random_access() const override { return true; }
    arrow::Status      read_status() const override { return status_; }
    const std::string& path() const override { return path_; }
    std::string        tab_label() const override { return spec_.display; }
    PreviewLimit       preview_limit() const override {
        return {rows_, full_rows_, data_cols_, full_cols_};
    }
    std::string footer() const override {
        const bool anndata = spec_.kind == OpenSpec::Kind::DataFrame ||
                             spec_.kind == OpenSpec::Kind::Sparse ||
                             spec_.kind == OpenSpec::Kind::Matrix2D;
        std::string s = "Format: " + (anndata ? std::string("AnnData") : file_->format_name()) +
                        " " + spec_.display + "  |  Rows: " + std::to_string(rows_) +
                        "  |  Cols: " + std::to_string(data_cols_);
        auto lim = preview_limit();
        if (lim.rows_capped())
            s += "  |  preview: first " + std::to_string(rows_) + " of " +
                 std::to_string(full_rows_) + " rows";
        if (lim.cols_capped())
            s += "  |  preview: first " + std::to_string(data_cols_) + " of " +
                 std::to_string(full_cols_) + " cols";
        if (!spec_.footer_hint.empty()) s += "  |  " + spec_.footer_hint;
        return s;
    }
    arrow::Status read_chunk(int i, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        if (i < 0 || i >= num_chunks()) return arrow::Status::IndexError("chunk ", i);
        auto m = chunk_meta(i);
        return read_range(m.first_row, m.num_rows, cols, out);
    }
    arrow::Status read_first(int64_t n, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        n = std::clamp<int64_t>(n, 0, rows_);
        return n <= block_ ? read_range(0, n, cols, out) : TabularSource::read_first(n, cols, out);
    }
};

static arrow::Result<std::unique_ptr<TabularSource>> make_h5_viewport(const StorePtr&    file,
                                                                      const std::string& path,
                                                                      const OpenSpec&    spec) {
    return H5ViewportSource::make(file, path, spec);
}

// ── A whole AnnData / HDF5 matrix, streamed in row blocks ───────────────────
//
// The export counterpart of the capped matrix preview: every row and column
// of a dense 2-D dataset (hyperslabs; Loom's genes × cells read as column
// slabs), or a CSR-style group (AnnData CSR, Cell Ranger's barcode-major
// matrix: indptr ranges, densified per block), with the preview's columns —
// the row label, then one column per gene / dimension. Blocks hold about 4
// million cells, so memory is bounded however large the matrix. Values keep
// the preview's types. An AnnData CSC matrix is transposed to CSR in memory
// on the first read (about 12 bytes per stored value).
class H5MatrixStreamSource : public TabularSource {
public:
    // How rows map onto the stored data: a dense dataset read row by row
    // (Dense), a dense dataset whose columns are the rows (DenseT: Loom's
    // genes × cells, shown cells × genes), or a group with CSR-style
    // data / indices / indptr over the rows (AnnData CSR, Cell Ranger), or
    // over the columns (Csc: AnnData CSC, transposed in memory on first read).
    enum class Layout { Dense, DenseT, Csr, Csc };
    struct Plan {
        std::string h5_path, label, format;
        Layout      layout = Layout::Dense;
        int64_t     rows = 0, cols = 0;
        bool        ints = false;            // int64 values, else double
        bool        u64 = false;             // with ints: uint64 values, as their bits
        bool        f32 = false;             // float32 values (read as double)
        std::string row_header;              // row label column ("" = none)
        std::vector<std::string> row_labels, col_names;
        // --matrix long: the column-label column's name ("var", the var
        // index name, "dim" for an embedding, ...); row_header names the row
        // labels ("obs" when the wide view has none). Empty labels → indexes.
        std::string long_row = "row", long_col = "col";
        std::string note;                    // the footer's last part ("" = none)
    };

private:
    StorePtr    file_;
    std::string path_;
    Plan        plan_;
    int64_t     block_ = 1;
    std::shared_ptr<arrow::Schema> schema_;
    mutable arrow::Status status_;
    // Layout::Csc: the matrix as CSR (row pointers, column, value), built by
    // one counting-sort pass over indices / data the first time a chunk is
    // read — about 12 bytes per stored value plus 8 per row. csr_col_ /
    // csr_val_ hold the entries of rows [band_row_[band_], band_row_[band_ + 1]),
    // entry e of the matrix at e - band_base_: every row when the entries fit
    // csc_transpose_bytes(), else one band of rows at a time, read back from
    // the scratch file the transpose wrote (SpillEntry records in band order,
    // each band's entries in column order).
    bool                 csr_built_ = false;
    std::vector<int64_t> csr_ptr_;
    std::vector<int32_t> csr_col_;
    std::vector<double>  csr_val_;
    std::vector<int64_t> band_row_;
    int                  band_ = -1;
    int64_t              band_base_ = 0;
    int                  spill_fd_ = -1;
    std::string          spill_path_;
    struct SpillEntry {
        uint32_t row;    // within its band
        int32_t  col;
        double   val;
    };
    // The transposed entries kept in memory at once: 2 GiB;
    // VV_CSC_TRANSPOSE_BYTES overrides it (the test suite sends a small
    // matrix through the scratch file that way).
    static int64_t csc_transpose_bytes() {
        static const int64_t bytes = [] () -> int64_t {
            if (const char* e = std::getenv("VV_CSC_TRANSPOSE_BYTES")) {
                char*     end = nullptr;
                long long v   = std::strtoll(e, &end, 10);
                if (end != e && v > 0) return (int64_t)v;
            }
            return (int64_t)2 << 30;
        }();
        return bytes;
    }

    // A slice of the group's indptr / indices / data; false with `err` set.
    bool read_slice(const char* name, int64_t off, int64_t len, int64_t* buf, std::string* err) const {
        if (len == 0) return true;
        const std::string p = plan_.h5_path + "/" + name;
        if (file_->kind(p) != NodeKind::Array) { *err = p + ": cannot open"; return false; }
        auto st = file_->read_i64(p, off, len, buf);
        if (!st.ok()) *err = st.message();
        return st.ok();
    }
    bool read_slice(const char* name, int64_t off, int64_t len, double* buf, std::string* err) const {
        if (len == 0) return true;
        const std::string p = plan_.h5_path + "/" + name;
        if (file_->kind(p) != NodeKind::Array) { *err = p + ": cannot open"; return false; }
        auto st = file_->read_f64(p, off, len, buf);
        if (!st.ok()) *err = st.message();
        return st.ok();
    }

    arrow::Status build_csr_from_csc() {
        const std::string& gp = plan_.h5_path;
        const int64_t R = plan_.rows, C = plan_.cols;
        if (C > INT32_MAX) return arrow::Status::Invalid(gp, ": too many columns");
        if (file_->kind(gp) != NodeKind::Group) return arrow::Status::IOError("cannot open ", gp);
        std::string err;
        std::vector<int64_t> cptr((size_t)C + 1);
        bool ok = read_slice("indptr", 0, C + 1, cptr.data(), &err);
        const int64_t nnz = ok ? cptr[(size_t)C] - cptr[0] : 0;
        for (int64_t c = 0; ok && c < C; ++c)
            if (cptr[(size_t)c + 1] < cptr[(size_t)c]) { err = gp + "/indptr decreases"; ok = false; }
        // Pass 1: entries per row. Pass 2: scatter (column, value) into each
        // row's slots in column order, so every row comes out sorted.
        constexpr int64_t kStep = (int64_t)1 << 22;
        std::vector<int64_t> idx;
        std::vector<double>  val;
        if (ok) csr_ptr_.assign((size_t)R + 1, 0);
        for (int64_t k0 = 0; ok && k0 < nnz; k0 += kStep) {
            const int64_t len = std::min(kStep, nnz - k0);
            idx.resize((size_t)len);
            ok = read_slice("indices", cptr[0] + k0, len, idx.data(), &err);
            for (int64_t k = 0; ok && k < len; ++k) {
                if (idx[(size_t)k] < 0 || idx[(size_t)k] >= R) { err = gp + ": row index out of range"; ok = false; break; }
                ++csr_ptr_[(size_t)idx[(size_t)k] + 1];
            }
        }
        if (ok) {
            for (int64_t r = 0; r < R; ++r) csr_ptr_[(size_t)r + 1] += csr_ptr_[(size_t)r];
        }
        // Row bands of at most `cap` entries (a longer row is a band of its
        // own): one band, in memory, when everything fits.
        const int64_t cap = std::max<int64_t>(1, csc_transpose_bytes() / 12);
        const bool spill = ok && nnz > cap;
        if (ok) {
            band_row_.assign(1, 0);
            if (spill) {
                if (R > (int64_t)UINT32_MAX) { err = gp + ": too many rows"; ok = false; }
                for (int64_t r = 0, first = 0; ok && r < R; ++r)
                    if (r > first && csr_ptr_[(size_t)r + 1] - csr_ptr_[(size_t)first] > cap) {
                        band_row_.push_back(r);
                        first = r;
                    }
            }
            band_row_.push_back(R);
        }
        if (ok && !spill) {
            csr_col_.resize((size_t)nnz);
            csr_val_.resize((size_t)nnz);
        }
        const size_t nb = ok ? band_row_.size() - 1 : 0;
        // Spilling: the band of each row, and per band the entries waiting to
        // be written and the file position (in entries) of the next one.
        std::vector<int32_t>                 row_band;
        std::vector<std::vector<SpillEntry>> pending;
        std::vector<int64_t>                 written;
        size_t                               flush_at = 0;
        auto write_out = [&](size_t b) {
            auto& q = pending[b];
            if (q.empty()) return true;
            const size_t bytes = q.size() * sizeof(SpillEntry);
            if (!write_at(spill_fd_, q.data(), bytes, written[b] * (int64_t)sizeof(SpillEntry))) {
                err = "cannot write the transposed " + gp + " (" +
                      std::to_string(nnz * (int64_t)sizeof(SpillEntry)) + " bytes) to " + temp_dir() + ": " +
                      std::strerror(errno) + " (set TMPDIR)";
                return false;
            }
            written[b] += (int64_t)q.size();
            q.clear();
            return true;
        };
        if (spill && ok) {
            spill_fd_ = open_scratch_file(&spill_path_);
            if (spill_fd_ < 0) {
                err = "cannot create a temporary file in " + temp_dir() + ": " + std::strerror(errno) +
                      " (set TMPDIR)";
                ok = false;
            }
            row_band.resize((size_t)R);
            pending.resize(nb);
            written.resize(nb);
            for (size_t b = 0; b < nb; ++b) {
                written[b] = csr_ptr_[(size_t)band_row_[b]];
                for (int64_t r = band_row_[b]; r < band_row_[b + 1]; ++r) row_band[(size_t)r] = (int32_t)b;
            }
            // 64 MiB of pending entries over all bands, 1 MiB a band at most.
            flush_at = std::clamp<size_t>((size_t{64} << 20) / sizeof(SpillEntry) / nb, 64, 65536);
        }
        std::vector<int64_t> fill;                     // in memory: next free slot per row
        if (ok && !spill) fill.assign(csr_ptr_.begin(), csr_ptr_.end() - 1);
        int64_t c = 0;
        for (int64_t k0 = 0; ok && k0 < nnz; k0 += kStep) {
            const int64_t len = std::min(kStep, nnz - k0);
            idx.resize((size_t)len); val.resize((size_t)len);
            ok = read_slice("indices", cptr[0] + k0, len, idx.data(), &err) &&
                 read_slice("data", cptr[0] + k0, len, val.data(), &err);
            for (int64_t k = 0; ok && k < len; ++k) {
                const int64_t at = cptr[0] + k0 + k;
                while (c < C && at >= cptr[(size_t)c + 1]) ++c;
                const int64_t r = idx[(size_t)k];
                // The counts of pass 1 size every slot: a row index that
                // differs on this read would write outside them.
                if (r < 0 || r >= R) { err = gp + ": row index out of range"; ok = false; break; }
                if (!spill) {
                    const int64_t pos = fill[(size_t)r]++;
                    if (pos >= csr_ptr_[(size_t)r + 1]) { err = gp + ": indices changed while read"; ok = false; break; }
                    csr_col_[(size_t)pos] = (int32_t)c;
                    csr_val_[(size_t)pos] = val[(size_t)k];
                    continue;
                }
                const size_t b = (size_t)row_band[(size_t)r];
                pending[b].push_back({(uint32_t)(r - band_row_[b]), (int32_t)c, val[(size_t)k]});
                if (pending[b].size() >= flush_at) ok = write_out(b);
            }
        }
        for (size_t b = 0; spill && ok && b < nb; ++b) {
            ok = write_out(b);
            if (ok && written[b] != csr_ptr_[(size_t)band_row_[b + 1]]) { err = gp + ": indices changed while read"; ok = false; }
        }
        if (!ok) {
            csr_ptr_.clear(); csr_col_.clear(); csr_val_.clear(); band_row_.clear();
            close_scratch_file(spill_fd_, spill_path_);
            spill_fd_ = -1;
            band_ = -1;
            return arrow::Status::IOError(err.empty() ? gp + ": cannot read" : err);
        }
        band_ = spill ? -1 : 0;
        band_base_ = 0;
        csr_built_ = true;
        return arrow::Status::OK();
    }

    // Make csr_col_ / csr_val_ hold row r's band: read its entries back from
    // the scratch file and place each in its row's slots, in the order
    // written (column order).
    arrow::Status load_band_of(int64_t r) {
        if (band_ >= 0 && r >= band_row_[(size_t)band_] && r < band_row_[(size_t)band_ + 1])
            return arrow::Status::OK();
        const size_t b = (size_t)(std::upper_bound(band_row_.begin(), band_row_.end(), r) - band_row_.begin()) - 1;
        const int64_t r0 = band_row_[b], r1 = band_row_[b + 1];
        const int64_t e0 = csr_ptr_[(size_t)r0], n = csr_ptr_[(size_t)r1] - e0;
        band_ = -1;
        csr_col_.assign((size_t)n, 0);
        csr_val_.assign((size_t)n, 0.0);
        std::vector<int64_t> fill((size_t)(r1 - r0));
        for (int64_t i = r0; i < r1; ++i) fill[(size_t)(i - r0)] = csr_ptr_[(size_t)i] - e0;
        constexpr int64_t kStep = (int64_t)1 << 20;
        std::vector<SpillEntry> buf;
        for (int64_t k0 = 0; k0 < n; k0 += kStep) {
            const int64_t len = std::min(kStep, n - k0);
            buf.resize((size_t)len);
            if (!read_at(spill_fd_, buf.data(), (size_t)len * sizeof(SpillEntry),
                         (e0 + k0) * (int64_t)sizeof(SpillEntry)))
                return arrow::Status::IOError("cannot read the transposed ", plan_.h5_path, " back from ",
                                              temp_dir(), ": ", std::strerror(errno));
            for (const SpillEntry& s : buf) {
                if ((int64_t)s.row >= r1 - r0) return arrow::Status::IOError("the transposed ", plan_.h5_path, " changed on disk");
                const int64_t pos = fill[s.row]++;
                if (pos >= csr_ptr_[(size_t)(r0 + s.row) + 1] - e0)
                    return arrow::Status::IOError("the transposed ", plan_.h5_path, " changed on disk");
                csr_col_[(size_t)pos] = s.col;
                csr_val_[(size_t)pos] = s.val;
            }
        }
        band_ = (int)b;
        band_base_ = e0;
        return arrow::Status::OK();
    }

public:
    ~H5MatrixStreamSource() override { close_scratch_file(spill_fd_, spill_path_); }
    static std::unique_ptr<TabularSource> from_plan(const StorePtr& file, const std::string& path,
                                                    Plan plan) {
        if (plan.cols <= 0 || plan.rows < 0) return nullptr;
        auto self = std::make_unique<H5MatrixStreamSource>();
        self->file_ = file; self->path_ = path;
        self->block_ = std::clamp<int64_t>((int64_t)4000000 / plan.cols, 1, 65536);
        arrow::FieldVector fields;
        if (!plan.row_header.empty()) fields.push_back(arrow::field(plan.row_header, arrow::utf8()));
        for (int64_t c = 0; c < plan.cols; ++c)
            fields.push_back(arrow::field(c < (int64_t)plan.col_names.size() ? plan.col_names[(size_t)c]
                                                                             : "col" + std::to_string(c),
                                          plan.ints ? int_type(plan.u64) : float_type(plan.f32)));
        self->schema_ = arrow::schema(fields);
        self->plan_ = std::move(plan);
        return self;
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { return plan_.rows; }
    int     num_chunks() const override { return (int)((plan_.rows + block_ - 1) / block_); }
    ChunkMeta chunk_meta(int i) const override {
        const int64_t r0 = (int64_t)i * block_;
        return {r0, std::min(block_, plan_.rows - r0)};
    }
    arrow::Status read_status() const override { return status_; }
    const std::string& path() const override { return path_; }
    std::string tab_label() const override { return plan_.label; }
    // Any block is computed on its own (a CSC matrix transposes once, on the
    // first read).
    bool random_access() const override { return true; }
    bool is_matrix_tab() const override { return true; }
    std::string footer() const override {
        return "Format: " + plan_.format + " " + plan_.label + "  |  Rows: " + std::to_string(plan_.rows) +
               "  |  Cols: " + std::to_string(plan_.cols) + (plan_.note.empty() ? "" : "  |  " + plan_.note);
    }

    const Plan& plan() const { return plan_; }
    int64_t block_rows() const { return block_; }

    // Block i's rows as a dense row-major n × k buffer (iv for integer plans,
    // dv otherwise) over the data columns `sel` (ascending, k = sel.size()):
    // cell (r, sel[j]) is at r * k + j. Only those columns are read (dense
    // hyperslabs of each run of adjacent columns) or kept (sparse entries).
    arrow::Status fill_block(int i, const std::vector<int64_t>& sel, std::vector<int64_t>& iv,
                             std::vector<double>& dv) {
        const int64_t r0 = (int64_t)i * block_;
        const int64_t n  = std::min(block_, plan_.rows - r0);
        const int64_t cols_ = plan_.cols;
        const int64_t k = (int64_t)sel.size();
        const bool ints_ = plan_.ints;
        const std::string& h5_path_ = plan_.h5_path;
        if (n <= 0) return arrow::Status::IndexError("chunk ", i, " out of range");
        (ints_ ? (void)iv.assign((size_t)(n * k), 0) : (void)dv.assign((size_t)(n * k), 0.0));
        if (k == 0) return arrow::Status::OK();
        auto fail = [&](const std::string& why) {
            status_ = arrow::Status::IOError(why);
            return status_;
        };
        // A sparse entry's column → its slot in sel (-1: not read).
        auto slots = [&] {
            std::vector<int32_t> pos((size_t)cols_, -1);
            for (int64_t j = 0; j < k; ++j) pos[(size_t)sel[(size_t)j]] = (int32_t)j;
            return pos;
        };
        if (plan_.layout == Layout::Csc) {
            if (!csr_built_) {
                auto st = build_csr_from_csc();
                if (!st.ok()) return fail(st.message());
            }
            const auto pos = slots();
            for (int64_t r = 0; r < n; ++r) {
                if (auto st = load_band_of(r0 + r); !st.ok()) return fail(st.message());
                for (int64_t e = csr_ptr_[(size_t)(r0 + r)] - band_base_; e < csr_ptr_[(size_t)(r0 + r) + 1] - band_base_; ++e)
                    if (const int32_t j = pos[(size_t)csr_col_[(size_t)e]]; j >= 0)
                        dv[(size_t)(r * k + j)] += csr_val_[(size_t)e];
            }
        } else if (plan_.layout != Layout::Csr) {
            // Dense: each run of adjacent selected columns is one hyperslab.
            // DenseT stores the columns as rows: a run reads stored rows
            // sel[a]..sel[a]+len of stored columns r0..r0+n, a len × n buffer.
            const bool tr = plan_.layout == Layout::DenseT;
            if (file_->kind(h5_path_) != NodeKind::Array) return fail("cannot open " + h5_path_);
            std::vector<int64_t> ib;
            std::vector<double>  db;
            for (int64_t a = 0; a < k;) {
                int64_t len = 1;
                while (a + len < k && sel[(size_t)(a + len)] == sel[(size_t)a] + len) ++len;
                (ints_ ? ib.resize((size_t)(n * len)) : db.resize((size_t)(n * len)));
                const int64_t c0 = sel[(size_t)a];
                auto st = tr ? (ints_ ? file_->read_block_i64(h5_path_, c0, len, r0, n, ib.data())
                                      : file_->read_block_f64(h5_path_, c0, len, r0, n, db.data()))
                             : (ints_ ? file_->read_block_i64(h5_path_, r0, n, c0, len, ib.data())
                                      : file_->read_block_f64(h5_path_, r0, n, c0, len, db.data()));
                if (!st.ok()) return fail(st.message());
                for (int64_t r = 0; r < n; ++r)
                    for (int64_t g = 0; g < len; ++g) {
                        const size_t from = (size_t)(tr ? g * n + r : r * len + g);
                        const size_t to   = (size_t)(r * k + a + g);
                        if (ints_) iv[to] = ib[from]; else dv[to] = db[from];
                    }
                a += len;
            }
        } else {
            if (file_->kind(h5_path_) != NodeKind::Group) return fail("cannot open " + h5_path_);
            std::string err;
            std::vector<int64_t> ip((size_t)n + 1);
            if (!read_slice("indptr", r0, n + 1, ip.data(), &err)) return fail("cannot read indptr of " + h5_path_);
            const int64_t a = ip[0], len = ip[(size_t)n] - a;
            if (len < 0) return fail("indptr of " + h5_path_ + " decreases");
            std::vector<int64_t> idx((size_t)len);
            std::vector<double>  dval;
            std::vector<int64_t> ival;
            (ints_ ? ival.resize((size_t)len) : dval.resize((size_t)len));
            const bool ok = read_slice("indices", a, len, idx.data(), &err) &&
                            (ints_ ? read_slice("data", a, len, ival.data(), &err)
                                   : read_slice("data", a, len, dval.data(), &err));
            if (!ok) return fail("cannot read data / indices of " + h5_path_);
            const auto pos = slots();
            for (int64_t r = 0; r < n; ++r)
                for (int64_t e = ip[(size_t)r] - a; e < ip[(size_t)r + 1] - a; ++e) {
                    const int64_t c = idx[(size_t)e];
                    if (c < 0 || c >= cols_) return fail("column index out of range in " + h5_path_);
                    const int32_t j = pos[(size_t)c];
                    if (j < 0) continue;
                    if (ints_) iv[(size_t)(r * k + j)] =
                        (int64_t)((uint64_t)iv[(size_t)(r * k + j)] + (uint64_t)ival[(size_t)e]);
                    else dv[(size_t)(r * k + j)] += dval[(size_t)e];
                }
        }
        return arrow::Status::OK();
    }
    std::vector<int64_t> all_columns() const {
        std::vector<int64_t> sel((size_t)plan_.cols);
        for (int64_t c = 0; c < plan_.cols; ++c) sel[(size_t)c] = c;
        return sel;
    }

    // --matrix long: the entries of block i as (row, column, value) in row
    // order — every stored entry of a sparse matrix, every non-zero cell of a
    // dense one.
    struct Entries {
        std::vector<int64_t> row;
        std::vector<int64_t> col;
        std::vector<int64_t> iv;
        std::vector<double>  dv;
    };
    arrow::Status entries(int i, Entries* e) {
        e->row.clear(); e->col.clear(); e->iv.clear(); e->dv.clear();
        const int64_t r0 = (int64_t)i * block_;
        const int64_t n  = std::min(block_, plan_.rows - r0);
        if (n <= 0) return arrow::Status::IndexError("chunk ", i, " out of range");
        if (plan_.layout == Layout::Csc) {
            if (!csr_built_) ARROW_RETURN_NOT_OK(build_csr_from_csc());
            for (int64_t r = r0; r < r0 + n; ++r) {
                ARROW_RETURN_NOT_OK(load_band_of(r));
                for (int64_t k = csr_ptr_[(size_t)r] - band_base_; k < csr_ptr_[(size_t)r + 1] - band_base_; ++k) {
                    e->row.push_back(r); e->col.push_back(csr_col_[(size_t)k]);
                    e->dv.push_back(csr_val_[(size_t)k]);
                }
            }
            return arrow::Status::OK();
        }
        if (plan_.layout == Layout::Csr) {
            if (file_->kind(plan_.h5_path) != NodeKind::Group)
                return arrow::Status::IOError("cannot open ", plan_.h5_path);
            std::string err;
            std::vector<int64_t> ip((size_t)n + 1);
            bool ok = read_slice("indptr", r0, n + 1, ip.data(), &err);
            const int64_t a = ok ? ip[0] : 0, len = ok ? ip[(size_t)n] - a : 0;
            if (ok && len < 0) { err = plan_.h5_path + "/indptr decreases"; ok = false; }
            if (ok) {
                e->col.resize((size_t)len);
                ok = read_slice("indices", a, len, e->col.data(), &err);
                if (ok && plan_.ints) { e->iv.resize((size_t)len); ok = read_slice("data", a, len, e->iv.data(), &err); }
                else if (ok)          { e->dv.resize((size_t)len); ok = read_slice("data", a, len, e->dv.data(), &err); }
            }
            if (!ok) return arrow::Status::IOError(err.empty() ? plan_.h5_path + ": cannot read" : err);
            e->row.resize((size_t)len);
            for (int64_t r = 0; r < n; ++r) {
                if (ip[(size_t)r + 1] < ip[(size_t)r]) return arrow::Status::IOError(plan_.h5_path, "/indptr decreases");
                for (int64_t k = ip[(size_t)r] - a; k < ip[(size_t)r + 1] - a; ++k) e->row[(size_t)k] = r0 + r;
            }
            for (int64_t c : e->col)
                if (c < 0 || c >= plan_.cols) return arrow::Status::IOError("column index out of range in ", plan_.h5_path);
            return arrow::Status::OK();
        }
        std::vector<int64_t> iv;
        std::vector<double>  dv;
        ARROW_RETURN_NOT_OK(fill_block(i, all_columns(), iv, dv));
        const int64_t C = plan_.cols;
        for (int64_t r = 0; r < n; ++r)
            for (int64_t c = 0; c < C; ++c) {
                const size_t k = (size_t)(r * C + c);
                if (plan_.ints ? iv[k] == 0 : dv[k] == 0.0) continue;
                e->row.push_back(r0 + r); e->col.push_back(c);
                if (plan_.ints) e->iv.push_back(iv[k]); else e->dv.push_back(dv[k]);
            }
        return arrow::Status::OK();
    }

    // Stored entries per block, when they are known without reading values
    // (sparse layouts); false for a dense matrix.
    bool block_counts(std::vector<int64_t>* counts) {
        counts->clear();
        const int nb = num_chunks();
        if (plan_.layout == Layout::Csc) {
            if (!csr_built_ && !build_csr_from_csc().ok()) return false;
            for (int b = 0; b < nb; ++b) {
                const int64_t r0 = (int64_t)b * block_, r1 = std::min(plan_.rows, r0 + block_);
                counts->push_back(csr_ptr_[(size_t)r1] - csr_ptr_[(size_t)r0]);
            }
            return true;
        }
        if (plan_.layout != Layout::Csr) return false;
        std::vector<int64_t> ip((size_t)plan_.rows + 1);
        std::string err;
        if (!read_slice("indptr", 0, plan_.rows + 1, ip.data(), &err)) return false;
        for (int b = 0; b < nb; ++b) {
            const int64_t r0 = (int64_t)b * block_, r1 = std::min(plan_.rows, r0 + block_);
            if (ip[(size_t)r1] < ip[(size_t)r0]) return false;
            counts->push_back(ip[(size_t)r1] - ip[(size_t)r0]);
        }
        return true;
    }

    arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                             std::shared_ptr<arrow::Table>* out) override {
        const int64_t r0 = (int64_t)i * block_;
        const int64_t n  = std::min(block_, plan_.rows - r0);
        const bool ints_ = plan_.ints;
        if (n <= 0) return arrow::Status::IndexError("chunk ", i, " out of range");
        const auto& row_labels_ = plan_.row_labels;
        const int label = plan_.row_header.empty() ? 0 : 1;
        // Only the requested data columns are read.
        std::vector<int64_t> sel;
        for (int ci : col_indices) {
            if (ci < 0 || ci >= schema_->num_fields()) return arrow::Status::IndexError("column ", ci);
            if (ci >= label) sel.push_back(ci - label);
        }
        std::sort(sel.begin(), sel.end());
        sel.erase(std::unique(sel.begin(), sel.end()), sel.end());
        const int64_t cols_ = (int64_t)sel.size();
        std::vector<double>  dv;
        std::vector<int64_t> iv;
        if (auto st = fill_block(i, sel, iv, dv); !st.ok()) {
            if (status_.ok()) status_ = st;
            return st;
        }
        auto slot = [&](int ci) {
            return std::lower_bound(sel.begin(), sel.end(), (int64_t)(ci - label)) - sel.begin();
        };
        arrow::FieldVector fields;
        std::vector<std::shared_ptr<arrow::Array>> cols;
        for (int ci : col_indices) {
            fields.push_back(schema_->field(ci));
            std::shared_ptr<arrow::Array> arr;
            if (label && ci == 0) {
                arrow::StringBuilder b;
                for (int64_t r = 0; r < n; ++r)
                    (void)(r0 + r < (int64_t)row_labels_.size() ? b.Append(row_labels_[(size_t)(r0 + r)]) : b.AppendNull());
                ARROW_RETURN_NOT_OK(b.Finish(&arr));
            } else if (ints_) {
                const int64_t col = slot(ci);
                ARROW_ASSIGN_OR_RAISE(arr, int_column(n, plan_.u64, [&](int64_t r) {
                    return iv[(size_t)(r * cols_ + col)]; }));
            } else {
                const int64_t col = slot(ci);
                arr = float_column(n, plan_.f32, [&](int64_t r) { return dv[(size_t)(r * cols_ + col)]; });
            }
            cols.push_back(std::move(arr));
        }
        *out = arrow::Table::Make(arrow::schema(fields), cols, n);
        return arrow::Status::OK();
    }
};


// ── --matrix long: one row per matrix entry ─────────────────────────────────
//
// The whole matrix (not a preview) as (row label, column label, value) rows,
// built block by block from an H5MatrixStreamSource: every stored entry of a
// sparse matrix, every non-zero cell of a dense one. Labels are dictionary
// columns over the full label lists (one copy, any number of rows); a matrix
// without labels gets integer indexes. A sparse matrix knows its entries per
// block from indptr, so all chunks are addressable at once; a dense one is
// read forward, a block at a time, until its zeros have been skipped. The
// per-block counts are taken on the first read, not when the tab is listed:
// for a CSC matrix they need the whole matrix transposed.
class H5LongMatrixSource : public TabularSource {
    using Stream = H5MatrixStreamSource;
    std::unique_ptr<Stream>          wide_;
    std::string                      label_;
    std::shared_ptr<arrow::Schema>   schema_;
    std::shared_ptr<arrow::Array>    row_dict_, col_dict_;   // null: indexes
    mutable std::vector<int64_t>     first_;                  // per known block
    mutable std::vector<int64_t>     count_;
    mutable bool                     all_known_ = false;
    mutable bool                     counted_ = false;        // count_blocks ran
    int                              cached_block_ = -1;
    Stream::Entries                  cached_;
    mutable arrow::Status            status_;

    static std::shared_ptr<arrow::Array> strings(const std::vector<std::string>& v) {
        arrow::StringBuilder b;
        for (const auto& x : v) (void)b.Append(x);
        std::shared_ptr<arrow::Array> a;
        (void)b.Finish(&a);
        return a;
    }
    // A sparse matrix: every block's entry count, from indptr (CSR) or the
    // transposed matrix (CSC). A dense one stays unknown (ensure counts it).
    void count_blocks() const {
        if (counted_) return;
        counted_ = true;
        std::vector<int64_t> counts;
        if (!wide_->block_counts(&counts)) return;
        int64_t at = 0;
        for (int64_t c : counts) { first_.push_back(at); count_.push_back(c); at += c; }
        all_known_ = true;
    }
    arrow::Status load(int b) {
        if (b == cached_block_) return arrow::Status::OK();
        auto st = wide_->entries(b, &cached_);
        if (!st.ok()) { if (status_.ok()) status_ = st; cached_block_ = -1; return st; }
        cached_block_ = b;
        return arrow::Status::OK();
    }

public:
    static std::unique_ptr<TabularSource> make(std::unique_ptr<TabularSource> wide_src) {
        auto* w = dynamic_cast<Stream*>(wide_src.get());
        if (!w) return nullptr;
        auto self = std::make_unique<H5LongMatrixSource>();
        self->wide_.reset(static_cast<Stream*>(wide_src.release()));
        const auto& p = self->wide_->plan();
        std::string lbl = p.label;
        if (auto at = lbl.find(" (preview)"); at != std::string::npos) lbl.erase(at);
        const std::string tag = " (long)";
        if (lbl.size() < tag.size() || lbl.compare(lbl.size() - tag.size(), tag.size(), tag) != 0)
            lbl += tag;
        self->label_ = lbl;
        const bool rl = !p.row_labels.empty() && (int64_t)p.row_labels.size() == p.rows &&
                        p.rows < INT32_MAX;
        const bool cl = !p.col_names.empty() && (int64_t)p.col_names.size() == p.cols &&
                        p.cols < INT32_MAX;
        if (rl) self->row_dict_ = strings(p.row_labels);
        if (cl) self->col_dict_ = strings(p.col_names);
        auto label_type = arrow::dictionary(arrow::int32(), arrow::utf8());
        std::string rname = p.long_row, cname = p.long_col, vname = "value";
        if (cname == rname) cname += "_col";
        self->schema_ = arrow::schema({
            arrow::field(rname, rl ? label_type : arrow::int64()),
            arrow::field(cname, cl ? label_type : arrow::int64()),
            arrow::field(vname, p.ints ? int_type(p.u64) : float_type(p.f32))});
        return self;
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override {
        count_blocks();
        if (!all_known_) return -1;
        return first_.empty() ? 0 : first_.back() + count_.back();
    }
    int  num_chunks() const override { count_blocks(); return (int)count_.size(); }
    ChunkMeta chunk_meta(int i) const override {
        count_blocks();
        if (i < 0 || i >= (int)count_.size()) return {total_rows() < 0 ? 0 : total_rows(), 0};
        return {first_[(size_t)i], count_[(size_t)i]};
    }
    // A dense matrix: read blocks forward until block i's size is known.
    void ensure(int i) override {
        count_blocks();
        while (!all_known_ && (int)count_.size() <= i) {
            const int b = (int)count_.size();
            if (b >= wide_->num_chunks()) { all_known_ = true; break; }
            if (!load(b).ok()) { all_known_ = true; break; }
            const int64_t at = first_.empty() ? 0 : first_.back() + count_.back();
            first_.push_back(at);
            count_.push_back((int64_t)cached_.row.size());
        }
    }
    arrow::Status read_status() const override {
        return status_.ok() ? wide_->read_status() : status_;
    }
    arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                             std::shared_ptr<arrow::Table>* out) override {
        ensure(i);
        if (i < 0 || i >= (int)count_.size())
            return arrow::Status::IndexError("chunk ", i, " out of range");
        ARROW_RETURN_NOT_OK(load(i));
        const auto& e = cached_;
        const int64_t n = (int64_t)e.row.size();
        auto labels = [&](const std::vector<int64_t>& idx, const std::shared_ptr<arrow::Array>& dict,
                          std::shared_ptr<arrow::Array>* arr) -> arrow::Status {
            if (!dict) {
                arrow::Int64Builder b;
                ARROW_RETURN_NOT_OK(b.AppendValues(idx));
                return b.Finish(arr);
            }
            arrow::Int32Builder b;
            ARROW_RETURN_NOT_OK(b.Reserve(n));
            for (int64_t v : idx) b.UnsafeAppend((int32_t)v);
            std::shared_ptr<arrow::Array> ix;
            ARROW_RETURN_NOT_OK(b.Finish(&ix));
            ARROW_ASSIGN_OR_RAISE(*arr, arrow::DictionaryArray::FromArrays(
                arrow::dictionary(arrow::int32(), arrow::utf8()), ix, dict));
            return arrow::Status::OK();
        };
        arrow::FieldVector fields;
        std::vector<std::shared_ptr<arrow::Array>> cols;
        for (int c : col_indices) {
            std::shared_ptr<arrow::Array> arr;
            if (c == 0) ARROW_RETURN_NOT_OK(labels(e.row, row_dict_, &arr));
            else if (c == 1) ARROW_RETURN_NOT_OK(labels(e.col, col_dict_, &arr));
            else if (wide_->plan().ints) {
                ARROW_ASSIGN_OR_RAISE(arr, int_column((int64_t)e.iv.size(), wide_->plan().u64,
                                                      [&](int64_t k) { return e.iv[(size_t)k]; }));
            } else {
                arr = float_column((int64_t)e.dv.size(), wide_->plan().f32,
                                   [&](int64_t k) { return e.dv[(size_t)k]; });
            }
            fields.push_back(schema_->field(c));
            cols.push_back(std::move(arr));
        }
        *out = arrow::Table::Make(arrow::schema(fields), cols, n);
        return arrow::Status::OK();
    }
    const std::string& path() const override { return wide_->path(); }
    std::string tab_label() const override { return label_; }
    bool is_matrix_tab() const override { return true; }
    std::string footer() const override {
        const auto& p = wide_->plan();
        std::string f = "Format: " + p.format + " " + label_ + "  |  " + std::to_string(p.rows) +
                        " \xc3\x97 " + std::to_string(p.cols) + " matrix, one row per " +
                        (p.layout == Stream::Layout::Csr || p.layout == Stream::Layout::Csc
                             ? "stored entry" : "non-zero cell");
        count_blocks();
        if (all_known_) f += "  |  Rows: " + std::to_string(total_rows());
        return f;
    }
};

// ── Scanners — decide which tabs to emit ────────────────────────────────────

static std::vector<OpenSpec> scan_generic(const Store& store) {
    std::vector<OpenSpec> specs;
    // Tab 0 = hierarchy.
    specs.push_back({OpenSpec::Kind::Hierarchy, "/", "hierarchy", ""});
    // For each 1-D or 2-D dataset, add a tab.
    int n_dsets = 0;
    for (const HierarchyRow& r : store.hierarchy()) {
        if (n_dsets > 32) break;                 // cap to keep tab count sane
        if (r.kind != "Dataset") continue;        // (a Zarr store's root can be an array)
        std::vector<hsize_t> dims;
        for (int64_t x : r.dims) dims.push_back((hsize_t)x);
        if (r.dims.size() == 1) {
            specs.push_back({OpenSpec::Kind::Dataset1D, r.path, r.path, shape_to_string(dims)});
            ++n_dsets;
        } else if (r.dims.size() == 2) {
            // Any width: the 2-D reader previews the first 1000 rows and 200
            // columns and says so in the footer. Wider datasets used to get no
            // tab at all, which hid e.g. a Loom file's expression matrix.
            specs.push_back({OpenSpec::Kind::Dataset2D, r.path, r.path, shape_to_string(dims)});
            ++n_dsets;
        }
    }
    return specs;
}

// One summary line profiling an AnnData matrix (X, a layer, raw/X): its dtype,
// how much of it is stored (sparse) and a sample of its values — the max and
// whether they are whole numbers — so raw counts can be told from normalised or
// log values without opening the matrix. The sample is the first 100,000
// stored values (sparse data) or the leading rows (dense); the line says so.
// "" when `path` is not a 2-D dataset or a CSR / CSC group.
static std::string matrix_profile(const Store& store, const std::string& path) {
    constexpr int64_t kSample = 100000;
    int64_t rows = 0, cols = 0, stored = -1;
    bool sparse = false;
    std::string d;                                 // the array sampled
    if (store.kind(path) == NodeKind::Group) {
        const std::string enc = store.attr_string(path, "encoding-type");
        if (enc == "csr_matrix" || enc == "csc_matrix") {
            int64_t shape[2] = {0, 0};
            read_shape2(store, path, shape);
            rows = shape[0]; cols = shape[1];
            if (store.kind(path + "/data") == NodeKind::Array) d = path + "/data";
            sparse = true;
        }
        if (d.empty()) return "";
        stored = h5_len_1d(store, d);
    } else {
        auto ai = store.info(path);
        if (!ai) return "";
        if (ai->shape.size() != 2) return "";
        d = path;
        rows = ai->shape[0]; cols = ai->shape[1];
    }
    auto ai = store.info(d);
    if (!ai) return "";
    const std::string dtype = ai->dtype;
    const VClass cls = ai->cls;
    if (cls != VClass::Int && cls != VClass::Float) return dtype;

    // The sample: a leading run of stored values (sparse) or leading rows.
    std::vector<double> v;
    std::string err;
    arrow::Status st;
    if (sparse) {
        const int64_t count = std::max<int64_t>(0, std::min(stored, kSample));
        v.resize((size_t)count);
        if (count) st = store.read_f64(d, 0, count, v.data());
    } else if (rows > 0 && cols > 0) {
        const int64_t sc = std::min(cols, kSample);
        const int64_t sr = std::max<int64_t>(1, std::min(rows, kSample / sc));
        v.resize((size_t)(sr * sc));
        st = store.read_block_f64(d, 0, sr, 0, sc, v.data());
    }
    if (!st.ok()) { note_read_error(st); err = st.message(); }

    auto num = [](double x) { char b[32]; std::snprintf(b, sizeof b, "%g", x); return std::string(b); };
    auto pct = [](double x) { char b[32]; std::snprintf(b, sizeof b, "%.3g%%", x); return std::string(b); };
    std::string out = dtype;
    const double cells = (double)rows * (double)cols;
    if (sparse) {
        out += "  |  " + std::to_string(stored) + " stored of " + std::to_string(rows) +
               " \xc3\x97 " + std::to_string(cols);
        if (cells > 0) out += " (" + pct(100.0 * (double)stored / cells) + ")";
    } else {
        out += "  |  dense " + std::to_string(rows) + " \xc3\x97 " + std::to_string(cols);
    }
    if (!err.empty()) return out + "  |  sample unreadable: " + err;
    if (v.empty()) return out;

    double mx = v[0], mn = v[0], example = 0;
    bool whole = true;
    int64_t zeros = 0;
    for (double x : v) {
        mx = std::max(mx, x);
        mn = std::min(mn, x);
        if (x == 0) ++zeros;
        if (whole && (!std::isfinite(x) || x != std::floor(x))) { whole = false; example = x; }
    }
    const int64_t total = sparse ? stored : rows * cols;
    out += "  |  " + std::string((int64_t)v.size() == total ? "all " : "first ") +
           std::to_string(v.size()) + " values: max " + num(mx);
    if (!sparse) out += ", " + pct(100.0 * (double)zeros / (double)v.size()) + " zero";
    if (mx == 0 && mn == 0)
        out += ", all zero";
    else if (cls == VClass::Int)
        out += ", integer dtype";
    else if (whole && mn >= 0)
        out += ", all non-negative whole numbers (looks like raw counts)";
    else if (whole)
        out += ", all whole numbers";
    else
        out += ", not whole numbers (e.g. " + num(example) + ")";
    return out;
}

// ── Storage layout of an AnnData matrix (summary tab) ───────────────────────
//
// How a matrix is laid out in the file — encoding, chunking, compression,
// bytes on disk — read from HDF5 metadata alone (no array data), so it costs
// milliseconds even on a network mount. Chunking decides what a row slice
// costs: HDF5 decompresses whole chunks, so a slice of a sparse matrix reads
// at least one full chunk of `data` and of `indices`.

static std::string h5_size_label(double bytes) {
    char buf[32];
    if      (bytes < 1024)               std::snprintf(buf, sizeof buf, "%.0f B", bytes);
    else if (bytes < 1024.0 * 1024)      std::snprintf(buf, sizeof buf, "%.1f KiB", bytes / 1024);
    else if (bytes < 1024.0 * 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f MiB", bytes / (1024.0 * 1024));
    else                                 std::snprintf(buf, sizeof buf, "%.2f GiB", bytes / (1024.0 * 1024 * 1024));
    return buf;
}

static std::string h5_count_label(int64_t n) { return digits_with_sep(std::to_string(n)); }

// The filter pipeline of a dataset: "gzip 4 + shuffle", "lzf", "none", …
static std::string h5_filters_label(hid_t dcpl) {
    std::string out;
    const int nf = H5Pget_nfilters(dcpl);
    for (int i = 0; i < nf; ++i) {
        unsigned flags = 0, cfg = 0;
        size_t nelm = 8;
        unsigned cd[8] = {0};
        char name[64] = {0};
        const H5Z_filter_t id = H5Pget_filter2(dcpl, (unsigned)i, &flags, &nelm, cd,
                                               sizeof name, name, &cfg);
        std::string f;
        switch (id) {
            case H5Z_FILTER_DEFLATE:     f = "gzip " + std::to_string(nelm ? cd[0] : 0); break;
            case H5Z_FILTER_SHUFFLE:     f = "shuffle"; break;
            case H5Z_FILTER_FLETCHER32:  f = "fletcher32"; break;
            case H5Z_FILTER_SZIP:        f = "szip"; break;
            case H5Z_FILTER_NBIT:        f = "nbit"; break;
            case H5Z_FILTER_SCALEOFFSET: f = "scaleoffset"; break;
            case 32000: f = "lzf"; break;
            case 32001: f = "blosc"; break;
            case 32004: f = "lz4"; break;
            case 32008: f = "bitshuffle"; break;
            case 32015: f = "zstd"; break;
            default:    f = name[0] ? std::string(name) : "filter " + std::to_string(id); break;
        }
        out += (out.empty() ? "" : " + ") + f;
    }
    return out.empty() ? "no compression" : out;
}

std::optional<StorageInfo> Hdf5Store::storage(const std::string& path) const {
    hid_t d = H5Dopen2(fid_, path.c_str(), H5P_DEFAULT);
    if (d < 0) return std::nullopt;
    StorageInfo out;
    hid_t t = H5Dget_type(d), sp = H5Dget_space(d), dcpl = H5Dget_create_plist(d);
    out.dtype = dtype_to_string(t);
    out.itemsize = H5Tget_size(t);
    out.n = (int64_t)H5Sget_simple_extent_npoints(sp);
    const int rank = H5Sget_simple_extent_ndims(sp);
    if (H5Pget_layout(dcpl) == H5D_CHUNKED && rank > 0) {
        out.chunked = true;
        std::vector<hsize_t> ch((size_t)rank, 0);
        H5Pget_chunk(dcpl, rank, ch.data());
        out.chunk_elems = 1;
        for (auto c : ch) { out.chunk.push_back((int64_t)c); out.chunk_elems *= (int64_t)c; }
    }
    out.filters = h5_filters_label(dcpl);
    // H5Dget_storage_size on a chunked dataset reads its whole chunk index:
    // one B-tree node per 64 chunks, scattered through the file (512 reads
    // for an AnnData X of 2 × 16,384 chunks; 6 s on an NFS share whose
    // server reads them from disk). An unfiltered chunk occupies exactly
    // chunk_elems × itemsize bytes, edge chunks included, so without filters
    // the size follows from the shape: every chunk written, as the AnnData
    // writers do. Compressed chunks vary in size and are summed.
    if (out.chunked && H5Pget_nfilters(dcpl) == 0) {
        std::vector<hsize_t> dims((size_t)rank, 0);
        H5Sget_simple_extent_dims(sp, dims.data(), nullptr);
        uint64_t nchunks = 1;
        for (int i = 0; i < rank; ++i)
            nchunks *= out.chunk[(size_t)i] > 0
                ? (dims[(size_t)i] + (uint64_t)out.chunk[(size_t)i] - 1) / (uint64_t)out.chunk[(size_t)i]
                : 0;
        out.stored = nchunks * (uint64_t)out.chunk_elems * (uint64_t)out.itemsize;
    } else {
        out.stored = H5Dget_storage_size(d);
    }
    H5Pclose(dcpl); H5Sclose(sp); H5Tclose(t); H5Dclose(d);
    return out;
}

static std::string h5_layout_label(const StorageInfo& l) {
    std::string s = l.dtype + "  |  ";
    if (l.chunked) {
        std::string dims;
        for (size_t i = 0; i < l.chunk.size(); ++i)
            dims += (i ? " \xc3\x97 " : "") + h5_count_label(l.chunk[i]);
        s += "chunks of " + dims + " (" +
             h5_size_label((double)l.chunk_elems * (double)l.itemsize) + ")";
    } else {
        s += "contiguous";
    }
    s += "  |  " + l.filters + "  |  " + h5_size_label((double)l.stored) + " on disk";
    return s;
}

// The last element of a 1-D integer array (a sparse matrix's indptr[-1],
// its stored-value count); -1 when unreadable.
static int64_t h5_last_int(const Store& store, const std::string& path) {
    const int64_t n = h5_len_1d(store, path);
    if (n <= 0) return -1;
    int64_t v = -1;
    if (!store.read_i64(path, n - 1, 1, &v).ok()) return -1;
    return v;
}

// Summary rows for the matrix at `path` (X, raw/X, layers/<name>), labelled
// `label`: encoding, stored values, bytes on disk, and each component's
// chunking and compression. For a sparse matrix, also how many rows one
// chunk of `data` spans — flagged when a chunk is over 64 MiB, since every
// row slice then decompresses at least that much of `data` and of `indices`.
template <typename Add>
static void matrix_storage_rows(const Store& store, const std::string& path, const std::string& label,
                                Add&& add) {
    const NodeKind k = store.kind(path);
    if (k == NodeKind::Missing) return;
    if (k == NodeKind::Group) {
        const std::string enc = store.attr_string(path, "encoding-type");
        if (enc != "csr_matrix" && enc != "csc_matrix") return;
        const std::string ver = store.attr_string(path, "encoding-version");
        int64_t shape[2] = {0, 0};
        read_shape2(store, path, shape);
        const bool csr = enc == "csr_matrix";
        const int64_t major = csr ? shape[0] : shape[1];
        const int64_t nnz = h5_last_int(store, path + "/indptr");
        StorageInfo parts[3];
        const char* names[3] = {"data", "indices", "indptr"};
        uint64_t stored = 0;
        double raw = 0;
        for (int i = 0; i < 3; ++i)
            if (auto si = store.storage(path + "/" + names[i])) {
                parts[i] = *si;
                stored += parts[i].stored;
                raw += (double)parts[i].n * (double)parts[i].itemsize;
            }
        std::string s = enc + (ver.empty() ? "" : " " + ver);
        if (nnz >= 0) {
            s += "  |  " + h5_count_label(nnz) + " stored values";
            if (major > 0) {
                char per[64];
                std::snprintf(per, sizeof per, " (%s per %s)",
                              h5_count_label((int64_t)std::llround((double)nnz / (double)major)).c_str(),
                              csr ? "row" : "column");
                s += per;
            }
        }
        s += "  |  " + h5_size_label((double)stored) + " on disk";
        if (stored > 0) {
            char r[48];
            std::snprintf(r, sizeof r, " for %s raw (%.1f\xc3\x97)", h5_size_label(raw).c_str(),
                          raw / (double)stored);
            s += r;
        }
        add(label + " storage", s);
        for (int i = 0; i < 3; ++i)
            if (!parts[i].dtype.empty()) add(label + "/" + names[i], h5_layout_label(parts[i]));
        const StorageInfo& data = parts[0];
        const StorageInfo& idx = parts[1];
        if (nnz > 0 && major > 0 && data.chunked && data.chunk_elems > 0) {
            const double per_major = (double)nnz / (double)major;
            const double chunk_bytes = (double)data.chunk_elems * (double)data.itemsize;
            const double idx_bytes = idx.chunked ? (double)idx.chunk_elems * (double)idx.itemsize
                                                 : (double)idx.n * (double)idx.itemsize;
            std::string note = "one data chunk \xe2\x89\x88 " +
                h5_count_label((int64_t)std::llround((double)data.chunk_elems / per_major)) +
                (csr ? " rows" : " columns") + "; a slice decompresses at least " +
                h5_size_label(chunk_bytes) + " of data and " + h5_size_label(idx_bytes) +
                " of indices";
            if (chunk_bytes > 64.0 * 1024 * 1024) note += "  (large chunks)";
            add(label + (csr ? " row slice" : " column slice"), note);
        }
        return;
    }
    // Dense: one dataset.
    if (auto si = store.storage(path)) add(label + " storage", "dense " + h5_layout_label(*si));
}

static std::string expand_summary_rows(const Store& store, const std::string& text) {
    if (text.find(kSummaryDefer) == std::string::npos) return text;
    std::string out;
    auto add = [&](const std::string& k, const std::string& v) {
        out += k; out += '\t'; out += v; out += '\n';
    };
    std::stringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        if (line.rfind(kSummaryDefer, 0) != 0) { out += line; out += '\n'; continue; }
        const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        if (t1 == std::string::npos || t2 == std::string::npos) continue;
        const std::string op = line.substr(1, t1 - 1);
        const std::string path = line.substr(t1 + 1, t2 - t1 - 1);
        const std::string label = line.substr(t2 + 1);
        // A matrix that cannot be read shows that in its profile row; it must
        // not fail the summary tab (build_table fails a tab on any read error).
        std::string pending;
        pending.swap(t_h5_read_error);
        if (op == "profile") {
            if (std::string pr = matrix_profile(store, path); !pr.empty()) add(label, pr);
        } else if (op == "storage") {
            matrix_storage_rows(store, path, label, add);
        }
        t_h5_read_error.swap(pending);
    }
    return out;
}

// The summary tab's `about` column: what a row's key holds, in a few words.
// The keys are the file's own names (AnnData's obsm / obsp / uns, Loom's
// row_attrs, Cell Ranger's attributes), which users type in code, so they are
// kept and explained here. `format` is the summary's first value (AnnData,
// MuData, Loom or 10x Genomics …); an unknown key gets "".
static std::string summary_about(const std::string& key, const std::string& format) {
    auto ends = [&](const char* suffix) {
        const size_t n = std::strlen(suffix);
        return key.size() >= n && key.compare(key.size() - n, n, suffix) == 0;
    };
    // A matrix's values row first: "X profile" is not "X".
    if (ends(" profile"))
        return "value type, how many values are stored, their range; "
               "whether they look like raw counts";
    if (key == "format") return "file format";
    if (key == "root-encoding") return "anndata's on-disk encoding of the root group";
    if (format == "MuData") {
        if (key == "modalities") return "the AnnData objects inside, one per assay (rna, atac, prot, …)";
        if (key == "obs") return "cell annotations shared by the modalities";
        if (key == "var") return "the features of every modality, with their annotations";
        if (ends(":X")) return "that modality's main matrix: cells × features";
        return "";
    }
    if (format == "Loom") {
        if (key == "spec version") return "version of the Loom specification";
        if (key == "matrix") return "main matrix, stored genes × cells";
        if (key == "layers") return "other matrices of the main matrix's shape (spliced, unspliced, …)";
        if (key == "row_attrs") return "per-gene annotations";
        if (key == "col_attrs") return "per-cell annotations";
        if (key == "row_graphs") return "gene × gene graphs";
        if (key == "col_graphs") return "cell × cell graphs (e.g. kNN)";
        return "";
    }
    if (format.rfind("10x Genomics", 0) == 0) {
        if (key == "filetype") return "Cell Ranger file type";
        if (key == "version") return "version of the Cell Ranger HDF5 layout";
        if (key == "software_version") return "the Cell Ranger release that wrote the file";
        if (key == "chemistry_description") return "library chemistry";
        if (key.rfind("matrix", 0) == 0) return "count matrix: cells (barcodes) × features";
        if (key.rfind("feature_type: ", 0) == 0) return "number of features of this type";
        return "";
    }
    // AnnData
    if (key == "X") return "main matrix: observations (cells) × variables (genes)";
    if (key == "obs") return "per-observation (cell) annotations, one row per cell";
    if (key == "var") return "per-variable (gene) annotations, one row per gene";
    if (key == "obsm") return "per-cell arrays of several columns: embeddings (X_pca, X_umap)";
    if (key == "varm") return "per-gene arrays of several columns: loadings (PCs)";
    if (key == "obsp") return "cell × cell matrices: neighbour graph (connectivities, distances)";
    if (key == "varp") return "gene × gene matrices";
    if (key == "layers") return "matrices of X's shape: other versions of X (counts, normalised)";
    if (key == "raw.X") return "the matrix before gene filtering (all genes), often raw counts";
    if (key == "raw.var") return "per-gene annotations of raw.X";
    if (key == "uns") return "unstructured metadata: parameters, colours, run settings";
    return "";
}

static std::vector<OpenSpec> scan_anndata(const Store& store, const std::string& root) {
    // `root`: the AnnData's group ("/mod/rna" inside a MuData file; "" for the
    // file itself). Stored paths are absolute.
    const std::string base = root.empty() ? "/" : root;
    auto at = [&](const std::string& rel) { return root + "/" + rel; };
    auto is_grp = [&](const std::string& rel) { return store.kind(at(rel)) == NodeKind::Group; };
    auto exists = [&](const std::string& rel) { return store.kind(at(rel)) != NodeKind::Missing; };
    std::vector<OpenSpec> specs;

    // Summary tab (key/value rows): what the file holds. How it is stored
    // (file size, each matrix's layout) is collected apart into the summary
    // spec's `storage`, for the file's details (Details ▸ File, --info).
    std::string summary, storage;
    auto add = [&](const std::string& k, const std::string& v) {
        summary += k; summary += '\t'; summary += v; summary += '\n';
    };
    auto add_storage = [&](const std::string& k, const std::string& v) {
        storage += k; storage += '\t'; storage += v; storage += '\n';
    };
    // Rows that read the matrices (a profile samples values; storage sizes
    // walk compressed datasets' chunk indexes) are placeholders here, filled
    // in when the summary tab is read (expand_summary_rows), so listing or
    // opening another tab does not pay for them.
    auto defer_profile = [&](const std::string& path, const std::string& key) {
        summary += kSummaryDefer; summary += "profile\t"; summary += path;
        summary += '\t'; summary += key; summary += '\n';
    };
    auto defer_storage = [&](const std::string& path, const std::string& label) {
        storage += kSummaryDefer; storage += "storage\t"; storage += path;
        storage += '\t'; storage += label; storage += '\n';
    };
    add("format", "AnnData");
    std::string enc = store.attr_string(base, "encoding-type");
    if (!enc.empty()) add("root-encoding", enc);
    if (int64_t fsz = store.total_bytes(); root.empty() && fsz >= 0)
        add_storage("file size", h5_size_label((double)fsz));

    // X (matrix). Either a dataset (dense) or a group with
    // encoding-type ∈ {csr_matrix, csc_matrix}.
    int64_t x_rows = 0, x_cols = 0;
    if (exists("X")) {
        if (is_grp("X")) {
            std::string xenc = store.attr_string(at("X"), "encoding-type");
            if (xenc == "csr_matrix" || xenc == "csc_matrix") {
                int64_t shape[2] = {0, 0};
                read_shape2(store, at("X"), shape);
                x_rows = shape[0]; x_cols = shape[1];
                add("X", xenc + "  (" + std::to_string(x_rows) +
                          " \xc3\x97 " + std::to_string(x_cols) + ")");
                defer_profile(at("X"), "X profile");
                defer_storage(at("X"), "X");
                // Every row and column, CSR or CSC.
                specs.push_back({OpenSpec::Kind::Sparse, at("X"), "X",
                                  xenc + "  shape: " +
                                  std::to_string(x_rows) + " \xc3\x97 " +
                                  std::to_string(x_cols)});
            }
        } else if (auto ai = store.info(at("X")); ai && ai->shape.size() == 2) {
            x_rows = ai->shape[0]; x_cols = ai->shape[1];
            add("X", "dense  (" + std::to_string(x_rows) +
                      " \xc3\x97 " + std::to_string(x_cols) + ")");
            defer_profile(at("X"), "X profile");
            defer_storage(at("X"), "X");
            specs.push_back({OpenSpec::Kind::Matrix2D, at("X"), "X", "dense"});
        }
    }

    if (is_grp("obs")) {
        add("obs", std::to_string(x_rows) + " rows, " +
                    std::to_string(anndata_column_count(store, at("obs"))) + " columns");
        specs.push_back({OpenSpec::Kind::DataFrame, at("obs"), "obs", ""});
    }
    if (is_grp("var")) {
        add("var", std::to_string(x_cols) + " rows, " +
                    std::to_string(anndata_column_count(store, at("var"))) + " columns");
        specs.push_back({OpenSpec::Kind::DataFrame, at("var"), "var", ""});
    }

    // obsm / varm / layers — each child becomes its own tab.
    auto add_subgroup_tabs = [&](const char* parent_name,
                                   OpenSpec::Kind k,
                                   const char* footer_kind,
                                   AnnMatrixAxes axes) {
        if (!is_grp(parent_name)) return;
        const std::string g = at(parent_name);
        auto names = store.children(g);
        for (const auto& nm : names) {
            OpenSpec s{k, g + "/" + nm,
                       std::string(parent_name) + "[" + nm + "]",
                       footer_kind, axes, nm};
            // A CSR/CSC entry is a group, not a dataset — scanpy writes layers
            // of a sparse X this way — so read it like a sparse X. obsm / varm
            // may also hold a pandas DataFrame (per-cell antibody / hashtag
            // scores, ...): read it like obs, its own index first.
            if (store.kind(g + "/" + nm) == NodeKind::Group) {
                std::string enc = store.attr_string(g + "/" + nm, "encoding-type");
                if (enc == "dataframe") {
                    s.kind = OpenSpec::Kind::DataFrame;
                } else if (enc == "csr_matrix" || enc == "csc_matrix") {
                    int64_t shape[2] = {0, 0};
                    read_shape2(store, g + "/" + nm, shape);
                    s.kind = OpenSpec::Kind::Sparse;
                    s.footer_hint = enc + "  shape: " + std::to_string(shape[0]) +
                                    " \xc3\x97 " + std::to_string(shape[1]);
                }
            }
            specs.push_back(std::move(s));
        }
        if (!names.empty())
            add(parent_name, std::to_string(names.size()) + " entries");
        // layers mirror X: profile each, so raw counts stored as a layer show.
        if (axes == AnnMatrixAxes::ObsByVar)
            for (const auto& nm : names) {
                defer_profile(g + "/" + nm, std::string(parent_name) + "[" + nm + "] profile");
                defer_storage(g + "/" + nm, std::string(parent_name) + "[" + nm + "]");
            }
    };
    // layers/* mirror X's shape, so they keep gene columns; obsm/varm do not.
    add_subgroup_tabs("obsm",   OpenSpec::Kind::Matrix2D, "obsm",
                      AnnMatrixAxes::ObsByDim);
    add_subgroup_tabs("varm",   OpenSpec::Kind::Matrix2D, "varm",
                      AnnMatrixAxes::VarByDim);
    add_subgroup_tabs("layers", OpenSpec::Kind::Matrix2D, "layer",
                      AnnMatrixAxes::ObsByVar);

    // obsp / varp: pairwise graphs over cells / genes (scanpy's neighbour
    // connectivities and distances), n × n and sparse. Each becomes an edge-list
    // tab (i, j, <axis>_i, <axis>_j, weight) streamed from the sparse matrix, so
    // a 4.7M-cell kNN graph is never densified. A dense entry is listed in the
    // summary only.
    for (const char* grp : {"obsp", "varp"}) {
        if (!is_grp(grp)) continue;
        const std::string axis = std::string(grp).substr(0, 3);   // obs / var
        const std::string g = at(grp);
        std::vector<std::string> listed;
        for (const auto& nm : store.children(g)) {
            std::string enc;
            if (store.kind(g + "/" + nm) == NodeKind::Group)
                enc = store.attr_string(g + "/" + nm, "encoding-type");
            if (enc == "csr_matrix" || enc == "csc_matrix") {
                OpenSpec sp{OpenSpec::Kind::EdgeList, g + "/" + nm,
                            std::string(grp) + "[" + nm + "]", enc};
                sp.key = axis;
                specs.push_back(std::move(sp));
                listed.push_back(nm);
            } else {
                listed.push_back(nm + " (dense, not shown)");
            }
        }
        if (!listed.empty()) {
            std::string v;
            for (const auto& l : listed) v += (v.empty() ? "" : ", ") + l;
            add(grp, v);
        }
    }

    // raw: the unfiltered matrix scanpy keeps beside a processed X (raw
    // counts over every gene, while X is normalised and subset). raw/X is
    // cells × raw genes, labelled by obs and raw/var; raw/var is a DataFrame.
    if (is_grp("raw")) {
        int64_t raw_cols = 0;   // raw/X columns = raw/var rows
        if (exists("raw/X")) {
            if (is_grp("raw/X")) {
                std::string xenc = store.attr_string(at("raw/X"), "encoding-type");
                if (xenc == "csr_matrix" || xenc == "csc_matrix") {
                    int64_t shape[2] = {0, 0};
                    read_shape2(store, at("raw/X"), shape);
                    raw_cols = shape[1];
                    const std::string dims = std::to_string(shape[0]) + " \xc3\x97 " +
                                             std::to_string(shape[1]);
                    add("raw.X", xenc + "  (" + dims + ")");
                    defer_profile(at("raw/X"), "raw.X profile");
                    defer_storage(at("raw/X"), "raw.X");
                    specs.push_back({OpenSpec::Kind::Sparse, at("raw/X"), "raw.X",
                                     xenc + "  shape: " + dims,
                                     AnnMatrixAxes::ObsByRawVar, ""});
                }
            } else if (auto ai = store.info(at("raw/X")); ai && ai->shape.size() == 2) {
                raw_cols = ai->shape[1];
                add("raw.X", "dense  (" + std::to_string(ai->shape[0]) + " \xc3\x97 " +
                             std::to_string(ai->shape[1]) + ")");
                defer_profile(at("raw/X"), "raw.X profile");
                defer_storage(at("raw/X"), "raw.X");
                specs.push_back({OpenSpec::Kind::Matrix2D, at("raw/X"), "raw.X", "dense",
                                 AnnMatrixAxes::ObsByRawVar, ""});
            }
        }
        if (is_grp("raw/var")) {
            add("raw.var", std::to_string(raw_cols) + " rows, " +
                           std::to_string(anndata_column_count(store, at("raw/var"))) + " columns");
            specs.push_back({OpenSpec::Kind::DataFrame, at("raw/var"), "raw.var", ""});
        }
    }

    // uns (unstructured): one key/value tab surfacing scalars, strings and
    // small arrays (nested dicts flattened with dotted keys). Previously skipped.
    if (is_grp("uns")) {
        auto names = store.children(at("uns"));
        if (!names.empty()) {
            specs.push_back({OpenSpec::Kind::Uns, at("uns"), "uns", ""});
            add("uns", std::to_string(names.size()) + " entries");
        }
    }

    // Prepend the summary tab; the storage rows go to the file's details.
    OpenSpec sum_spec{OpenSpec::Kind::Summary, root.empty() ? "/" : root, "summary", summary};
    sum_spec.storage = storage;
    specs.insert(specs.begin(), sum_spec);
    return specs;
}

// ── obsp / varp: a sparse graph as a streamed edge list ─────────────────────
//
// One row per stored entry of an n × n CSR / CSC matrix: its row and column
// (0-based), their obs / var names, and the value. Chunks are fixed runs of
// kEdgesPerChunk entries read as hyperslabs of indices / data, so memory is
// bounded by one chunk plus indptr and the names; nothing is densified. The
// file is read on first access, not at construction, so listing tabs is free.
class H5EdgeListSource : public TabularSource {
    static constexpr int64_t kEdgesPerChunk = 1 << 20;
    std::string path_;
    StorePtr    file_;
    OpenSpec    spec_;
    std::shared_ptr<arrow::Schema> schema_;
    mutable bool          init_ = false;
    mutable arrow::Status status_;
    mutable bool          csr_ = true;
    mutable int64_t       n_ = 0;          // matrix is n × n (the axis length)
    mutable int64_t       first_ = 0;      // indptr[0]: offset of the first entry
    mutable int64_t       nnz_ = 0;        // entries listed
    mutable std::vector<int64_t>     indptr_;   // monotone, clamped
    mutable std::vector<std::string> names_;
    mutable std::string   footer_;

    void init() const {
        if (init_) return;
        init_ = true;
        const Store& st = *file_;
        const std::string& g = spec_.h5_path;
        if (st.kind(g) != NodeKind::Group) { status_ = arrow::Status::IOError("cannot open ", g); return; }
        csr_ = st.attr_string(g, "encoding-type") != "csc_matrix";
        int64_t shape[2] = {0, 0};
        read_shape2(st, g, shape);
        if (st.kind(g + "/indptr") != NodeKind::Array || st.kind(g + "/indices") != NodeKind::Array ||
            st.kind(g + "/data") != NodeKind::Array) {
            status_ = arrow::Status::IOError(g, ": missing indptr / indices / data");
            return;
        }
        // The shape attribute and indptr are untrusted: the listed entries
        // must stay inside indices / data, and indptr must not run backwards.
        const int64_t avail = std::min(h5_len_1d(st, g + "/indices"), h5_len_1d(st, g + "/data"));
        const int64_t len = h5_len_1d(st, g + "/indptr");
        int64_t major = std::max<int64_t>(0, std::min<int64_t>(csr_ ? shape[0] : shape[1], len - 1));
        indptr_.assign((size_t)major + 1, 0);
        if (major >= 0 && len > 0) {
            auto rs = st.read_i64(g + "/indptr", 0, major + 1, indptr_.data());
            if (!rs.ok()) { note_read_error(rs); status_ = rs; }
        }
        if (!status_.ok()) return;
        for (size_t k = 0; k < indptr_.size(); ++k) {
            int64_t lo = k ? indptr_[k - 1] : 0;
            indptr_[k] = std::min(std::max(indptr_[k], lo), avail);
        }
        first_ = indptr_.front();
        nnz_ = indptr_.back() - first_;
        n_ = std::max(shape[0], shape[1]);
        std::string idx_name;
        read_anndata_index_labels(st, anndata_root(spec_.h5_path) + (spec_.key == "var" ? "/var" : "/obs"), n_,
                                  &names_, &idx_name);
        footer_ = "Format: AnnData " + spec_.display + "  |  " + spec_.footer_hint +
                  "  " + std::to_string(shape[0]) + " \xc3\x97 " + std::to_string(shape[1]) +
                  "  |  " + std::to_string(nnz_) + (nnz_ == 1 ? " edge" : " edges");
    }

public:
    H5EdgeListSource(std::string path, StorePtr file, OpenSpec spec)
        : path_(std::move(path)), file_(std::move(file)), spec_(std::move(spec)) {
        const std::string a = spec_.key == "var" ? "var" : "obs";
        schema_ = arrow::schema({arrow::field("i", arrow::int64()),
                                 arrow::field("j", arrow::int64()),
                                 arrow::field(a + "_i", arrow::utf8()),
                                 arrow::field(a + "_j", arrow::utf8()),
                                 arrow::field("weight", arrow::float64())});
    }
    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { init(); return status_.ok() ? nnz_ : 0; }
    int num_chunks() const override {
        init();
        return status_.ok() ? (int)((nnz_ + kEdgesPerChunk - 1) / kEdgesPerChunk) : 0;
    }
    ChunkMeta chunk_meta(int i) const override {
        const int64_t first = (int64_t)i * kEdgesPerChunk;
        return {first, std::max<int64_t>(0, std::min(kEdgesPerChunk, nnz_ - first))};
    }
    arrow::Status read_status() const override { init(); return status_; }
    const std::string& path() const override { return path_; }
    std::string tab_label() const override { return spec_.display; }
    std::string footer() const override { init(); return footer_; }

    arrow::Status read_chunk(int c, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        init();
        ARROW_RETURN_NOT_OK(status_);
        const ChunkMeta m = chunk_meta(c);
        const int64_t p0 = first_ + m.first_row, count = m.num_rows;
        std::vector<int64_t> idx((size_t)count);
        std::vector<double>  val((size_t)count);
        if (count > 0) {
            const std::string& g = spec_.h5_path;
            if (file_->kind(g) != NodeKind::Group) return arrow::Status::IOError("cannot open ", g);
            auto s1 = file_->read_i64(g + "/indices", p0, count, idx.data());
            note_read_error(s1);
            auto s2 = file_->read_f64(g + "/data", p0, count, val.data());
            note_read_error(s2);
            if (!s1.ok()) return s1;
            if (!s2.ok()) return s2;
        }
        // The compressed-axis index of each entry: the slice k with
        // indptr[k] <= p < indptr[k+1].
        arrow::Int64Builder ib, jb;
        arrow::StringBuilder nib, njb;
        arrow::DoubleBuilder wb;
        ARROW_RETURN_NOT_OK(ib.Reserve(count));
        ARROW_RETURN_NOT_OK(jb.Reserve(count));
        ARROW_RETURN_NOT_OK(wb.Reserve(count));
        size_t k = (size_t)(std::upper_bound(indptr_.begin(), indptr_.end(), p0) - indptr_.begin());
        k = k ? k - 1 : 0;
        auto name = [&](arrow::StringBuilder& b, int64_t x) {
            if (x >= 0 && x < (int64_t)names_.size()) (void)b.Append(names_[(size_t)x]);
            else                                      (void)b.AppendNull();
        };
        for (int64_t e = 0; e < count; ++e) {
            const int64_t p = p0 + e;
            while (k + 1 < indptr_.size() && indptr_[k + 1] <= p) ++k;
            const int64_t major = (int64_t)k, minor = idx[(size_t)e];
            const int64_t i = csr_ ? major : minor, j = csr_ ? minor : major;
            ib.UnsafeAppend(i);
            jb.UnsafeAppend(j);
            name(nib, i);
            name(njb, j);
            wb.UnsafeAppend(val[(size_t)e]);
        }
        std::shared_ptr<arrow::Array> ai, aj, ani, anj, aw;
        ARROW_RETURN_NOT_OK(ib.Finish(&ai));
        ARROW_RETURN_NOT_OK(jb.Finish(&aj));
        ARROW_RETURN_NOT_OK(nib.Finish(&ani));
        ARROW_RETURN_NOT_OK(njb.Finish(&anj));
        ARROW_RETURN_NOT_OK(wb.Finish(&aw));
        const std::vector<std::shared_ptr<arrow::Array>> all{ai, aj, ani, anj, aw};
        arrow::FieldVector fields;
        std::vector<std::shared_ptr<arrow::Array>> arrays;
        for (int ci : cols) {
            if (ci < 0 || ci >= (int)all.size()) continue;
            fields.push_back(schema_->field(ci));
            arrays.push_back(all[(size_t)ci]);
        }
        *out = arrow::Table::Make(arrow::schema(fields), arrays, count);
        return arrow::Status::OK();
    }
};

static std::unique_ptr<TabularSource> make_edge_list_source(const std::string& path,
                                                            StorePtr file,
                                                            const OpenSpec& spec) {
    return std::make_unique<H5EdgeListSource>(path, std::move(file), spec);
}

// ── 10x Genomics Cell Ranger HDF5 (filtered_feature_bc_matrix.h5) ─────────
//
// Cell Ranger v3+ keeps one matrix under /matrix: barcodes, data, indices,
// indptr, shape and a features/ group (id, name, feature_type, genome, …).
// v2 keeps one such group per reference genome (/GRCh38, /mm10, …) with
// genes / gene_names instead of features/. Either way the matrix is stored
// features × barcodes as CSC — indptr runs over barcodes — which is exactly a
// cells × features CSR, the orientation AnnData and scanpy present, so that
// is how it is shown. OpenSpec::h5_path is the matrix group; key is "v3"/"v2".

static bool tenx_matrix_group(const Store& store, const std::string& g, bool v3) {
    if (store.kind(g) != NodeKind::Group) return false;
    bool ok = true;
    for (const char* c : {"barcodes", "data", "indices", "indptr", "shape"})
        ok = ok && store.kind(g + "/" + c) != NodeKind::Missing;
    ok = ok && (v3 ? store.kind(g + "/features") == NodeKind::Group
                   : (store.kind(g + "/genes") != NodeKind::Missing &&
                      store.kind(g + "/gene_names") != NodeKind::Missing));
    return ok;
}

// Matrix groups of a 10x file: {"/matrix"} for v3, one per genome for v2.
// Empty when the file is not a 10x matrix file.
static std::vector<std::string> tenx_matrix_groups(const Store& store, bool* v3) {
    std::vector<std::string> out;
    if (tenx_matrix_group(store, "/matrix", true)) { *v3 = true; return {"/matrix"}; }
    *v3 = false;
    for (const auto& c : store.children("/"))
        if (tenx_matrix_group(store, "/" + c, false)) out.push_back("/" + c);
    return out;
}

// Up to `cap` (< 0: all) values of a 1-D array as text; empty on any error.
static std::vector<std::string> h5_strings(const Store& store, const std::string& path,
                                           int64_t cap, int64_t* full = nullptr) {
    std::vector<std::string> out;
    if (store.kind(path) != NodeKind::Array) return out;
    auto t = read_1d_dataset_table(store, path, cap, full);
    if (!t.ok() || (*t)->num_columns() == 0) return out;
    auto col = (*t)->column(0);
    for (const auto& ch : col->chunks())
        for (int64_t i = 0; i < ch->length(); ++i) out.push_back(cell_to_string(*ch, i));
    return out;
}

// [n_features, n_barcodes] from the matrix group's `shape` dataset.
static bool tenx_shape(const Store& store, const std::string& g, int64_t* nf, int64_t* nb) {
    if (store.kind(g + "/shape") != NodeKind::Array) return false;
    auto t = read_1d_dataset_table(store, g + "/shape", 2);
    if (!t.ok() || (*t)->num_rows() < 2 ||
        (*t)->column(0)->type()->id() != arrow::Type::INT64) return false;
    auto a = std::static_pointer_cast<arrow::Int64Array>((*t)->column(0)->chunk(0));
    *nf = a->Value(0); *nb = a->Value(1);
    return *nf >= 0 && *nb >= 0;
}

static std::vector<OpenSpec> scan_10x(const Store& store, const std::vector<std::string>& groups,
                                      bool v3) {
    std::vector<OpenSpec> specs;
    std::string summary;
    auto add = [&](const std::string& k, const std::string& v) {
        summary += k; summary += '\t'; summary += v; summary += '\n';
    };
    add("format", std::string("10x Genomics Cell Ranger HDF5 (") +
                  (v3 ? "v3+" : "v2, one matrix per genome") + ")");
    for (const char* a : {"filetype", "version", "software_version",
                          "chemistry_description"}) {
        std::string v = store.attr_string("/", a);
        if (!v.empty()) add(a, v);
    }
    for (const auto& gp : groups) {
        if (store.kind(gp) != NodeKind::Group) continue;
        std::string tag = v3 ? "" : "[" + gp.substr(1) + "]";
        int64_t nf = 0, nb = 0;
        tenx_shape(store, gp, &nf, &nb);
        int64_t nnz = store.kind(gp + "/data") == NodeKind::Array ? h5_len_1d(store, gp + "/data") : -1;
        add("matrix" + tag, std::to_string(nb) + " barcodes \xc3\x97 " + std::to_string(nf) +
                            " features, " + std::to_string(nnz) + " stored entries");
        if (v3) {
            std::map<std::string, int64_t> by_type;
            for (const auto& t : h5_strings(store, gp + "/features/feature_type", -1)) ++by_type[t];
            for (const auto& kv : by_type)
                add("feature_type: " + kv.first, std::to_string(kv.second));
        }
        specs.push_back({OpenSpec::Kind::TenxMatrix, gp, "matrix" + tag, "",
                         AnnMatrixAxes::ObsByVar, v3 ? "v3" : "v2"});
        specs.push_back({OpenSpec::Kind::TenxFeatures, gp, v3 ? "features" : "genes" + tag, "",
                         AnnMatrixAxes::ObsByVar, v3 ? "v3" : "v2"});
        specs.push_back({OpenSpec::Kind::TenxBarcodes, gp, "barcodes" + tag, "",
                         AnnMatrixAxes::ObsByVar, v3 ? "v3" : "v2"});
    }
    specs.insert(specs.begin(), OpenSpec{OpenSpec::Kind::Summary, "/", "summary", summary});
    return specs;
}

static std::string build_tenx_table(const Store& store, const OpenSpec& spec, int64_t row_cap,
                                    std::shared_ptr<arrow::Table>* out,
                                    std::string* footer) {
    const bool v3 = spec.key == "v3";
    const std::string& g = spec.h5_path;
    if (store.kind(g) != NodeKind::Group) return "Cannot open group " + g;
    const std::string ids_path   = g + (v3 ? "/features/id"   : "/genes");
    const std::string names_path = g + (v3 ? "/features/name" : "/gene_names");
    std::string err;

    // A 10x matrix is read by its H5MatrixStreamSource (make_h5_matrix_stream).
    if (spec.kind == OpenSpec::Kind::TenxMatrix) {
        return "matrix '" + g + "' is read by the matrix source";    } else if (spec.kind == OpenSpec::Kind::TenxFeatures) {
        int64_t full = 0;
        std::shared_ptr<arrow::Table> t;
        if (v3) {
            auto r = read_anndata_dataframe(store, g + "/features", row_cap, &full);
            if (!r.ok()) err = r.status().ToString(); else t = *r;
            if (t) {
                // _all_tag_keys lists the names of the optional feature columns;
                // it is not per-feature, so it is not a column. Put the
                // documented columns first.
                std::vector<int> order;
                for (const char* want : {"id", "name", "feature_type", "genome"}) {
                    int i = t->schema()->GetFieldIndex(want);
                    if (i >= 0) order.push_back(i);
                }
                for (int i = 0; i < t->num_columns(); ++i) {
                    const std::string& n = t->field(i)->name();
                    if (n == "_all_tag_keys") continue;
                    if (std::find(order.begin(), order.end(), i) == order.end()) order.push_back(i);
                }
                auto sel = t->SelectColumns(order);
                if (sel.ok()) t = *sel;
            }
        } else {
            int64_t full2 = 0;
            auto ids = h5_strings(store, ids_path, row_cap, &full);
            auto names = h5_strings(store, names_path, row_cap, &full2);
            arrow::StringBuilder bi, bn;
            for (size_t i = 0; i < ids.size(); ++i) {
                (void)bi.Append(ids[i]);
                if (i < names.size()) (void)bn.Append(names[i]); else (void)bn.AppendNull();
            }
            std::shared_ptr<arrow::Array> ai, an;
            (void)bi.Finish(&ai); (void)bn.Finish(&an);
            t = arrow::Table::Make(arrow::schema({arrow::field("id", arrow::utf8()),
                                                  arrow::field("name", arrow::utf8())}),
                                   {ai, an});
        }
        if (t) {
            *out = t;
            int64_t shown = t->num_rows();
            h5_note_preview(shown, full, t->num_columns(), t->num_columns());
            *footer = "Format: 10x Genomics features";
            *footer += shown < full ? "  |  preview: first " + std::to_string(shown) + " of " +
                                      std::to_string(full) + " rows"
                                    : "  |  Rows: " + std::to_string(shown);
        }
    } else {   // TenxBarcodes
        int64_t full = 0;
        auto r = read_1d_dataset_table(store, g + "/barcodes", row_cap, &full);
        if (!r.ok()) err = r.status().ToString();
        else {
            auto rn = (*r)->RenameColumns({"barcode"});
            *out = rn.ok() ? *rn : *r;
            int64_t shown = (*out)->num_rows();
            h5_note_preview(shown, full, 1, 1);
            *footer = "Format: 10x Genomics barcodes";
            *footer += shown < full ? "  |  preview: first " + std::to_string(shown) + " of " +
                                      std::to_string(full) + " rows"
                                    : "  |  Rows: " + std::to_string(shown);
        }
    }
    return err;
}

// ── Loom (loompy / velocyto / SCope) ───────────────────────────────────────
//
// /matrix is a genes × cells 2-D dataset, /layers/<name> are more of the same
// shape (velocyto's spliced / unspliced), /row_attrs holds one 1-D dataset per
// gene attribute and /col_attrs one per cell attribute. Matrices are shown
// cells × genes, the orientation AnnData and scanpy use, labelled by the cell
// and gene ID attributes. Writers name those differently, hence the lists.

static const char* const kLoomCellIds[] = {"CellID", "cell_id", "CellIDs", "obs_names",
                                           "cell_names", "Barcode", "barcode"};
static const char* const kLoomGeneIds[] = {"Gene", "gene", "Genes", "var_names",
                                           "gene_names", "gene_symbols", "Accession",
                                           "gene_ids"};

static bool is_loom(const Store& store) {
    if (store.kind("/matrix") != NodeKind::Array) return false;
    if (store.kind("/row_attrs") != NodeKind::Group) return false;
    if (store.kind("/col_attrs") != NodeKind::Group) return false;
    auto ai = store.info("/matrix");
    return ai && ai->shape.size() == 2;
}

// The first attribute in `group` named in `names` that exists, or "".
template <size_t N>
static std::string loom_label_attr(const Store& store, const char* group,
                                   const char* const (&names)[N]) {
    if (store.kind(std::string("/") + group) != NodeKind::Group) return "";
    for (const char* n : names)
        if (store.kind(std::string("/") + group + "/" + n) != NodeKind::Missing) return n;
    return "";
}

static void loom_dims(const Store& store, const std::string& path, int64_t* rows, int64_t* cols) {
    *rows = 0; *cols = 0;
    auto ai = store.info(path);
    if (ai && ai->shape.size() == 2) { *rows = ai->shape[0]; *cols = ai->shape[1]; }
}

static std::string join_names(const std::vector<std::string>& v) {
    std::string out;
    for (const auto& x : v) { if (!out.empty()) out += ", "; out += x; }
    return out.empty() ? "(none)" : out;
}

static std::vector<OpenSpec> scan_loom(const Store& store) {
    std::vector<OpenSpec> specs;
    std::string summary;
    auto add = [&](const std::string& k, const std::string& v) {
        summary += k; summary += '\t'; summary += v; summary += '\n';
    };
    add("format", "Loom");
    std::string ver = store.attr_string("/", "LOOM_SPEC_VERSION");            // spec v2
    if (ver.empty() && store.kind("/attrs") != NodeKind::Missing &&           // spec v3:
        store.kind("/attrs/LOOM_SPEC_VERSION") == NodeKind::Array)            // a scalar dataset
        ver = h5_value_to_string(store, "/attrs/LOOM_SPEC_VERSION");
    if (!ver.empty()) add("spec version", ver);
    int64_t ng = 0, nc = 0;
    loom_dims(store, "/matrix", &ng, &nc);
    add("matrix", std::to_string(nc) + " cells \xc3\x97 " + std::to_string(ng) +
                  " genes (stored genes \xc3\x97 cells)");
    std::vector<std::string> layers;
    if (store.kind("/layers") == NodeKind::Group) layers = store.children("/layers");
    add("layers", join_names(layers));
    for (const char* grp : {"row_attrs", "col_attrs", "row_graphs", "col_graphs"}) {
        if (store.kind(std::string("/") + grp) != NodeKind::Group) continue;
        add(grp, join_names(store.children(std::string("/") + grp)));
    }
    specs.push_back({OpenSpec::Kind::Summary, "/", "summary", summary});
    specs.push_back({OpenSpec::Kind::LoomMatrix, "/matrix", "matrix", ""});
    specs.push_back({OpenSpec::Kind::LoomAttrs, "/col_attrs", "cells", ""});
    specs.push_back({OpenSpec::Kind::LoomAttrs, "/row_attrs", "genes", ""});
    for (const auto& l : layers)
        specs.push_back({OpenSpec::Kind::LoomMatrix, "/layers/" + l, "layers[" + l + "]", ""});
    return specs;
}

static std::string build_loom_table(const Store& store, const OpenSpec& spec, int64_t row_cap,
                                    std::shared_ptr<arrow::Table>* out,
                                    std::string* footer) {
    if (spec.kind == OpenSpec::Kind::LoomAttrs) {
        if (store.kind(spec.h5_path) != NodeKind::Group) return "Cannot open group " + spec.h5_path;
        int64_t full = 0;
        auto r = read_anndata_dataframe(store, spec.h5_path, row_cap, &full);
        if (!r.ok()) return r.status().ToString();
        *out = *r;
        int64_t shown = (*out)->num_rows();
        h5_note_preview(shown, full, (*out)->num_columns(), (*out)->num_columns());
        *footer = "Format: Loom " + spec.display + " (" + spec.h5_path.substr(1) + ")";
        *footer += shown < full ? "  |  preview: first " + std::to_string(shown) + " of " +
                                  std::to_string(full) + " rows"
                                : "  |  Rows: " + std::to_string(shown);
        return "";
    }

    // A Loom matrix is read by its H5MatrixStreamSource (make_h5_matrix_stream).
    return "matrix '" + spec.h5_path + "' is read by the matrix source";
}

// The value type a dense dataset streams as, as its preview shows it: int64
// for integer data, else floating point (float32 when stored so, see
// is_float32); false for anything else (text, compound), which is not
// streamed.
static bool h5_dense_value_type(const ArrayInfo& ai, bool* ints) {
    *ints = ai.cls == VClass::Int;
    return ai.cls == VClass::Int || ai.cls == VClass::Float;
}

// --matrix long for a matrix tab: the whole matrix as entry rows; nullptr for
// a matrix that cannot be read that way (text data).
static std::unique_ptr<TabularSource> make_h5_long_matrix(const StorePtr& file,
                                                         const std::string& path,
                                                         const OpenSpec& spec) {
    auto wide = make_h5_matrix_stream(file, path, spec);
    return wide ? H5LongMatrixSource::make(std::move(wide)) : nullptr;
}

// A whole-matrix stream for a capped matrix tab, labelled as its preview is;
// nullptr for a matrix that is not streamed (text data).
static std::unique_ptr<TabularSource> make_h5_matrix_stream(const StorePtr& file,
                                                           const std::string& path,
                                                           const OpenSpec& spec) {
    using Plan = H5MatrixStreamSource::Plan;
    using Layout = H5MatrixStreamSource::Layout;
    const Store& store = *file;
    Plan p;
    p.h5_path = spec.h5_path;
    p.label = spec.display;
    switch (spec.kind) {
    case OpenSpec::Kind::Sparse: {                 // AnnData CSR group
        const std::string& g = spec.h5_path;
        if (store.kind(g) != NodeKind::Group) return nullptr;
        const std::string enc = store.attr_string(g, "encoding-type");
        const bool csr = enc == "csr_matrix";
        if (!csr && enc != "csc_matrix") return nullptr;
        int64_t shape[2] = {0, 0};
        read_shape2(store, g, shape);
        if (store.kind(g + "/indptr") == NodeKind::Array) {
            int64_t& major = csr ? shape[0] : shape[1];   // the axis indptr spans
            major = std::min<int64_t>(major, std::max<int64_t>(0, h5_len_1d(store, g + "/indptr") - 1));
        }
        // CSC: transposed to CSR in memory when the export first reads.
        p.layout = csr ? Layout::Csr : Layout::Csc; p.rows = shape[0]; p.cols = shape[1];
        p.format = "AnnData";                      // float32 data stays float32, else double
        if (auto di = store.info(g + "/data")) p.f32 = is_float32(*di);
        break;
    }
    case OpenSpec::Kind::Matrix2D:
    case OpenSpec::Kind::Dataset2D: {
        auto ai = store.info(spec.h5_path);
        if (!ai) return nullptr;
        int64_t r = 0, c = 0;
        loom_dims(store, spec.h5_path, &r, &c);
        const bool numeric = h5_dense_value_type(*ai, &p.ints);
        if (!numeric) return nullptr;
        p.u64 = is_uint64(*ai);
        p.f32 = is_float32(*ai);
        p.rows = r; p.cols = c;
        p.format = spec.kind == OpenSpec::Kind::Matrix2D ? "AnnData" : store.format_name();
        break;
    }
    case OpenSpec::Kind::TenxMatrix: {             // CSC by barcode = CSR by shown cell
        const std::string& g = spec.h5_path;
        if (store.kind(g) != NodeKind::Group) return nullptr;
        int64_t nf = 0, nb = 0;
        const bool ok = tenx_shape(store, g, &nf, &nb);
        if (ok) {
            if (store.kind(g + "/indptr") == NodeKind::Array)
                nb = std::min<int64_t>(nb, std::max<int64_t>(0, h5_len_1d(store, g + "/indptr") - 1));
            // Feature names; a name that repeats gets its id appended, so
            // every header is unique (the preview's rule, over all features).
            const bool v3 = spec.key == "v3";
            auto ids = h5_strings(store, g + (v3 ? "/features/id" : "/genes"), nf);
            auto names = h5_strings(store, g + (v3 ? "/features/name" : "/gene_names"), nf);
            std::map<std::string, int> seen;
            for (const auto& n : names) ++seen[n];
            for (int64_t c = 0; c < nf; ++c) {
                std::string n = c < (int64_t)names.size() ? names[(size_t)c] : "";
                std::string id = c < (int64_t)ids.size() ? ids[(size_t)c] : "";
                if (n.empty()) n = id.empty() ? "col" + std::to_string(c) : id;
                else if (seen[n] > 1 && !id.empty()) n += " (" + id + ")";
                p.col_names.push_back(std::move(n));
            }
            p.row_labels = h5_strings(store, g + "/barcodes", nb);
        }
        if (!ok) return nullptr;
        if (auto di = store.info(g + "/data")) p.f32 = is_float32(*di);
        p.layout = Layout::Csr; p.rows = nb; p.cols = nf;
        p.row_header = "barcode";
        p.long_row = "barcode"; p.long_col = "feature";
        p.format = "10x Genomics";
        p.note = "cells \xc3\x97 features (stored features \xc3\x97 barcodes)";
        return H5MatrixStreamSource::from_plan(file, path, std::move(p));
    }
    case OpenSpec::Kind::LoomMatrix: {             // stored genes × cells
        auto ai = store.info(spec.h5_path);
        if (!ai) return nullptr;
        int64_t G = 0, C = 0;
        loom_dims(store, spec.h5_path, &G, &C);
        const bool numeric = h5_dense_value_type(*ai, &p.ints);
        if (!numeric) return nullptr;
        p.u64 = is_uint64(*ai);
        p.f32 = is_float32(*ai);
        p.layout = Layout::DenseT; p.rows = C; p.cols = G;
        const std::string cell_attr = loom_label_attr(store, "col_attrs", kLoomCellIds);
        const std::string gene_attr = loom_label_attr(store, "row_attrs", kLoomGeneIds);
        if (!cell_attr.empty()) p.row_labels = h5_strings(store, "/col_attrs/" + cell_attr, C);
        p.row_header = cell_attr.empty() ? "cell" : cell_attr;
        p.long_row = p.row_header;
        p.long_col = gene_attr.empty() ? "gene" : gene_attr;
        std::vector<std::string> genes = gene_attr.empty() ? std::vector<std::string>{}
            : h5_strings(store, "/row_attrs/" + gene_attr, G);
        std::vector<std::string> alt;
        for (const char* n : {"Accession", "gene_ids", "var_names"})
            if (gene_attr != n && store.kind("/row_attrs/" + std::string(n)) != NodeKind::Missing) {
                alt = h5_strings(store, "/row_attrs/" + std::string(n), G);
                break;
            }
        unique_column_names(&genes, alt);
        for (int64_t gi = 0; gi < G; ++gi) {
            std::string name = gi < (int64_t)genes.size() ? genes[(size_t)gi] : "";
            if (name.empty()) name = "gene" + std::to_string(gi);
            p.col_names.push_back(std::move(name));
        }
        p.format = "Loom";
        p.note = "cells \xc3\x97 genes (stored genes \xc3\x97 cells)";
        return H5MatrixStreamSource::from_plan(file, path, std::move(p));
    }
    default:
        return nullptr;
    }
    // AnnData labels by the matrix's axes (a generic 2-D dataset has none:
    // col0, col1, ...).
    // The long form names the axes obs / var (or the indexes' own names);
    // an embedding's columns are dimensions.
    if (spec.kind != OpenSpec::Kind::Dataset2D) {
        if (spec.axes == AnnMatrixAxes::ObsByVar || spec.axes == AnnMatrixAxes::ObsByRawVar) {
            std::string idx;
            read_anndata_index_labels(store, anndata_root(spec.h5_path) +
                                          (spec.axes == AnnMatrixAxes::ObsByRawVar ? "/raw/var" : "/var"),
                                      p.cols, &p.col_names, &idx);
            unique_column_names(&p.col_names, {});     // the matrix tab's names
            p.long_col = idx.empty() || idx == "_index" ? "var" : idx;
        } else {
            if (!spec.key.empty())
                for (int64_t c = 0; c < p.cols; ++c) p.col_names.push_back(spec.key + std::to_string(c + 1));
            p.long_col = "dim";
        }
        const bool by_var = spec.axes == AnnMatrixAxes::VarByDim;
        std::string idx;
        read_anndata_index_labels(store, anndata_root(spec.h5_path) + (by_var ? "/var" : "/obs"),
                                  p.rows, &p.row_labels, &idx);
        const std::string rname = idx.empty() || idx == "_index" ? (by_var ? "var" : "obs") : idx;
        if (!p.row_labels.empty()) p.row_header = rname;
        p.long_row = rname;
    }
    return H5MatrixStreamSource::from_plan(file, path, std::move(p));
}

// ── Opening: HDF5 detection, then the tabs of any store ─────────────────────

std::string Hdf5Source::open_first(const std::string& path,
                                      std::unique_ptr<Hdf5Source>* out,
                                      int64_t df_row_cap, bool matrix_long) {
    // Silence HDF5's stderr error spew for missing attrs etc.
    H5Eset_auto2(H5E_DEFAULT, nullptr, nullptr);
    register_hdf5_filters();
    hid_t fid = H5Fopen(path.c_str(), H5F_ACC_RDONLY, H5P_DEFAULT);
    if (fid < 0) return "Cannot open '" + path + "' as HDF5";
    auto store = std::make_shared<Hdf5Store>(fid);

    // Refuse the legacy (pre-anndata-0.7) layout up-front. Signature:
    // root has no encoding-type, and obs/var are compound *datasets*
    // instead of groups-of-columns. Decoding compound types + the
    // legacy h5sparse X format is more work than it's worth without
    // a real demand signal, and silently rendering an empty summary
    // is worse than refusing.
    std::string root_enc = store->attr_string("/", "encoding-type");
    const bool is_anndata = root_enc == "anndata" ||
        (store->kind("/obs") != NodeKind::Missing && store->kind("/var") != NodeKind::Missing &&
         store->kind("/X") != NodeKind::Missing);
    if (is_anndata && root_enc != "anndata" &&
        store->kind("/obs") != NodeKind::Missing && store->kind("/obs") != NodeKind::Group) {
        return "'" + path + "': legacy AnnData layout (pre-0.7) is not "
               "supported. Re-save with a recent anndata: "
               "`python -c \"import anndata; "
               "anndata.read_h5ad('" + path + "')"
               ".write_h5ad('out.h5ad')\"`";
    }
    return open_store(std::move(store), path, out, df_row_cap, matrix_long);
}

std::string Hdf5Source::open_store(StorePtr store, const std::string& path,
                                   std::unique_ptr<Hdf5Source>* out,
                                   int64_t df_row_cap, bool matrix_long) {
    const Store& st = *store;
    // AnnData detection: root attribute encoding-type == "anndata"
    // OR the modern heuristic /obs + /var + X presence.
    const std::string root_enc = st.attr_string("/", "encoding-type");
    const bool is_anndata = root_enc == "anndata" ||
        (st.kind("/obs") != NodeKind::Missing && st.kind("/var") != NodeKind::Missing &&
         st.kind("/X") != NodeKind::Missing);

    // MuData (.h5mu): one AnnData per modality under /mod/<name>, plus the
    // joint obs / var at the root. Tabs: a summary, the joint obs / var, then
    // each modality's AnnData tabs prefixed "<name>:".
    const bool is_mudata = root_enc == "MuData" || st.kind("/mod") == NodeKind::Group;
    if (is_mudata) {
        std::vector<OpenSpec> specs;
        std::string summary = "format\tMuData\n";
        const std::vector<std::string> mods = st.kind("/mod") == NodeKind::Group
            ? st.children("/mod") : std::vector<std::string>{};
        summary += "modalities\t";
        for (size_t i = 0; i < mods.size(); ++i) summary += (i ? ", " : "") + mods[i];
        summary += "\n";
        for (const char* df : {"obs", "var"})
            if (st.kind(std::string("/") + df) == NodeKind::Group) {
                summary += std::string(df) + "\t" +
                           std::to_string(anndata_column_count(st, std::string("/") + df)) +
                           " columns (joint, all modalities)\n";
                specs.push_back({OpenSpec::Kind::DataFrame, std::string("/") + df, df, "joint"});
            }
        std::string storage;
        if (int64_t fsz = st.total_bytes(); fsz >= 0)
            storage += "file size\t" + h5_size_label((double)fsz) + "\n";
        for (const std::string& m : mods) {
            for (OpenSpec sp : scan_anndata(st, "/mod/" + m)) {
                if (sp.kind == OpenSpec::Kind::Summary) {
                    // the modality's storage rows, labelled "rna:X storage"
                    std::stringstream ss(sp.storage);
                    for (std::string line; std::getline(ss, line);) {
                        const bool deferred = line.rfind(kSummaryDefer, 0) == 0;
                        if (!deferred) continue;   // its file size: the file's, above
                        const size_t t2 = line.find('\t', line.find('\t') + 1);
                        if (t2 != std::string::npos) line.insert(t2 + 1, m + ":");
                        storage += line + "\n";
                    }
                    // the modality's X line, for the MuData summary
                    for (size_t at = 0; (at = sp.footer_hint.find("X\t", at)) != std::string::npos; ++at)
                        if (at == 0 || sp.footer_hint[at - 1] == '\n') {
                            const size_t e = sp.footer_hint.find('\n', at);
                            summary += m + ":X\t" + sp.footer_hint.substr(at + 2, e - at - 2) + "\n";
                            break;
                        }
                }
                sp.display = m + ":" + sp.display;
                specs.push_back(std::move(sp));
            }
        }
        specs.insert(specs.begin(), OpenSpec{OpenSpec::Kind::Summary, "/", "summary", summary});
        specs.front().storage = storage;
        auto all = std::make_shared<std::vector<OpenSpec>>(specs);
        OpenSpec first = specs.front();
        std::vector<OpenSpec> siblings(specs.begin() + 1, specs.end());
        return build_one(path, std::move(store), std::move(first),
                         std::move(all), std::move(siblings), out, df_row_cap);
    }

    bool tenx_v3 = false;
    std::vector<std::string> tenx_groups;
    if (!is_anndata) tenx_groups = tenx_matrix_groups(st, &tenx_v3);
    std::vector<OpenSpec> specs = is_anndata ? scan_anndata(st)
                                : !tenx_groups.empty() ? scan_10x(st, tenx_groups, tenx_v3)
                                : is_loom(st) ? scan_loom(st)
                                : scan_generic(st);
    if (specs.empty()) return "'" + path + "': no viewable " + st.format_name() + " datasets";
    // --matrix long: matrix tabs become entry rows of the whole matrix, so
    // their label says "(long)" rather than "(preview)".
    if (matrix_long)
        for (auto& sp : specs) {
            using K = OpenSpec::Kind;
            if (sp.kind != K::Matrix2D && sp.kind != K::Dataset2D && sp.kind != K::Sparse &&
                sp.kind != K::TenxMatrix && sp.kind != K::LoomMatrix) continue;
            sp.long_form = true;
            if (auto at = sp.display.find(" (preview)"); at != std::string::npos) sp.display.erase(at);
            sp.display += " (long)";
        }

    auto all = std::make_shared<std::vector<OpenSpec>>(specs);
    OpenSpec first = specs.front();
    std::vector<OpenSpec> siblings(specs.begin() + 1, specs.end());
    return build_one(path, std::move(store), std::move(first),
                       std::move(all), std::move(siblings), out, df_row_cap);
}

std::string open_store_source(StorePtr store, const std::string& path,
                              std::unique_ptr<TabularSource>* out,
                              int64_t df_row_cap, bool matrix_long) {
    std::unique_ptr<Hdf5Source> s;
    std::string e = Hdf5Source::open_store(std::move(store), path, &s, df_row_cap, matrix_long);
    if (e.empty()) *out = std::move(s);
    return e;
}

}  // namespace h5v

std::vector<std::unique_ptr<TabularSource>> workbook_siblings(const TabularSource& src) {
    if (auto* wb = dynamic_cast<const WorkbookSource*>(&src)) return wb->open_sibling_sheets();
    if (auto* l = dynamic_cast<const h5v::H5LockedSource*>(&src); l && l->workbook())
        return l->expand_tabs();
    return {};
}
