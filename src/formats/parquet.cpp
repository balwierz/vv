// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Apache Parquet, coordinate-column detection and --stats.

#include "internal.hpp"

#include <arrow/array/concatenate.h>
#include <arrow/util/base64.h>
#include <arrow/util/bit_util.h>
#include <arrow/util/bitmap_ops.h>
#include <parquet/column_reader.h>
#include <parquet/exception.h>
#include <parquet/file_writer.h>
#include <parquet/metadata.h>
#include <parquet/page_index.h>

// ── Generic Parquet coordinate-column detection ──────────────────────────────
//
// For region queries on plain Parquet (no LociSSD manifest), discover which
// columns hold chromosome / start / end. Either picked by the user via
// --region-cols Chr,Start,End, or auto-detected from a small priority list
// of common names (Chromosome / Chrom / Chr / POS / chromStart / …). Returns
// indices = -1 when a column can't be resolved.
struct GenomicCoordCols {
    int chrom = -1, start = -1, end = -1;
    std::string chrom_name, start_name, end_name;
};

// A column chunk's statistics; null when it has none or when its metadata
// cannot be decoded (Arrow throws ParquetException on a corrupt chunk —
// region pruning then reads the row group, whose reader reports it).
static std::shared_ptr<parquet::Statistics> chunk_stats(const parquet::RowGroupMetaData& rg, int leaf) {
    try {
        auto cc = rg.ColumnChunk(leaf);
        return cc->is_stats_set() ? cc->statistics() : nullptr;
    } catch (const std::exception&) {
        return nullptr;
    }
}

// Row groups' leaves as a table. The Result-returning overload arrived in
// Arrow 24.0.0, when the out-parameter one was deprecated.
static arrow::Status read_groups(parquet::arrow::FileReader& rd, const std::vector<int>& groups,
                                 const std::vector<int>& leaves, std::shared_ptr<arrow::Table>* out) {
#if ARROW_VERSION_MAJOR >= 24
    ARROW_ASSIGN_OR_RAISE(*out, rd.ReadRowGroups(groups, leaves));
    return arrow::Status::OK();
#else
    return rd.ReadRowGroups(groups, leaves, out);
#endif
}

// The integer a chromosome name stands for in an integer column.
static bool chrom_number(const std::string& name, int64_t* v) {
    const auto [end, ec] = std::from_chars(name.data(), name.data() + name.size(), *v);
    return ec == std::errc() && end == name.data() + name.size() && !name.empty();
}

// Which cells of a chromosome column hold `want`: text or binary of any
// layout, integers (1 for "1"), and dictionaries of those, whose entries are
// compared once. A null matches nothing.
class ChromTest {
    const arrow::Array&        a_;
    std::string                want_;
    int64_t                    number_ = 0;
    bool                       is_number_;
    const arrow::DictionaryArray* dict_ = nullptr;
    std::vector<uint8_t>       entry_;            // dictionary entries that match

    template <class A> bool view_is(const arrow::Array& a, int64_t r) const {
        return static_cast<const A&>(a).GetView(r) == std::string_view(want_);
    }
    template <class A> bool int_is(const arrow::Array& a, int64_t r) const {
        const auto v = static_cast<const A&>(a).Value(r);
        return is_number_ && (int64_t)v == number_ && (std::is_signed_v<decltype(v)> || number_ >= 0);
    }
    bool cell_is(const arrow::Array& a, int64_t r) const {
        switch (a.type_id()) {
            case arrow::Type::STRING:       return view_is<arrow::StringArray>(a, r);
            case arrow::Type::LARGE_STRING: return view_is<arrow::LargeStringArray>(a, r);
            case arrow::Type::BINARY:       return view_is<arrow::BinaryArray>(a, r);
            case arrow::Type::LARGE_BINARY: return view_is<arrow::LargeBinaryArray>(a, r);
            case arrow::Type::STRING_VIEW:  return view_is<arrow::StringViewArray>(a, r);
            case arrow::Type::BINARY_VIEW:  return view_is<arrow::BinaryViewArray>(a, r);
            case arrow::Type::INT8:   return int_is<arrow::Int8Array>(a, r);
            case arrow::Type::INT16:  return int_is<arrow::Int16Array>(a, r);
            case arrow::Type::INT32:  return int_is<arrow::Int32Array>(a, r);
            case arrow::Type::INT64:  return int_is<arrow::Int64Array>(a, r);
            case arrow::Type::UINT8:  return int_is<arrow::UInt8Array>(a, r);
            case arrow::Type::UINT16: return int_is<arrow::UInt16Array>(a, r);
            case arrow::Type::UINT32: return int_is<arrow::UInt32Array>(a, r);
            case arrow::Type::UINT64: return int_is<arrow::UInt64Array>(a, r);
            default: return false;
        }
    }

public:
    ChromTest(const arrow::Array& a, std::string want)
        : a_(a), want_(std::move(want)), is_number_(chrom_number(want_, &number_)) {
        if (a.type_id() != arrow::Type::DICTIONARY) return;
        dict_ = static_cast<const arrow::DictionaryArray*>(&a);
        const auto d = dict_->dictionary();
        entry_.assign((size_t)d->length(), 0);
        for (int64_t k = 0; k < d->length(); ++k) entry_[(size_t)k] = !d->IsNull(k) && cell_is(*d, k);
    }
    bool operator()(int64_t r) const {
        if (a_.IsNull(r)) return false;
        if (!dict_) return cell_is(a_, r);
        const int64_t k = dict_->GetValueIndex(r);
        return k >= 0 && k < (int64_t)entry_.size() && entry_[(size_t)k];
    }
};

// ── File details (--info, vvg's Details ▸ File) ─────────────────────────────

static const char* pq_codec_name(parquet::Compression::type c) {
    switch (c) {
        case parquet::Compression::UNCOMPRESSED: return "none";
        case parquet::Compression::SNAPPY:       return "snappy";
        case parquet::Compression::GZIP:         return "gzip";
        case parquet::Compression::LZO:          return "lzo";
        case parquet::Compression::BROTLI:       return "brotli";
        case parquet::Compression::LZ4:          return "lz4";
        case parquet::Compression::ZSTD:         return "zstd";
        case parquet::Compression::LZ4_FRAME:    return "lz4_frame";
        case parquet::Compression::LZ4_HADOOP:   return "lz4_hadoop";
        default:                                  return "?";
    }
}

static bool is_dictionary_encoding(parquet::Encoding::type e) {
    return e == parquet::Encoding::PLAIN_DICTIONARY || e == parquet::Encoding::RLE_DICTIONARY;
}

// Every row group's statistics of one leaf merged into one: the column's
// overall min / max and null count. Null for INT96, which has no order.
template <class DType>
static std::shared_ptr<parquet::Statistics> merge_typed_stats(
        const std::vector<std::shared_ptr<parquet::Statistics>>& v) {
    auto acc = std::static_pointer_cast<parquet::TypedStatistics<DType>>(
        parquet::Statistics::Make(v[0]->descr()));
    for (const auto& s : v) acc->Merge(static_cast<const parquet::TypedStatistics<DType>&>(*s));
    return acc;
}
static std::shared_ptr<parquet::Statistics> merge_stats(
        const std::vector<std::shared_ptr<parquet::Statistics>>& v) {
    switch (v[0]->physical_type()) {
        case parquet::Type::BOOLEAN:    return merge_typed_stats<parquet::BooleanType>(v);
        case parquet::Type::INT32:      return merge_typed_stats<parquet::Int32Type>(v);
        case parquet::Type::INT64:      return merge_typed_stats<parquet::Int64Type>(v);
        case parquet::Type::FLOAT:      return merge_typed_stats<parquet::FloatType>(v);
        case parquet::Type::DOUBLE:     return merge_typed_stats<parquet::DoubleType>(v);
        case parquet::Type::BYTE_ARRAY: return merge_typed_stats<parquet::ByteArrayType>(v);
        case parquet::Type::FIXED_LEN_BYTE_ARRAY: return merge_typed_stats<parquet::FLBAType>(v);
        default:                        return nullptr;
    }
}

// How a file's INT96 timestamps are read. A value is a day and the nanoseconds
// in it; as one 64-bit count of nanoseconds it wraps outside 1677-2262, where
// Spark's 9999-12-31 became 1816. So microseconds, unless the values do have
// nanosecond digits (the first 64 Ki of a column are looked at) and all of
// them, at most kInt96Scan, fit.
//
// Arrow's writer (files by "parquet-cpp") stores a time before 1970 as a day
// and a negative count of nanoseconds. Read in nanoseconds it wraps back to
// the right value; in microseconds it comes out 584 years late, so its files
// are read through and those values noted with what they mean.
struct Int96Plan {
    arrow::TimeUnit::type                unit = arrow::TimeUnit::NANO;
    std::unordered_map<int64_t, int64_t> fix;       // microseconds as Arrow reads them -> right
    std::string                          error;
};
constexpr int64_t kInt96Sample = 65536, kInt96Scan = 20000000;
constexpr size_t  kInt96Fixes  = 4000000;

static Int96Plan plan_int96(parquet::ParquetFileReader& file, bool microseconds) {
    Int96Plan plan;
    const auto meta = file.metadata();
    std::vector<int> leaves;
    for (int c = 0; c < meta->num_columns(); ++c)
        if (meta->schema()->Column(c)->physical_type() == parquet::Type::INT96) leaves.push_back(c);
    if (leaves.empty()) return plan;
    plan.unit = arrow::TimeUnit::MICRO;
    std::vector<int16_t> def(8192), rep(8192);
    std::vector<parquet::Int96> vals(8192);
    // fn(day, nanoseconds) for up to `limit` values of each column, until it
    // returns false.
    const auto scan = [&](int64_t limit, auto&& fn) {
        for (int leaf : leaves) {
            int64_t left = limit;
            for (int g = 0; g < meta->num_row_groups() && left > 0; ++g) {
                auto col = std::static_pointer_cast<parquet::Int96Reader>(file.RowGroup(g)->Column(leaf));
                while (left > 0 && col->HasNext()) {
                    int64_t got = 0;
                    const int64_t levels =
                        col->ReadBatch((int64_t)vals.size(), def.data(), rep.data(), vals.data(), &got);
                    if (levels <= 0 && got <= 0) break;
                    left -= std::max(levels, got);
                    for (int64_t i = 0; i < got; ++i) {
                        int64_t ns = 0;
                        std::memcpy(&ns, &vals[(size_t)i].value[0], 8);
                        if (!fn((int64_t)vals[(size_t)i].value[2] - 2440588, ns)) return;
                    }
                }
            }
        }
    };
    constexpr int64_t kDay = 86400000000000;
    try {
        const bool arrow_writer = meta->created_by().rfind("parquet-cpp", 0) == 0;
        bool digits = false, negative = false, fits = true;
        if (!arrow_writer) {
            if (microseconds) return plan;
            scan(kInt96Sample, [&](int64_t, int64_t ns) { return !(digits = ns % 1000 != 0); });
            int64_t total = 0;
            for (int g = 0; g < meta->num_row_groups(); ++g)
                for (int leaf : leaves) {
                    const int64_t n = meta->RowGroup(g)->ColumnChunk(leaf)->num_values();
                    if (n < 0 || n > kInt96Scan || (total += n) > kInt96Scan) return plan;
                }
            if (!digits) return plan;
        }
        scan(INT64_MAX, [&](int64_t day, int64_t ns) {
            digits = digits || ns % 1000 != 0;
            negative = negative || (ns < 0 && ns > -kDay);
            fits = fits && day > -106751 && day < 106751 && ns < kDay && ns > -kDay;
            return fits || arrow_writer;
        });
        if (!microseconds && fits && (digits || negative)) plan.unit = arrow::TimeUnit::NANO;
        else if (arrow_writer && negative)
            scan(INT64_MAX, [&](int64_t day, int64_t ns) {
                // A day outside what 64-bit microseconds hold is a damaged value.
                if (ns >= 0 || ns <= -kDay || day < -106751990 || day > 106751990) return true;
                const int64_t us = -((999 - ns) / 1000);
                plan.fix[day * (kDay / 1000) + (int64_t)((uint64_t)ns / 1000)] = day * (kDay / 1000) + us;
                if (plan.fix.size() <= kInt96Fixes) return true;
                plan.error = "over 4 million different INT96 times before 1970, in a file that also has times "
                             "outside 1677-2262";
                return false;
            });
    } catch (const std::exception&) {}       // reading the column reports what is wrong
    return plan;
}

// `d` with the INT96 times of `fix` put right.
static arrow::Result<std::shared_ptr<arrow::ArrayData>> fix_int96(std::shared_ptr<arrow::ArrayData> d,
                                                                  const std::unordered_map<int64_t, int64_t>& fix) {
    if (d->type->id() == arrow::Type::TIMESTAMP) {
        if (static_cast<const arrow::TimestampType&>(*d->type).unit() != arrow::TimeUnit::MICRO || !d->buffers[1])
            return d;
        const int64_t* v = d->GetValues<int64_t>(1);
        std::shared_ptr<arrow::Buffer> copy;
        for (int64_t i = 0; i < d->length; ++i) {
            const auto it = fix.find(v[i]);
            if (it == fix.end()) continue;
            if (!copy) {
                ARROW_ASSIGN_OR_RAISE(copy, d->buffers[1]->CopySlice(0, d->buffers[1]->size()));
                v = reinterpret_cast<const int64_t*>(copy->data()) + d->offset;
            }
            const_cast<int64_t*>(v)[i] = it->second;
        }
        if (!copy) return d;
        d = d->Copy();
        d->buffers[1] = std::move(copy);
        return d;
    }
    std::shared_ptr<arrow::ArrayData> out;
    for (size_t k = 0; k < d->child_data.size(); ++k) {
        ARROW_ASSIGN_OR_RAISE(auto c, fix_int96(d->child_data[k], fix));
        if (c == d->child_data[k]) continue;
        if (!out) out = d->Copy();
        out->child_data[k] = std::move(c);
    }
    return out ? out : d;
}

static std::string join_names(const std::set<std::string>& s) {
    std::string out;
    for (const auto& x : s) out += (out.empty() ? "" : ", ") + x;
    return out;
}

// "in all 12 row groups", "in 3 of 12 row groups"; "" for a single group.
static std::string of_row_groups(int k, int n) {
    if (n <= 1) return "";
    if (k == n) return n == 2 ? " in both row groups" : " in all " + std::to_string(n) + " row groups";
    return " in " + std::to_string(k) + " of " + std::to_string(n) + " row groups";
}

static GenomicCoordCols detect_coord_columns(const arrow::Schema& schema,
                                             const std::string& override_cols) {
    GenomicCoordCols r;
    auto find_idx = [&](const std::string& name) -> int {
        for (int i = 0; i < schema.num_fields(); ++i)
            if (schema.field(i)->name() == name) return i;
        return -1;
    };

    if (!override_cols.empty()) {
        std::vector<std::string> parts;
        std::string buf;
        for (char c : override_cols) {
            if (c == ',') { parts.push_back(std::move(buf)); buf.clear(); }
            else buf += c;
        }
        if (!buf.empty()) parts.push_back(std::move(buf));
        if (parts.size() != 3) return r;
        r.chrom_name = parts[0]; r.start_name = parts[1]; r.end_name = parts[2];
        r.chrom = find_idx(r.chrom_name);
        r.start = find_idx(r.start_name);
        r.end   = find_idx(r.end_name);
        return r;
    }

    static const char* CHROM_NAMES[] = {
        "Chromosome", "chromosome", "Chrom", "chrom", "Chr", "chr",
        "CHROM", "#CHROM", "seqname", "seqid", "contig"
    };
    static const char* START_NAMES[] = {
        "Start", "start", "chromStart", "POS", "pos", "Position",
        "position", "txStart", "begin", "Begin"
    };
    static const char* END_NAMES[] = {
        "End", "end", "chromEnd", "Stop", "stop", "chromStop", "txEnd"
    };
    auto find_by_priority = [&](const char* const* names, size_t n) -> int {
        for (size_t k = 0; k < n; ++k) { int i = find_idx(names[k]); if (i >= 0) return i; }
        return -1;
    };
    r.chrom = find_by_priority(CHROM_NAMES, sizeof(CHROM_NAMES)/sizeof(*CHROM_NAMES));
    r.start = find_by_priority(START_NAMES, sizeof(START_NAMES)/sizeof(*START_NAMES));
    r.end   = find_by_priority(END_NAMES,   sizeof(END_NAMES)/sizeof(*END_NAMES));
    if (r.chrom >= 0) r.chrom_name = schema.field(r.chrom)->name();
    if (r.start >= 0) r.start_name = schema.field(r.start)->name();
    if (r.end   >= 0) r.end_name   = schema.field(r.end)->name();
    return r;
}

bool has_genomic_coord_columns(const arrow::Schema& schema) {
    const GenomicCoordCols c = detect_coord_columns(schema, "");
    return c.chrom >= 0 && c.start >= 0 && c.end >= 0;
}




// Wraps an InputStream, truncating each line to at most max_fields tab-separated fields.
// Used for SAM (variable optional alignment tags) and GFF3 (occasional extra columns).

// PAF with --tags: each line keeps its 12 mandatory fields and gains one
// field per requested tag — the value of the optional `TG:type:value` field
// named TG, or empty when the line has none (read as null).

// Wraps an InputStream so every line's fields are separated by exactly one
// space: runs of spaces / tabs collapse to one, leading and trailing whitespace
// is dropped, and blank lines are skipped. MatrixMarket bodies are "separated by
// whitespace", which Arrow's single-character CSV delimiter cannot express.

// Turn a top-level JSON array `[ {…}, {…} ]` into the newline-delimited records
// that Arrow's JSON reader wants: it drops the enclosing `[` / `]` and replaces
// the commas between elements with newlines, leaving everything else byte for
// byte. NDJSON, a bare object, and pretty-printed or concatenated objects have
// no enclosing array, so they stream straight through untouched — the reader
// already tolerates newlines inside a record. Structural characters inside
// strings, and any nesting depth, are tracked so a `,` / `[` / `]` inside a
// value is never mistaken for the array framing.

// ── Fixed-size lists ─────────────────────────────────────────────────────────
//
// Parquet stores an Arrow fixed_size_list as a plain LIST and restores the
// fixed size from the stored ARROW:schema. A null slot is written with no
// child values. Arrow's reader up to 24.0.0 (and pyarrow 22) requires every
// slot, the null ones included, to hold list_size values, so any null slot
// fails the read with "Expected all lists to be of size=N but index I had
// size=0"; Arrow 26.0.0 reads it. Such columns are read as plain lists
// instead and rebuilt as fixed-size lists here, with list_size null values
// under each null slot, on every Arrow version.

static bool has_fixed_size_list(const arrow::DataType& t) {
    if (t.id() == arrow::Type::FIXED_SIZE_LIST) return true;
    for (const auto& f : t.fields())
        if (has_fixed_size_list(*f->type())) return true;
    return false;
}

// `t` with every fixed_size_list<T>[n] replaced by list<T>.
static std::shared_ptr<arrow::DataType> fixed_lists_as_lists(const std::shared_ptr<arrow::DataType>& t) {
    if (!has_fixed_size_list(*t)) return t;
    auto child = [&](int i) { return t->field(i)->WithType(fixed_lists_as_lists(t->field(i)->type())); };
    switch (t->id()) {
    case arrow::Type::FIXED_SIZE_LIST:
    case arrow::Type::LIST:       return arrow::list(child(0));
    case arrow::Type::LARGE_LIST: return arrow::large_list(child(0));
    case arrow::Type::MAP: {
        const auto& m = static_cast<const arrow::MapType&>(*t);
        auto entries = fixed_lists_as_lists(t->field(0)->type());   // struct<key, value>
        return std::make_shared<arrow::MapType>(entries->field(0), entries->field(1), m.keys_sorted());
    }
    case arrow::Type::STRUCT: {
        arrow::FieldVector fs;
        for (int i = 0; i < t->num_fields(); ++i) fs.push_back(child(i));
        return arrow::struct_(std::move(fs));
    }
    default: return t;
    }
}

// Point the reader's schema manifest at plain lists wherever the stored schema
// has a fixed-size list, so the reader builds ListReaders for them. Returns
// whether anything changed. The manifest is a non-const member of the
// reader, which builds its column readers from these fields on every read
// (GetSchema derives the schema from the file metadata, not the manifest).
static bool read_fixed_lists_as_lists(parquet::arrow::FileReader& reader) {
    auto& manifest = const_cast<parquet::arrow::SchemaManifest&>(reader.manifest());
    bool changed = false;
    std::function<void(parquet::arrow::SchemaField&)> walk = [&](parquet::arrow::SchemaField& sf) {
        for (auto& ch : sf.children) walk(ch);
        if (sf.field && has_fixed_size_list(*sf.field->type())) {
            sf.field = sf.field->WithType(fixed_lists_as_lists(sf.field->type()));
            changed = true;
        }
    };
    for (auto& sf : manifest.schema_fields) walk(sf);
    return changed;
}

// `a`, read with the types fixed_lists_as_lists(want) gives, rebuilt as `want`.
static arrow::Result<std::shared_ptr<arrow::Array>>
restore_fixed_lists(const std::shared_ptr<arrow::Array>& a, const std::shared_ptr<arrow::DataType>& want) {
    if (a->type()->Equals(*want)) return a;
    const int64_t len = a->length();
    std::shared_ptr<arrow::Buffer> bitmap = a->null_count() > 0 ? a->data()->buffers[0] : nullptr;
    switch (want->id()) {
    case arrow::Type::FIXED_SIZE_LIST: {
        if (a->type_id() != arrow::Type::LIST)
            return arrow::Status::Invalid("expected a list column for ", want->ToString());
        const auto& la = static_cast<const arrow::ListArray&>(*a);
        const int32_t n = static_cast<const arrow::FixedSizeListType&>(*want).list_size();
        auto value_type = want->field(0)->type();
        ARROW_ASSIGN_OR_RAISE(auto vals, restore_fixed_lists(la.values(), value_type));
        arrow::ArrayVector pieces;
        int64_t run_start = -1;   // first slot of the current run of valid slots
        auto flush = [&](int64_t end) {
            if (run_start < 0) return;
            pieces.push_back(vals->Slice(la.value_offset(run_start), (end - run_start) * int64_t{n}));
            run_start = -1;
        };
        for (int64_t i = 0; i < len; ++i) {
            if (la.IsNull(i)) {
                flush(i);
                ARROW_ASSIGN_OR_RAISE(auto nulls, arrow::MakeArrayOfNull(value_type, n));
                pieces.push_back(std::move(nulls));
                continue;
            }
            if (la.value_length(i) != n)
                return arrow::Status::Invalid("Expected all lists to be of size=", n,
                                              " but index ", i, " had size=", la.value_length(i));
            if (run_start < 0) run_start = i;
        }
        flush(len);
        std::shared_ptr<arrow::Array> values;
        if (pieces.empty()) values = vals->Slice(0, 0);
        else if (pieces.size() == 1) values = pieces[0];
        else { ARROW_ASSIGN_OR_RAISE(values, arrow::Concatenate(pieces)); }
        if (bitmap && a->offset() != 0) {
            ARROW_ASSIGN_OR_RAISE(bitmap, arrow::internal::CopyBitmap(
                arrow::default_memory_pool(), a->null_bitmap_data(), a->offset(), len));
        }
        return std::make_shared<arrow::FixedSizeListArray>(want, len, values, bitmap, a->null_count());
    }
    case arrow::Type::LIST:
    case arrow::Type::MAP: {
        const auto& la = static_cast<const arrow::ListArray&>(*a);
        ARROW_ASSIGN_OR_RAISE(auto vals, restore_fixed_lists(la.values(), want->field(0)->type()));
        if (want->id() == arrow::Type::MAP)
            return std::make_shared<arrow::MapArray>(want, len, la.value_offsets(), vals, bitmap,
                                                     a->null_count(), a->offset());
        return std::make_shared<arrow::ListArray>(want, len, la.value_offsets(), vals, bitmap,
                                                  a->null_count(), a->offset());
    }
    case arrow::Type::LARGE_LIST: {
        const auto& la = static_cast<const arrow::LargeListArray&>(*a);
        ARROW_ASSIGN_OR_RAISE(auto vals, restore_fixed_lists(la.values(), want->field(0)->type()));
        return std::make_shared<arrow::LargeListArray>(want, len, la.value_offsets(), vals, bitmap,
                                                       a->null_count(), a->offset());
    }
    case arrow::Type::STRUCT: {
        arrow::ArrayVector children;
        for (int i = 0; i < want->num_fields(); ++i) {
            ARROW_ASSIGN_OR_RAISE(auto c, restore_fixed_lists(
                arrow::MakeArray(a->data()->child_data[i]), want->field(i)->type()));
            children.push_back(std::move(c));
        }
        return std::make_shared<arrow::StructArray>(want, len, children, bitmap,
                                                    a->null_count(), a->offset());
    }
    default:
        return a;
    }
}

// Every column of `t` whose type differs from the schema field of the same
// name rebuilt to that field's type.
static arrow::Result<std::shared_ptr<arrow::Table>>
restore_fixed_lists(const std::shared_ptr<arrow::Table>& t, const arrow::Schema& schema) {
    arrow::FieldVector fields = t->schema()->fields();
    std::vector<std::shared_ptr<arrow::ChunkedArray>> columns = t->columns();
    bool changed = false;
    for (int c = 0; c < t->num_columns(); ++c) {
        const auto& have = fields[c]->type();
        std::shared_ptr<arrow::DataType> want;
        for (const auto& f : schema.fields())
            if (f->name() == fields[c]->name() && has_fixed_size_list(*f->type()) &&
                fixed_lists_as_lists(f->type())->Equals(*have)) { want = f->type(); break; }
        if (!want) continue;
        arrow::ArrayVector chunks;
        for (const auto& ch : columns[c]->chunks()) {
            auto r = restore_fixed_lists(ch, want);
            if (!r.ok()) return r.status().WithMessage("column '", fields[c]->name(), "': ",
                                                      r.status().message());
            chunks.push_back(std::move(*r));
        }
        columns[c] = std::make_shared<arrow::ChunkedArray>(std::move(chunks), want);
        fields[c] = fields[c]->WithType(want);
        changed = true;
    }
    if (!changed) return t;
    return arrow::Table::Make(arrow::schema(std::move(fields), t->schema()->metadata()),
                              std::move(columns), t->num_rows());
}

static bool has_list(const arrow::DataType& t) {
    switch (t.id()) {
    case arrow::Type::LIST: case arrow::Type::LARGE_LIST:
    case arrow::Type::MAP:  case arrow::Type::FIXED_SIZE_LIST:
        return true;
    default:
        for (const auto& f : t.fields())
            if (has_list(*f->type())) return true;
        return false;
    }
}

// `a` in the form Arrow's Parquet writer up to 24.0.0 takes: every list,
// large list, map and fixed-size list (rebuilt as a list) with no values
// under a null slot. That writer needs the leaf values of a column
// contiguous: a null slot holding values (always so for a fixed-size list,
// whose null slots keep their list_size values) ahead of a valid one, or a
// null struct over a list holding values, fails with "Lists with non-zero
// length null components are not supported". `hidden` (one flag per slot of
// `a`) marks the slots under a null struct, which are written null too:
// nothing below a null struct is read back. Lengths are unchanged at every
// level; `a` itself is returned when nothing changes.
static arrow::Result<std::shared_ptr<arrow::Array>> writable_lists(
    const std::shared_ptr<arrow::Array>& a, const std::vector<bool>* hidden = nullptr) {
    if (!has_list(*a->type())) return a;
    const auto want = fixed_lists_as_lists(a->type());
    const int64_t len = a->length();
    std::shared_ptr<arrow::Buffer> bitmap = a->null_count() > 0 ? a->data()->buffers[0] : nullptr;
    auto is_null = [&](int64_t i) { return a->IsNull(i) || (hidden && (*hidden)[i]); };
    // The validity of `a` at offset 0, with the hidden slots null.
    auto own_bitmap = [&](int64_t* null_count) -> arrow::Result<std::shared_ptr<arrow::Buffer>> {
        *null_count = 0;
        if (!hidden) {
            *null_count = a->null_count();
            if (!bitmap || a->offset() == 0) return bitmap;
            return arrow::internal::CopyBitmap(arrow::default_memory_pool(), a->null_bitmap_data(),
                                               a->offset(), len);
        }
        ARROW_ASSIGN_OR_RAISE(auto bm, arrow::AllocateEmptyBitmap(len));
        for (int64_t i = 0; i < len; ++i) {
            if (is_null(i)) ++*null_count;
            else arrow::bit_util::SetBit(bm->mutable_data(), i);
        }
        return *null_count ? std::shared_ptr<arrow::Buffer>(std::move(bm)) : nullptr;
    };
    // The values of the slots kept (valid and not hidden) of a list-like
    // array, and offsets from 0 over them: `start(i)` / `size(i)` give slot
    // i's values in `vals`.
    auto compact = [&](const std::shared_ptr<arrow::Array>& vals, auto start, auto size,
                       auto* off) -> arrow::Result<std::shared_ptr<arrow::Array>> {
        arrow::ArrayVector pieces;
        int64_t run_start = -1, run_values = 0;
        auto flush = [&]() {
            if (run_start >= 0 && run_values > 0) pieces.push_back(vals->Slice(start(run_start), run_values));
            run_start = -1; run_values = 0;
        };
        int64_t cur = 0;
        for (int64_t i = 0; i < len; ++i) {
            off[i] = static_cast<std::remove_pointer_t<decltype(off)>>(cur);
            if (is_null(i)) { flush(); continue; }
            if (run_start < 0) run_start = i;
            run_values += size(i);
            cur += size(i);
        }
        off[len] = static_cast<std::remove_pointer_t<decltype(off)>>(cur);
        flush();
        if (pieces.empty()) return vals->Slice(0, 0);
        if (pieces.size() == 1) return pieces[0];
        return arrow::Concatenate(pieces);
    };
    switch (a->type_id()) {
    case arrow::Type::FIXED_SIZE_LIST: {
        const auto& fa = static_cast<const arrow::FixedSizeListArray&>(*a);
        const int64_t n = fa.list_type()->list_size();
        ARROW_ASSIGN_OR_RAISE(auto vals, writable_lists(fa.values()));
        if (len * n > INT32_MAX)
            return arrow::Status::CapacityError("fixed-size list column of ", len * n,
                                                " values in one chunk");
        ARROW_ASSIGN_OR_RAISE(auto offsets, arrow::AllocateBuffer((len + 1) * sizeof(int32_t)));
        ARROW_ASSIGN_OR_RAISE(auto values, compact(vals, [&](int64_t i) { return fa.value_offset(i); },
                                                   [&](int64_t) { return n; },
                                                   reinterpret_cast<int32_t*>(offsets->mutable_data())));
        int64_t nulls = 0;
        ARROW_ASSIGN_OR_RAISE(auto bm, own_bitmap(&nulls));
        return std::make_shared<arrow::ListArray>(want, len, std::move(offsets), values, bm, nulls);
    }
    case arrow::Type::LIST:
    case arrow::Type::MAP:
    case arrow::Type::LARGE_LIST: {
        const bool large = a->type_id() == arrow::Type::LARGE_LIST;
        auto values_of = [&]() {
            return large ? static_cast<const arrow::LargeListArray&>(*a).values()
                         : static_cast<const arrow::ListArray&>(*a).values();
        };
        auto start = [&](int64_t i) -> int64_t {
            return large ? static_cast<const arrow::LargeListArray&>(*a).value_offset(i)
                         : static_cast<const arrow::ListArray&>(*a).value_offset(i);
        };
        auto size = [&](int64_t i) -> int64_t { return start(i + 1) - start(i); };
        ARROW_ASSIGN_OR_RAISE(auto vals, writable_lists(values_of()));
        bool dirty = false;   // a null or hidden slot holding values
        if (a->null_count() > 0 || hidden)
            for (int64_t i = 0; i < len && !dirty; ++i) dirty = is_null(i) && size(i) != 0;
        auto make = [&](std::shared_ptr<arrow::Buffer> offsets, std::shared_ptr<arrow::Array> v,
                        std::shared_ptr<arrow::Buffer> bm, int64_t nulls,
                        int64_t offset) -> std::shared_ptr<arrow::Array> {
            if (large) return std::make_shared<arrow::LargeListArray>(want, len, offsets, v, bm, nulls, offset);
            if (a->type_id() == arrow::Type::MAP)
                return std::make_shared<arrow::MapArray>(want, len, offsets, v, bm, nulls, offset);
            return std::make_shared<arrow::ListArray>(want, len, offsets, v, bm, nulls, offset);
        };
        if (!dirty) {
            if (vals == values_of()) return a;
            return make(a->data()->buffers[1], vals, bitmap, a->null_count(), a->offset());
        }
        const size_t width = large ? sizeof(int64_t) : sizeof(int32_t);
        ARROW_ASSIGN_OR_RAISE(auto offsets, arrow::AllocateBuffer((len + 1) * width));
        std::shared_ptr<arrow::Array> values;
        if (large) {
            ARROW_ASSIGN_OR_RAISE(values, compact(vals, start, size,
                                                  reinterpret_cast<int64_t*>(offsets->mutable_data())));
        } else {
            ARROW_ASSIGN_OR_RAISE(values, compact(vals, start, size,
                                                  reinterpret_cast<int32_t*>(offsets->mutable_data())));
        }
        int64_t nulls = 0;
        ARROW_ASSIGN_OR_RAISE(auto bm, own_bitmap(&nulls));
        return make(std::move(offsets), values, bm, nulls, 0);
    }
    case arrow::Type::STRUCT: {
        const auto& sa = static_cast<const arrow::StructArray&>(*a);
        std::vector<bool> below;   // the children's hidden slots
        if (a->null_count() > 0 || hidden) {
            below.resize(len);
            for (int64_t i = 0; i < len; ++i) below[i] = is_null(i);
        }
        arrow::ArrayVector children;
        bool changed = false;
        for (int i = 0; i < a->num_fields(); ++i) {
            auto field = sa.field(i);   // sliced to the struct's offset and length
            ARROW_ASSIGN_OR_RAISE(auto c, writable_lists(field, below.empty() ? nullptr : &below));
            changed = changed || c != field;
            children.push_back(std::move(c));
        }
        if (!changed) return a;
        int64_t nulls = 0;
        ARROW_ASSIGN_OR_RAISE(auto bm, own_bitmap(&nulls));
        return std::make_shared<arrow::StructArray>(want, len, children, bm, nulls);
    }
    default:
        return a;
    }
}

arrow::Result<std::shared_ptr<arrow::Table>> parquet_writable(const std::shared_ptr<arrow::Table>& t) {
    arrow::FieldVector fields = t->schema()->fields();
    std::vector<std::shared_ptr<arrow::ChunkedArray>> columns = t->columns();
    bool changed = false;
    for (int c = 0; c < t->num_columns(); ++c) {
        if (!has_list(*fields[c]->type())) continue;
        arrow::ArrayVector chunks;
        bool col_changed = false;
        for (const auto& ch : columns[c]->chunks()) {
            ARROW_ASSIGN_OR_RAISE(auto a, writable_lists(ch));
            col_changed = col_changed || a != ch;
            chunks.push_back(std::move(a));
        }
        if (!col_changed) continue;
        auto type = fixed_lists_as_lists(fields[c]->type());
        columns[c] = std::make_shared<arrow::ChunkedArray>(std::move(chunks), type);
        fields[c] = fields[c]->WithType(type);
        changed = true;
    }
    if (!changed) return t;
    return arrow::Table::Make(arrow::schema(std::move(fields), t->schema()->metadata()),
                              std::move(columns), t->num_rows());
}

arrow::Result<std::unique_ptr<parquet::arrow::FileWriter>> open_parquet_writer(
    const std::shared_ptr<arrow::Schema>& schema, std::shared_ptr<arrow::io::OutputStream> sink,
    std::shared_ptr<parquet::WriterProperties> props,
    std::shared_ptr<parquet::ArrowWriterProperties> arrow_props) {
    bool fixed = false;
    for (const auto& f : schema->fields()) fixed = fixed || has_fixed_size_list(*f->type());
    if (!fixed)
        return parquet::arrow::FileWriter::Open(*schema, arrow::default_memory_pool(),
                                                std::move(sink), std::move(props),
                                                std::move(arrow_props));
    // FileWriter::Open, with the written schema's fixed-size lists as lists
    // (a fixed_size_list and a list map to the same Parquet LIST node) and
    // the ARROW:schema serialised from the schema as given.
    std::shared_ptr<parquet::SchemaDescriptor> descr;
    ARROW_RETURN_NOT_OK(parquet::arrow::ToParquetSchema(schema.get(), *props, *arrow_props, &descr));
    std::shared_ptr<const arrow::KeyValueMetadata> kv;
    if (arrow_props->store_schema()) {
        auto m = schema->metadata() ? schema->metadata()->Copy()
                                    : std::make_shared<arrow::KeyValueMetadata>();
        ARROW_ASSIGN_OR_RAISE(auto serialized,
                              arrow::ipc::SerializeSchema(*schema, arrow::default_memory_pool()));
        m->Append("ARROW:schema", arrow::util::base64_encode(serialized->ToString()));
        kv = std::move(m);
    }
    std::unique_ptr<parquet::ParquetFileWriter> base;
    PARQUET_CATCH_NOT_OK(base = parquet::ParquetFileWriter::Open(
        std::move(sink), std::static_pointer_cast<parquet::schema::GroupNode>(descr->schema_root()),
        std::move(props), std::move(kv)));
    arrow::FieldVector fields;
    for (const auto& f : schema->fields()) fields.push_back(f->WithType(fixed_lists_as_lists(f->type())));
    std::unique_ptr<parquet::arrow::FileWriter> out;
    ARROW_RETURN_NOT_OK(parquet::arrow::FileWriter::Make(
        arrow::default_memory_pool(), std::move(base), arrow::schema(std::move(fields), schema->metadata()),
        std::move(arrow_props), &out));
    return out;
}

// ── Parquet source ────────────────────────────────────────────────────────────

// ── Page-level reads (region queries) ────────────────────────────────────────
// A region query that the page index narrows to a few pages of a row group
// reads only those pages. For each flat column, the bytes of its dictionary
// page and of the data pages holding the wanted rows are read into one
// buffer (PagePlan), and Arrow's reader decodes that buffer as if it were the
// whole column chunk. PagedFile is the ParquetFileReader::Contents that
// reader runs on: for a planned (row group, leaf column) it hands out a page
// reader over the planned bytes, for any other the file's own.
// VV_REGION_PAGES: 0 turns page-level reads off (every slice reads its row
// group whole), `trace` reports each page-level read on stderr and makes a
// failed one an error instead of a fallback (the test suite uses both).
// 0 off, 1 on, 2 trace.
static int region_pages_mode() {
    static const int mode = [] {
        const char* e = std::getenv("VV_REGION_PAGES");
        if (!e) return 1;
        return !std::strcmp(e, "0") ? 0 : !std::strcmp(e, "trace") ? 2 : 1;
    }();
    return mode;
}

struct PagePlan {
    struct Pages {
        std::shared_ptr<arrow::Buffer> bytes;
        int64_t                        values = 0;   // in the data pages of `bytes`
    };
    std::mutex                           mu;
    std::map<std::pair<int, int>, Pages> pages;
};

class PagedRowGroup final : public parquet::RowGroupReader::Contents {
    std::shared_ptr<parquet::RowGroupReader> inner_;
    int                                      group_;
    std::shared_ptr<PagePlan>                plan_;
    const parquet::ReaderProperties*         props_;
    bool                                     always_compressed_;
public:
    PagedRowGroup(std::shared_ptr<parquet::RowGroupReader> inner, int group, std::shared_ptr<PagePlan> plan,
                  const parquet::ReaderProperties* props, bool always_compressed)
        : inner_(std::move(inner)), group_(group), plan_(std::move(plan)), props_(props),
          always_compressed_(always_compressed) {}
    std::unique_ptr<parquet::PageReader> GetColumnPageReader(int i) override {
        PagePlan::Pages planned;
        {
            std::lock_guard<std::mutex> lock(plan_->mu);
            if (auto it = plan_->pages.find({group_, i}); it != plan_->pages.end()) planned = it->second;
        }
        if (!planned.bytes) return inner_->GetColumnPageReader(i);
        auto stream = std::make_shared<arrow::io::BufferReader>(planned.bytes);
        const auto codec = inner_->metadata()->ColumnChunk(i)->compression();
#if ARROW_VERSION_MAJOR >= 25
        return parquet::PageReader::Open(std::move(stream), planned.values, codec, *props_,
                                         *inner_->metadata()->schema()->Column(i), always_compressed_);
#else
        return parquet::PageReader::Open(std::move(stream), planned.values, codec, *props_, always_compressed_);
#endif
    }
    const parquet::RowGroupMetaData* metadata() const override { return inner_->metadata(); }
    const parquet::ReaderProperties* properties() const override { return props_; }
};

class PagedFile final : public parquet::ParquetFileReader::Contents {
    parquet::ParquetFileReader* inner_;      // the source's reader, which outlives this one
    std::shared_ptr<PagePlan>   plan_;
    parquet::ReaderProperties   props_;
    bool                        always_compressed_;
public:
    PagedFile(parquet::ParquetFileReader* inner, std::shared_ptr<PagePlan> plan)
        : inner_(inner), plan_(std::move(plan)), props_(arrow::default_memory_pool()),
          // As Arrow's own page readers: before Arrow 3.0.0 a page header's
          // is_compressed was false even for compressed pages (ARROW-17100).
          always_compressed_(inner->metadata()->writer_version().VersionLt(
              parquet::ApplicationVersion::PARQUET_CPP_10353_FIXED_VERSION())) {}
    void Close() override {}
    std::shared_ptr<parquet::RowGroupReader> GetRowGroup(int i) override {
        return std::make_shared<parquet::RowGroupReader>(
            std::make_unique<PagedRowGroup>(inner_->RowGroup(i), i, plan_, &props_, always_compressed_));
    }
    std::shared_ptr<parquet::FileMetaData> metadata() const override { return inner_->metadata(); }
    std::shared_ptr<parquet::PageIndexReader> GetPageIndexReader() override { return inner_->GetPageIndexReader(); }
    parquet::BloomFilterReader& GetBloomFilterReader() override { return inner_->GetBloomFilterReader(); }
};

class ParquetSource : public TabularSource {
    std::unique_ptr<parquet::arrow::FileReader> reader_;
    int64_t batch_size_ = 0;   // the reader's batch size as opened (-n's)
    bool fixed_lists_ = false; // fixed-size lists read as lists (restore_fixed_lists)
    std::unordered_map<int64_t, int64_t> int96_fix_;   // Int96Plan::fix

    arrow::Status repair_int96(std::shared_ptr<arrow::Table>* t) const {
        if (int96_fix_.empty()) return arrow::Status::OK();
        std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
        for (const auto& c : (*t)->columns()) {
            arrow::ArrayVector chunks;
            for (const auto& a : c->chunks()) {
                ARROW_ASSIGN_OR_RAISE(auto d, fix_int96(a->data(), int96_fix_));
                chunks.push_back(d == a->data() ? a : arrow::MakeArray(d));
            }
            cols.push_back(std::make_shared<arrow::ChunkedArray>(std::move(chunks), c->type()));
        }
        *t = arrow::Table::Make((*t)->schema(), std::move(cols), (*t)->num_rows());
        return arrow::Status::OK();
    }
    std::shared_ptr<parquet::FileMetaData>      meta_;
    std::shared_ptr<arrow::Schema>              schema_;
    std::string                                  path_;
    std::vector<int64_t>                         chunk_start_;
    bool                                         is_lociss_ = false;
    std::string                                  lociss_assembly_;   // e.g. "hg38"
    std::string                                  lociss_species_;    // e.g. "Homo sapiens"

    // ── LociSSD region-query state ───────────────────────────────────────────
    // Populated only when cfg.region is set on a LociSSD file. A "slice" is a
    // span of rows inside one row group that is known (after row-group
    // statistics pruning) to potentially contain matches; per-row predicate
    // filtering happens inside read_chunk and produces the actual visible rows.
    struct RegionSlice {
        int      row_group;
        int64_t  off_in_rg;    // first row of the slice inside the row group
        int64_t  len;          // number of rows to consider before filtering
        FileWindow window;     // the window the slice belongs to
    };
    bool                          region_mode_ = false;
    std::vector<RegionSlice>      slices_;
    std::vector<int64_t>          slice_first_row_;  // cumulative virtual row offsets
    std::vector<int64_t>          slice_count_;      // exact post-filter rows per slice
    // The runs of matching rows (first, length) inside each slice, kept from
    // its first read (the count pass in open()) so a later read of the slice
    // does not test its rows again, and a slice with none is not decoded.
    // Not kept for a slice of more than kRunsMax runs.
    std::vector<std::vector<std::pair<int64_t, int64_t>>> slice_runs_;
    std::vector<char>             slice_runs_known_;
    std::vector<int64_t>          slice_first_match_;   // its first matching row in the row group
    static constexpr size_t       kRunsMax = 4096;
    // The rows of each slice its window can overlap, as ascending ranges
    // [first, end) of rows of the row group: the whole slice, or what is left
    // of it after dropping the pages whose Start minimum is at or past the
    // window's end and those whose End maximum is at or before its start
    // (the page index). A read of the slice returns these rows, in order.
    using RowRanges = std::vector<std::pair<int64_t, int64_t>>;
    std::vector<RowRanges>        slice_ranges_;
    // Whether the first read of a slice (the count pass: its coordinates over
    // its candidate rows) goes by page. Decided per row group: by page when
    // the pages all its slices would decode hold under a quarter of the row
    // group, else the group's coordinates are decoded once for all of them.
    std::vector<char>             slice_count_paged_;
    // Page-level reads of those ranges (see PagedFile). page_layout_: per
    // (row group, leaf column) the data pages' first rows, file offsets and
    // sizes from the OffsetIndex; empty when the column has none or cannot
    // be read by page.
    struct PageLayout {
        std::vector<int64_t> first_row, offset, size;
        int64_t              dict_offset = 0, dict_size = 0;   // the dictionary page, when size > 0
    };
    std::shared_ptr<arrow::io::RandomAccessFile>   file_;
    std::shared_ptr<PagePlan>                      page_plan_;
    std::unique_ptr<parquet::arrow::FileReader>    paged_reader_;   // declared after reader_: destroyed first
    std::map<std::pair<int, int>, PageLayout>      page_layout_;
    int64_t                       region_total_rows_ = 0;
    // Column indices we need for filtering (looked up once at open()).
    int                           j_chrom_=-1, j_start_=-1, j_end_=-1, j_mes_=-1;
    // Decoded-row-group cache for region mode. Two windows overlapping the same
    // row group, and the count pass in open() ahead of the output pass, would
    // otherwise each re-decode it. Keyed by (row_group, projected columns), it
    // holds the full row-group decode before the per-slice Slice + BED overlap
    // filter. A small LRU: a multi-window query over one row group decodes it
    // once, without pinning every touched row group in memory.
    struct RgCacheEntry {
        int                           row_group;
        std::vector<int>              need;    // projected field indices, sorted
        std::shared_ptr<arrow::Table> raw;
    };
    mutable std::vector<RgCacheEntry> rg_cache_;
    static constexpr size_t           kRgCacheMax = 4;

    static std::string fmt_size(int64_t sz) {
        char buf[32];
        if      (sz < 1024)             std::snprintf(buf,sizeof(buf),"%lld B",(long long)sz);
        else if (sz < 1024*1024)        std::snprintf(buf,sizeof(buf),"%.1f KiB",sz/1024.0);
        else if (sz < 1024LL*1024*1024) std::snprintf(buf,sizeof(buf),"%.2f MiB",sz/(1024.0*1024));
        else                            std::snprintf(buf,sizeof(buf),"%.2f GiB",sz/(1024.0*1024*1024));
        return buf;
    }

public:
    static std::string open(const std::string& path, const Config& cfg,
                             std::unique_ptr<ParquetSource>* out) {
        auto self = std::make_unique<ParquetSource>();
        self->path_ = path;

        auto maybe_file = open_input_file(path);
        if (!maybe_file.ok())
            return "Cannot open '" + path + "': " + maybe_file.status().ToString();

        parquet::ArrowReaderProperties props = parquet::default_arrow_reader_properties();
        props.set_pre_buffer(true);
        props.set_use_threads(true);   // parallel column decode within a row group
        if (cfg.head_rows > 0) props.set_batch_size(cfg.head_rows);
        self->batch_size_ = props.batch_size();

        // Larger buffered-stream window helps cold reads from spinning disks /
        // network FS by amortising small column-chunk fetches.
        parquet::ReaderProperties rdr_props(arrow::default_memory_pool());
        rdr_props.enable_buffered_stream();
        rdr_props.set_buffer_size(4 << 20);  // 4 MiB

        self->file_ = maybe_file.ValueOrDie();
        parquet::arrow::FileReaderBuilder builder;
        auto st = builder.Open(self->file_, rdr_props);
        if (!st.ok()) return "Not a valid Parquet file: " + st.ToString();
        builder.memory_pool(arrow::default_memory_pool());
        if (auto e = parquet_row_count_error(*builder.raw_reader()->metadata()); !e.empty())
            return "Not a valid Parquet file: " + e;
        Int96Plan int96 = plan_int96(*builder.raw_reader(), cfg.timestamps_us);
        if (!int96.error.empty()) return "Error reading '" + path + "': " + int96.error;
        props.set_coerce_int96_timestamp_unit(int96.unit);
        self->int96_fix_ = std::move(int96.fix);
        builder.properties(props);
        st = builder.Build(&self->reader_);
        if (!st.ok()) return "Error opening Parquet: " + st.ToString();

        self->meta_ = self->reader_->parquet_reader()->metadata();
        st = self->reader_->GetSchema(&self->schema_);
        if (!st.ok()) return "Error reading schema: " + st.ToString();
        self->fixed_lists_ = read_fixed_lists_as_lists(*self->reader_);
        // The Arrow schema's metadata comes from the stored ARROW:schema, which
        // a writer serialises before keys added at the end (vv.fingerprint):
        // add the file's keys it lacks.
        if (auto kv = self->meta_->key_value_metadata(); kv && kv->size() > 0) {
            auto merged = self->schema_->metadata() ? self->schema_->metadata()->Copy()
                                                    : std::make_shared<arrow::KeyValueMetadata>();
            const int64_t before = merged->size();
            for (int64_t i = 0; i < kv->size(); ++i)
                if (kv->key(i) != "ARROW:schema" && merged->FindKey(kv->key(i)) < 0)
                    merged->Append(kv->key(i), kv->value(i));
            if (merged->size() != before) self->schema_ = self->schema_->WithMetadata(merged);
        }

        // LociSSD detection: file-level KV metadata key `lociSSD_manifest`.
        // The derived `MaxEndSoFar` column is then hidden from display.
        std::string lociss_manifest_json;
        if (auto kv = self->meta_->key_value_metadata()) {
            if (kv->Contains("lociSSD_manifest")) {
                self->is_lociss_ = true;
                auto v = kv->Get("lociSSD_manifest");
                if (v.ok()) lociss_manifest_json = *v;
            }
        }
        if (self->is_lociss_ && !lociss_manifest_json.empty()) {
            // Genome assembly + species for the header banner (see top_banner()).
            lociss_manifest_value(lociss_manifest_json, "assembly",
                                  &self->lociss_assembly_);
            if (!lociss_manifest_value(lociss_manifest_json, "species",
                                       &self->lociss_species_) &&
                !self->lociss_assembly_.empty())
                self->lociss_species_ = assembly_to_species(self->lociss_assembly_);
        }

        int64_t acc = 0;
        for (int i = 0; i < self->meta_->num_row_groups(); ++i) {
            self->chunk_start_.push_back(acc);
            acc += self->meta_->RowGroup(i)->num_rows();
        }

        // ── Region pruning (LociSSD-aware, otherwise generic) ────────────────
        if (!cfg.windows.empty()) {
            // Parquet column statistics are indexed by *leaf* column, not Arrow
            // field: a nested column (e.g. a list) before chrom/start/end
            // shifts the two apart, so a raw field index would read the wrong
            // column's min/max and mis-prune row groups. Map field → leaf.
            auto field_to_leaf = [&](int field_idx) -> int {
                auto lv = self->arrow_to_leaf_indices({field_idx});
                return lv.empty() ? -1 : lv[0];
            };
            // Read a row group's int-column min/max from Parquet statistics.
            auto col_stats_minmax_int = [&](int rg, int field_idx,
                                            int64_t* lo, int64_t* hi) -> bool {
                int leaf = field_to_leaf(field_idx);
                auto md = self->meta_->RowGroup(rg);
                if (leaf < 0 || leaf >= md->num_columns()) return false;
                auto stats = chunk_stats(*md, leaf);
                if (!stats || !stats->HasMinMax()) return false;
                // Unsigned columns are stored in the signed physical types.
                const bool is_unsigned = md->schema()->Column(leaf)->sort_order() == parquet::SortOrder::UNSIGNED;
                if (auto s64 = std::dynamic_pointer_cast<parquet::Int64Statistics>(stats)) {
                    *lo = s64->min(); *hi = s64->max();
                    return !is_unsigned || (*lo >= 0 && *hi >= 0);
                }
                if (auto s32 = std::dynamic_pointer_cast<parquet::Int32Statistics>(stats)) {
                    *lo = is_unsigned ? (int64_t)(uint32_t)s32->min() : s32->min();
                    *hi = is_unsigned ? (int64_t)(uint32_t)s32->max() : s32->max();
                    return true;
                }
                return false;
            };
            // Read a row group's string-column min/max from Parquet statistics.
            // Used to skip row groups whose chrom range doesn't contain a
            // queried chromosome. Dictionary-encoded strings are still stored
            // physically as ByteArray statistics.
            auto col_stats_minmax_str = [&](int rg, int field_idx,
                                            std::string* lo, std::string* hi) -> bool {
                int leaf = field_to_leaf(field_idx);
                auto md = self->meta_->RowGroup(rg);
                if (leaf < 0 || leaf >= md->num_columns()) return false;
                auto stats = chunk_stats(*md, leaf);
                if (!stats || !stats->HasMinMax()) return false;
                if (auto sb = std::dynamic_pointer_cast<parquet::ByteArrayStatistics>(stats)) {
                    auto mn = sb->min(); auto mx = sb->max();
                    lo->assign(reinterpret_cast<const char*>(mn.ptr), mn.len);
                    hi->assign(reinterpret_cast<const char*>(mx.ptr), mx.len);
                    return true;
                }
                return false;
            };
            std::vector<FileWindow> windows;

            // Detect chrom/start/end columns. The user may override via
            // --region-cols (used to disambiguate non-standard names).
            GenomicCoordCols cc = detect_coord_columns(*self->schema_, cfg.region_cols);
            if (cc.chrom < 0 || cc.start < 0 || cc.end < 0) {
                if (!cfg.region_cols.empty())
                    return "region: --region-cols column(s) not found in schema";
                if (self->is_lociss_)
                    return "LociSSD file missing required columns (Chromosome / Start / End)";
                return "region: could not auto-detect chrom/start/end columns; "
                       "use --region-cols Chr,Start,End to specify them";
            }
            self->j_chrom_ = cc.chrom;
            self->j_start_ = cc.start;
            self->j_end_   = cc.end;
            // Types the row test reads (dictionary columns by their values).
            auto value_type = [&](int f) {
                auto t = self->schema_->field(f)->type();
                return t->id() == arrow::Type::DICTIONARY
                           ? static_cast<const arrow::DictionaryType&>(*t).value_type() : t;
            };
            auto unusable = [&](int f, const char* what) {
                return "region: column '" + self->schema_->field(f)->name() + "' is " +
                       self->schema_->field(f)->type()->ToString() + ", which cannot hold " + what +
                       "; name the columns with --region-cols Chr,Start,End";
            };
            const auto chrom_type = value_type(cc.chrom)->id();
            const bool chrom_int = arrow::is_integer(chrom_type);
            if (!chrom_int && !arrow::is_base_binary_like(chrom_type) && !arrow::is_binary_view_like(chrom_type))
                return unusable(cc.chrom, "chromosome names");
            for (int f : {cc.start, cc.end})
                if (const auto id = value_type(f)->id(); !arrow::is_integer(id) && !arrow::is_floating(id))
                    return unusable(f, "positions");
            // Optional: MaxEndSoFar (LociSSD only) for max-end row-group pruning.
            for (int i = 0; i < self->schema_->num_fields(); ++i)
                if (self->schema_->field(i)->name() == "MaxEndSoFar") {
                    self->j_mes_ = i; break;
                }

            // Whether row group g may hold chromosome `n`, by its statistics:
            // 0 no, 1 perhaps, 2 yes.
            auto group_has = [&](int g, const std::string& n) -> int {
                if (chrom_int) {
                    int64_t v = 0, lo = 0, hi = 0;
                    if (!chrom_number(n, &v)) return 0;
                    if (!col_stats_minmax_int(g, self->j_chrom_, &lo, &hi)) return 1;
                    return v < lo || v > hi ? 0 : v == lo || v == hi ? 2 : 1;
                }
                std::string lo, hi;
                if (!col_stats_minmax_str(g, self->j_chrom_, &lo, &hi)) return 1;
                return n < lo || n > hi ? 0 : n == lo || n == hi ? 2 : 1;
            };
            // chr1 / 1: is there a row of chromosome `n`? Read from the
            // chromosome column where the statistics do not say.
            auto file_has = [&](const std::string& n) {
                std::vector<int> perhaps;
                for (int g = 0; g < self->meta_->num_row_groups(); ++g) {
                    const int h = group_has(g, n);
                    if (h == 2) return true;
                    if (h == 1) perhaps.push_back(g);
                }
                const auto leaves = self->arrow_to_leaf_indices({self->j_chrom_});
                for (int g : perhaps) {
                    std::shared_ptr<arrow::Table> t;
                    if (!read_groups(*self->reader_, {g}, leaves, &t).ok() || !t || t->num_columns() != 1) return true;
                    for (const auto& a : t->column(0)->chunks()) {
                        const ChromTest is(*a, n);
                        for (int64_t r = 0; r < a->length(); ++r)
                            if (is(r)) return true;
                    }
                }
                return false;
            };

            int64_t virt = 0;
            // A manifest of a format_version this vv does not know is not
            // interpreted: the file is still Parquet with the coordinate
            // columns, read by the statistics of every row group.
            const int  lociss_version = lociss_format_version(lociss_manifest_json);
            const bool use_manifest   = self->is_lociss_ && lociss_format_known(lociss_version);
            if (self->is_lociss_ && !use_manifest)
                std::fprintf(stderr, "vv: %s: LociSSD manifest format_version %d is not known to this vv; "
                                     "the region is read as from plain Parquet\n",
                             path.c_str(), lociss_version);
            if (use_manifest) {
                // LociSSD path: use the manifest to locate each chromosome's
                // row range, then prune row groups by Start.min on the right
                // and End.max (MaxEndSoFar.max in a format-2 file) on the left.
                std::vector<LocissChrom> chromosomes;
                if (!parse_lociss_chromosomes(lociss_manifest_json, &chromosomes))
                    return "Cannot parse LociSSD manifest";
                auto find_chrom = [&](const std::string& name) -> const LocissChrom* {
                    for (auto& c : chromosomes) if (c.name == name) return &c;
                    return nullptr;
                };
                windows = file_windows(cfg.windows, [&](const std::string& n) -> int64_t {
                    const LocissChrom* c = find_chrom(n);
                    return c ? c->row_offset : -1;
                }, path);
                auto rg_range_for_rows = [&](int64_t row_a, int64_t row_b,
                                             int* rg_first, int* rg_last) {
                    int n_rg = self->meta_->num_row_groups();
                    *rg_first = n_rg; *rg_last = -1;
                    for (int g = 0; g < n_rg; ++g) {
                        int64_t a = self->chunk_start_[g];
                        int64_t b = a + self->meta_->RowGroup(g)->num_rows();
                        if (b <= row_a || a >= row_b) continue;
                        if (g < *rg_first) *rg_first = g;
                        if (g > *rg_last)  *rg_last  = g;
                    }
                };
                for (const auto& w : windows) {
                    const LocissChrom* c = find_chrom(w.chrom);
                    if (!c) continue;
                    int64_t row_a = c->row_offset;
                    int64_t row_b = c->row_offset + c->rows;
                    int rg_first, rg_last;
                    rg_range_for_rows(row_a, row_b, &rg_first, &rg_last);
                    if (rg_last < rg_first) continue;
                    int64_t qs = w.start, qe = w.end;
                    for (int g = rg_first; g <= rg_last; ++g) {
                        int64_t lo = INT64_MIN, hi = INT64_MAX;
                        if (qe != INT64_MAX &&
                            col_stats_minmax_int(g, self->j_start_, &lo, &hi) &&
                            lo >= qe) continue;
                        if (qs != INT64_MIN && self->j_mes_ >= 0 &&
                            col_stats_minmax_int(g, self->j_mes_, &lo, &hi) &&
                            hi <= qs) continue;
                        // No row of the group ends after the window's start
                        // (format 3 has no MaxEndSoFar; the group's rows of
                        // other chromosomes can only raise the maximum).
                        if (qs != INT64_MIN &&
                            col_stats_minmax_int(g, self->j_end_, &lo, &hi) &&
                            hi <= qs) continue;
                        int64_t rg_a = self->chunk_start_[g];
                        int64_t rg_b = rg_a + self->meta_->RowGroup(g)->num_rows();
                        int64_t slice_a = std::max(rg_a, row_a);
                        int64_t slice_b = std::min(rg_b, row_b);
                        if (slice_b <= slice_a) continue;
                        RegionSlice s;
                        s.row_group = g;
                        s.off_in_rg = slice_a - rg_a;
                        s.len       = slice_b - slice_a;
                        s.window    = w;
                        self->slice_first_row_.push_back(virt);
                        virt += s.len;
                        self->slices_.push_back(std::move(s));
                    }
                }
            } else {
                // Generic Parquet: no manifest. Enumerate every row group and
                // prune by per-group statistics. Reading the whole row group
                // and applying the per-row predicate inside read_chunk is
                // always correct — pruning is best-effort.
                int n_rg = self->meta_->num_row_groups();
                std::unordered_map<std::string, bool> known;     // many windows, few chromosomes
                windows = file_windows(cfg.windows, [&](const std::string& n) -> int64_t {
                    auto [it, fresh] = known.try_emplace(n, false);
                    if (fresh) it->second = file_has(n);
                    return it->second ? 0 : -1;
                }, path);
                for (const auto& w : windows) {
                    for (int g = 0; g < n_rg; ++g) {
                        if (group_has(g, w.chrom) == 0) continue;
                        // Start.min vs window end
                        int64_t lo = INT64_MIN, hi = INT64_MAX;
                        if (w.end != INT64_MAX &&
                            col_stats_minmax_int(g, self->j_start_, &lo, &hi) &&
                            lo >= w.end) continue;
                        // End.max vs window start (best-effort: only useful if
                        // intervals are short relative to the row group; a
                        // sorted-by-Start file is most likely to benefit).
                        if (w.start != INT64_MIN &&
                            col_stats_minmax_int(g, self->j_end_, &lo, &hi) &&
                            hi <= w.start) continue;

                        RegionSlice s;
                        s.row_group = g;
                        s.off_in_rg = 0;
                        s.len       = self->meta_->RowGroup(g)->num_rows();
                        s.window    = w;
                        self->slice_first_row_.push_back(virt);
                        virt += s.len;
                        self->slices_.push_back(std::move(s));
                    }
                }
            }
            self->region_total_rows_ = virt;
            self->region_mode_       = true;

            // The slice lengths above are only row-group/manifest-pruned bounds;
            // read_chunk further applies the per-row overlap predicate, so they
            // over-report the visible rows — badly for plain Parquet, where a
            // slice spans a whole row group. Run that same filter once per slice
            // (single-column projection) to record the exact counts, so
            // total_rows() / chunk_meta() agree with read_chunk and the
            // TUI/table view shows no phantom trailing rows.
            // Narrow each slice by the page index, and set up the reader that
            // decodes single pages (PagedFile) for the slices it leaves small.
            if (region_pages_mode() != 0) {
                self->page_plan_ = std::make_shared<PagePlan>();
                try {
                    auto paged = std::make_unique<parquet::ParquetFileReader>();
                    paged->Open(std::make_unique<PagedFile>(self->reader_->parquet_reader(), self->page_plan_));
                    parquet::ArrowReaderProperties paged_props = props;
                    paged_props.set_pre_buffer(false);    // PreBuffer needs Arrow's own Contents
                    paged_props.set_use_threads(false);   // one column a read
                    // The Result-returning Make arrived in Arrow 23.0.0, when
                    // the Status one was deprecated.
#if ARROW_VERSION_MAJOR >= 23
                    auto made = parquet::arrow::FileReader::Make(arrow::default_memory_pool(), std::move(paged),
                                                                 paged_props);
                    if (made.ok()) self->paged_reader_ = std::move(*made);
#else
                    if (!parquet::arrow::FileReader::Make(arrow::default_memory_pool(), std::move(paged),
                                                          paged_props, &self->paged_reader_).ok())
                        self->paged_reader_.reset();
#endif
                } catch (const std::exception&) {
                    self->paged_reader_.reset();
                }
                self->slice_ranges_.reserve(self->slices_.size());
                for (const auto& sl : self->slices_) self->slice_ranges_.push_back(self->candidate_ranges(sl));
                std::vector<int> coords{self->j_chrom_, self->j_start_, self->j_end_};
                std::sort(coords.begin(), coords.end());
                coords.erase(std::unique(coords.begin(), coords.end()), coords.end());
                std::map<int, int64_t> group_rows;       // row group → rows its slices decode by page, -1: cannot
                for (size_t i = 0; i < self->slices_.size(); ++i) {
                    const int g = self->slices_[i].row_group;
                    const int64_t rows = self->slice_ranges_[i].empty() ? 0
                                         : self->paged_rows(g, coords, self->slice_ranges_[i]);
                    auto [it, fresh] = group_rows.try_emplace(g, 0);
                    if (rows < 0 || it->second < 0) it->second = -1;
                    else                            it->second += rows;
                }
                self->slice_count_paged_.assign(self->slices_.size(), 0);
                for (size_t i = 0; i < self->slices_.size(); ++i) {
                    const int g = self->slices_[i].row_group;
                    const int64_t rows = group_rows[g];
                    self->slice_count_paged_[i] =
                        rows >= 0 && rows * 4 <= self->meta_->RowGroup(g)->num_rows() * (int64_t)coords.size();
                }
            }

            // The slices are counted in row-group order, whatever the order of
            // the windows, so each row group's coordinates are decoded once.
            self->slice_count_.assign(self->slices_.size(), 0);
            self->slice_runs_.assign(self->slices_.size(), {});
            self->slice_runs_known_.assign(self->slices_.size(), 0);
            self->slice_first_match_.assign(self->slices_.size(), 0);
            std::vector<size_t> by_group(self->slices_.size());
            for (size_t i = 0; i < by_group.size(); ++i) by_group[i] = i;
            std::stable_sort(by_group.begin(), by_group.end(), [&](size_t a, size_t b) {
                return self->slices_[a].row_group < self->slices_[b].row_group;
            });
            for (size_t i : by_group) {
                std::shared_ptr<arrow::Table> t;
                if (auto st = self->read_chunk((int)i, {self->j_chrom_}, &t); !st.ok()) return st.ToString();
                if (t) self->slice_count_[i] = t->num_rows();
            }
            self->order_slices();
        }

        *out = std::move(self);
        return "";
    }

    // After the count pass: drop the slices without a matching row and put the
    // others in the order of their first one, so the rows of a sorted file come
    // in its order whatever the order of the windows.
    void order_slices() {
        std::vector<size_t> keep;
        for (size_t i = 0; i < slices_.size(); ++i)
            if (slice_count_[i] > 0) keep.push_back(i);
        std::stable_sort(keep.begin(), keep.end(), [&](size_t a, size_t b) {
            return std::pair(slices_[a].row_group, slice_first_match_[a]) <
                   std::pair(slices_[b].row_group, slice_first_match_[b]);
        });
        auto pick = [&](auto& v) {
            if (v.size() != slices_.size()) return;     // no page index: not filled
            std::remove_reference_t<decltype(v)> w;
            for (size_t i : keep) w.push_back(std::move(v[i]));
            v = std::move(w);
        };
        pick(slice_count_);
        pick(slice_runs_);
        pick(slice_runs_known_);
        pick(slice_ranges_);
        pick(slice_count_paged_);
        pick(slice_first_match_);
        std::vector<RegionSlice> s;
        for (size_t i : keep) s.push_back(std::move(slices_[i]));
        slices_ = std::move(s);
        slice_first_row_.assign(slices_.size(), 0);
        region_total_rows_ = 0;
        for (size_t i = 0; i < slices_.size(); ++i) {
            slice_first_row_[i] = region_total_rows_;
            region_total_rows_ += slice_count_[i];
        }
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    bool region_applied() const override { return region_mode_; }
    int64_t total_rows() const override {
        // Region mode: the exact post-filter total (computed at open by running
        // the overlap predicate once per slice), so it matches the rows
        // read_chunk actually yields.
        return region_mode_ ? region_total_rows_ : meta_->num_rows();
    }
    int     num_chunks() const override {
        return region_mode_ ? (int)slices_.size() : meta_->num_row_groups();
    }
    ChunkMeta chunk_meta(int i) const override {
        if (region_mode_) return {slice_first_row_[i], slice_count_[i]};
        return {chunk_start_[i], meta_->RowGroup(i)->num_rows()};
    }
    // A flat column's row-group statistics, as typed Arrow min / max
    // (StatisticsAsScalars reads the logical type: unsigned, dates, units).
    // A chunk in region mode is a slice of a row group, whose statistics
    // still bound it. Nested columns have no statistics of their own.
    bool chunk_bounds(int chunk, int col, ChunkBounds* out) override {
        if (chunk < 0 || chunk >= num_chunks() || col < 0) return false;
        const auto& manifest = reader_->manifest();
        if (col >= (int)manifest.schema_fields.size() || !manifest.schema_fields[col].is_leaf())
            return false;
        const int rg = region_mode_ ? slices_[chunk].row_group : chunk;
        std::shared_ptr<parquet::RowGroupMetaData> rgm;
        try { rgm = meta_->RowGroup(rg); } catch (const std::exception&) { return false; }
        auto st = chunk_stats(*rgm, manifest.schema_fields[col].column_index);
        if (!st) return false;
        out->num_rows = rgm->num_rows();
        if (st->HasNullCount()) out->null_count = st->null_count();
        if (st->HasMinMax()) {
            std::shared_ptr<arrow::Scalar> lo, hi;
            if (parquet::arrow::StatisticsAsScalars(*st, &lo, &hi).ok() && lo && hi &&
                lo->type->Equals(*hi->type)) {
                std::unique_ptr<arrow::ArrayBuilder> b;
                if (arrow::MakeBuilder(arrow::default_memory_pool(), lo->type, &b).ok() &&
                    b->AppendScalar(*lo).ok() && b->AppendScalar(*hi).ok()) {
                    std::shared_ptr<arrow::Array> a;
                    if (b->Finish(&a).ok()) out->minmax = std::move(a);
                }
            }
        }
        return out->minmax || out->null_count >= 0;
    }
    // ReadRowGroups / GetRecordBatchReader take Parquet *leaf* column indices,
    // not Arrow top-level field indices. For nested types (struct/list/map)
    // a single Arrow field may span multiple leaves — passing the wrong index
    // count yields a partial table and crashes later. Walk the manifest to
    // expand Arrow field indices to the full set of leaf column indices.
    // Field `field`'s leaf column when it is one flat column (no list, no
    // struct children), so a row is a value in every page; -1 otherwise.
    int flat_leaf(int field) const {
        const auto& m = reader_->manifest();
        if (field < 0 || field >= (int)m.schema_fields.size()) return -1;
        const auto& sf = m.schema_fields[(size_t)field];
        if (!sf.is_leaf() || sf.column_index < 0 || sf.column_index >= meta_->num_columns()) return -1;
        return meta_->schema()->Column(sf.column_index)->max_repetition_level() == 0 ? sf.column_index : -1;
    }
    // Where the data pages of a column chunk are (its OffsetIndex), checked
    // against the row group and the file; empty when there is no index, the
    // column is encrypted, or the index is not consistent.
    const PageLayout& page_layout(int g, int leaf) {
        auto [it, fresh] = page_layout_.try_emplace({g, leaf});
        if (!fresh) return it->second;
        PageLayout pl;
        try {
            const auto rgm = meta_->RowGroup(g);
            const auto col = rgm->ColumnChunk(leaf);
            const int64_t rows = rgm->num_rows();
            const int64_t file_size = file_ ? file_->GetSize().ValueOr(-1) : -1;
            auto pir = reader_->parquet_reader()->GetPageIndexReader();
            auto rgi = pir ? pir->RowGroup(g) : nullptr;
            auto oi  = rgi ? rgi->GetOffsetIndex(leaf) : nullptr;
            if (oi && file_size > 0 && !col->crypto_metadata() && !oi->page_locations().empty()) {
                bool ok = oi->page_locations().front().first_row_index == 0;
                int64_t prev_row = -1, prev_end = 0;
                for (const auto& loc : oi->page_locations()) {
                    ok = ok && loc.first_row_index > prev_row && loc.first_row_index < rows &&
                         loc.compressed_page_size > 0 && loc.offset >= prev_end &&
                         loc.offset <= file_size - loc.compressed_page_size;
                    pl.first_row.push_back(loc.first_row_index);
                    pl.offset.push_back(loc.offset);
                    pl.size.push_back(loc.compressed_page_size);
                    prev_row = loc.first_row_index;
                    prev_end = loc.offset + loc.compressed_page_size;
                }
                // What precedes the first data page in the chunk is its
                // dictionary page; the chunk starts where Arrow's reader
                // starts it.
                int64_t start = col->data_page_offset();
                if (col->has_dictionary_page() && col->dictionary_page_offset() > 0 &&
                    start > col->dictionary_page_offset())
                    start = col->dictionary_page_offset();
                if (ok && start > 0 && start < pl.offset[0]) {
                    pl.dict_offset = start;
                    pl.dict_size   = pl.offset[0] - start;
                } else if (start != pl.offset[0]) {
                    ok = false;
                }
                if (!ok) pl = PageLayout{};
            }
        } catch (const std::exception&) {
            pl = PageLayout{};
        }
        it->second = std::move(pl);
        return it->second;
    }
    // The minimum and maximum of each data page of an integer coordinate
    // column (its ColumnIndex), for the pages that have no nulls; empty when
    // the column has no page index or is not a plain integer.
    struct CoordPages {
        std::vector<int64_t> first_row, lo, hi;
        std::vector<char>    known;
    };
    std::map<std::pair<int, int>, CoordPages> coord_pages_;
    const CoordPages& coord_pages(int g, int field) {
        auto [it, fresh] = coord_pages_.try_emplace({g, field});
        if (!fresh) return it->second;
        CoordPages cp;
        try {
            const int leaf = flat_leaf(field);
            const auto id = schema_->field(field)->type()->id();
            const bool is_signed = id == arrow::Type::INT8 || id == arrow::Type::INT16 ||
                                   id == arrow::Type::INT32 || id == arrow::Type::INT64;
            const bool is_small_unsigned = id == arrow::Type::UINT8 || id == arrow::Type::UINT16 ||
                                           id == arrow::Type::UINT32;
            const PageLayout* pl = leaf >= 0 && (is_signed || is_small_unsigned) ? &page_layout(g, leaf) : nullptr;
            if (pl && !pl->first_row.empty()) {
                const auto physical = meta_->schema()->Column(leaf)->physical_type();
                const size_t width = physical == parquet::Type::INT32 ? 4 : physical == parquet::Type::INT64 ? 8 : 0;
                auto rgi = reader_->parquet_reader()->GetPageIndexReader()->RowGroup(g);
                auto ci  = rgi ? rgi->GetColumnIndex(leaf) : nullptr;
                const size_t np = pl->first_row.size();
                if (ci && width && ci->has_null_counts() && ci->null_pages().size() == np &&
                    ci->encoded_min_values().size() == np && ci->encoded_max_values().size() == np &&
                    ci->null_counts().size() == np) {
                    auto value = [&](const std::string& b) -> int64_t {
                        if (width == 8) { int64_t v; std::memcpy(&v, b.data(), 8); return v; }
                        int32_t v;
                        std::memcpy(&v, b.data(), 4);
                        return is_small_unsigned ? (int64_t)(uint32_t)v : (int64_t)v;
                    };
                    cp.first_row = pl->first_row;
                    cp.lo.assign(np, 0); cp.hi.assign(np, 0); cp.known.assign(np, 0);
                    for (size_t k = 0; k < np; ++k) {
                        const std::string& lo = ci->encoded_min_values()[k];
                        const std::string& hi = ci->encoded_max_values()[k];
                        if (ci->null_pages()[k] || ci->null_counts()[k] != 0 || lo.size() != width || hi.size() != width)
                            continue;
                        cp.lo[k] = value(lo); cp.hi[k] = value(hi); cp.known[k] = 1;
                    }
                }
            }
        } catch (const std::exception&) {
            cp = CoordPages{};
        }
        it->second = std::move(cp);
        return it->second;
    }
    // The rows of a slice left after dropping the pages its window cannot
    // overlap (see slice_ranges_). A page with a null coordinate is kept.
    RowRanges candidate_ranges(const RegionSlice& s) {
        const int64_t A = s.off_in_rg, B = A + s.len;
        RowRanges all;
        if (B > A) all.emplace_back(A, B);
        const int64_t rg_rows = meta_->RowGroup(s.row_group)->num_rows();
        auto kept = [&](int field, bool is_start) -> RowRanges {
            if (is_start ? s.window.end == INT64_MAX : s.window.start == INT64_MIN) return all;
            const CoordPages& cp = coord_pages(s.row_group, field);
            const size_t np = cp.first_row.size();
            if (np == 0) return all;
            RowRanges v;
            for (size_t k = 0; k < np; ++k) {
                const int64_t a = std::max(A, cp.first_row[k]);
                const int64_t b = std::min(B, k + 1 < np ? cp.first_row[k + 1] : rg_rows);
                if (b <= a) continue;
                if (cp.known[k] && (is_start ? cp.lo[k] >= s.window.end : cp.hi[k] <= s.window.start)) continue;
                if (!v.empty() && v.back().second == a) v.back().second = b;
                else                                    v.emplace_back(a, b);
            }
            return v;
        };
        const RowRanges x = kept(j_start_, true), y = kept(j_end_, false);
        RowRanges out;
        for (size_t i = 0, j = 0; i < x.size() && j < y.size();) {
            const int64_t a = std::max(x[i].first, y[j].first), b = std::min(x[i].second, y[j].second);
            if (b > a) {
                if (!out.empty() && out.back().second == a) out.back().second = b;
                else                                        out.emplace_back(a, b);
            }
            (x[i].second < y[j].second) ? ++i : ++j;
        }
        return out;
    }
    // The rows `ranges` of row group g, fields `need`, decoded from only the
    // pages that hold them. Every field must be flat with a page layout
    // (paged_rows() >= 0); an error means the caller reads the row group
    // whole.
    // The data page that holds a row, and the rows of a page.
    static size_t page_of(const PageLayout& pl, int64_t row) {
        return (size_t)(std::upper_bound(pl.first_row.begin(), pl.first_row.end(), row) - pl.first_row.begin()) - 1;
    }
    static int64_t page_rows(const PageLayout& pl, size_t k, int64_t rg_rows) {
        return (k + 1 < pl.first_row.size() ? pl.first_row[k + 1] : rg_rows) - pl.first_row[k];
    }
    // The rows a page-level read of `ranges` decodes, summed over the fields
    // `need` (each decodes whole pages); -1 when a field cannot be read by
    // page.
    int64_t paged_rows(int g, const std::vector<int>& need, const RowRanges& ranges) {
        if (!paged_reader_) return -1;
        const int64_t rg_rows = meta_->RowGroup(g)->num_rows();
        int64_t total = 0;
        for (int f : need) {
            const int leaf = flat_leaf(f);
            if (leaf < 0) return -1;
            const PageLayout& pl = page_layout(g, leaf);
            if (pl.first_row.empty()) return -1;
            size_t next = 0;              // pages before it are counted
            for (const auto& r : ranges)
                for (size_t k = std::max(next, page_of(pl, r.first)); k <= page_of(pl, r.second - 1); ++k) {
                    total += page_rows(pl, k, rg_rows);
                    next = k + 1;
                }
        }
        return total;
    }
    arrow::Status read_paged(int g, const std::vector<int>& need, const RowRanges& ranges,
                             std::shared_ptr<arrow::Table>* out) {
        const int64_t rg_rows = meta_->RowGroup(g)->num_rows();
        arrow::ChunkedArrayVector columns;
        arrow::FieldVector        fields;
        int64_t                   total = 0;
        for (const auto& r : ranges) total += r.second - r.first;
        for (int f : need) {
            const int leaf = flat_leaf(f);
            const PageLayout& pl = page_layout(g, leaf);
            const size_t np = pl.first_row.size();
            std::vector<char> keep(np, 0);
            for (const auto& r : ranges)
                for (size_t k = page_of(pl, r.first); k <= page_of(pl, r.second - 1); ++k) keep[k] = 1;
            // Rows of kept pages before each page: where a row lands in the
            // column that comes back.
            std::vector<int64_t> before(np + 1, 0);
            int64_t bytes = pl.dict_size;
            for (size_t k = 0; k < np; ++k) {
                before[k + 1] = before[k] + (keep[k] ? page_rows(pl, k, rg_rows) : 0);
                if (keep[k]) bytes += pl.size[k];
            }
            if (bytes > (int64_t{256} << 20)) return arrow::Status::CapacityError("pages of ", bytes, " bytes");
            ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(bytes));
            int64_t at = 0;
            auto read_run = [&](int64_t off, int64_t len) -> arrow::Status {
                ARROW_ASSIGN_OR_RAISE(const int64_t got, file_->ReadAt(off, len, buf->mutable_data() + at));
                if (got != len) return arrow::Status::IOError("short read of a data page");
                at += len;
                return arrow::Status::OK();
            };
            if (pl.dict_size > 0) ARROW_RETURN_NOT_OK(read_run(pl.dict_offset, pl.dict_size));
            for (size_t k = 0; k < np;) {
                if (!keep[k]) { ++k; continue; }
                size_t e = k;                 // kept pages k..e that are adjacent in the file: one read
                while (e + 1 < np && keep[e + 1] && pl.offset[e] + pl.size[e] == pl.offset[e + 1]) ++e;
                ARROW_RETURN_NOT_OK(read_run(pl.offset[k], pl.offset[e] + pl.size[e] - pl.offset[k]));
                k = e + 1;
            }
            {
                std::lock_guard<std::mutex> lock(page_plan_->mu);
                page_plan_->pages[{g, leaf}] = PagePlan::Pages{std::shared_ptr<arrow::Buffer>(std::move(buf)), before[np]};
            }
            std::shared_ptr<arrow::Table> t;
            arrow::Status st;
            try {
#if ARROW_VERSION_MAJOR >= 24
                auto res = paged_reader_->ReadRowGroups({g}, {leaf});
                st = res.status();
                if (st.ok()) t = *res;
#else
                st = paged_reader_->ReadRowGroups({g}, {leaf}, &t);
#endif
            } catch (const std::exception& e) {
                st = arrow::Status::IOError(e.what());
            }
            {
                std::lock_guard<std::mutex> lock(page_plan_->mu);
                page_plan_->pages.erase({g, leaf});
            }
            ARROW_RETURN_NOT_OK(st);
            if (!t || t->num_columns() != 1 || t->num_rows() != before[np])
                return arrow::Status::Invalid("pages hold ", t ? t->num_rows() : -1, " rows, the page index says ", before[np]);
            const auto col = t->column(0);
            arrow::ArrayVector pieces;
            for (const auto& r : ranges) {
                const size_t k = page_of(pl, r.first);
                const auto part = col->Slice(before[k] + (r.first - pl.first_row[k]), r.second - r.first);
                pieces.insert(pieces.end(), part->chunks().begin(), part->chunks().end());
            }
            columns.push_back(std::make_shared<arrow::ChunkedArray>(std::move(pieces), col->type()));
            fields.push_back(t->schema()->field(0));
        }
        auto table = arrow::Table::Make(arrow::schema(std::move(fields)), std::move(columns), total);
        ARROW_RETURN_NOT_OK(table->Validate());
        *out = std::move(table);
        return arrow::Status::OK();
    }

    std::vector<int> arrow_to_leaf_indices(const std::vector<int>& arrow_cols) const {
        const auto& manifest = reader_->manifest();
        std::vector<int> leaves;
        std::function<void(const parquet::arrow::SchemaField&)> walk =
            [&](const parquet::arrow::SchemaField& sf) {
                if (sf.is_leaf()) { leaves.push_back(sf.column_index); return; }
                for (const auto& ch : sf.children) walk(ch);
            };
        for (int idx : arrow_cols) {
            if (idx >= 0 && idx < (int)manifest.schema_fields.size())
                walk(manifest.schema_fields[idx]);
        }
        return leaves;
    }
    // A dictionary column's indices within its dictionary. The Parquet
    // reader does not check them: a corrupt file gave an index past the
    // dictionary, which --sort's gather then read beyond the buffer.
    static arrow::Status check_dictionaries(const arrow::Table& t) {
        for (int c = 0; c < t.num_columns(); ++c) {
            if (t.column(c)->type()->id() != arrow::Type::DICTIONARY) continue;
            for (const auto& ch : t.column(c)->chunks()) {
                const auto& d = static_cast<const arrow::DictionaryArray&>(*ch);
                const int64_t n = d.dictionary()->length();
                for (int64_t r = 0; r < d.length(); ++r) {
                    if (d.IsNull(r)) continue;
                    const int64_t k = d.GetValueIndex(r);
                    if (k < 0 || k >= n)
                        return arrow::Status::Invalid("column '", t.field(c)->name(), "': dictionary index ",
                                                      k, " outside its ", n, " values (a corrupt file)");
                }
            }
        }
        return arrow::Status::OK();
    }

    arrow::Status read_chunk(int i, const std::vector<int>& cols,
                              std::shared_ptr<arrow::Table>* out) override {
        if (!region_mode_) {
            // The Result-returning ReadRowGroups overload landed in Arrow 24.0.0
            // (when the Status one was deprecated); the static build still pins
            // Arrow 23.0.1, so keep the old call there.
#if ARROW_VERSION_MAJOR >= 24
            ARROW_ASSIGN_OR_RAISE(
                *out, reader_->ReadRowGroups({i}, arrow_to_leaf_indices(cols)));
#else
            ARROW_RETURN_NOT_OK(reader_->ReadRowGroups({i}, arrow_to_leaf_indices(cols), out));
#endif
            if (fixed_lists_) { ARROW_ASSIGN_OR_RAISE(*out, restore_fixed_lists(*out, *schema_)); }
            ARROW_RETURN_NOT_OK(repair_int96(out));
            return check_dictionaries(**out);
        }

        // Region mode: read the full row group of the slice, slice it to the
        // pruned row range, then apply the BED-style overlap predicate
        //   chrom == w.chrom AND start < w.end AND end > w.start
        // per row. Works for both LociSSD (row range bounded by the
        // manifest) and plain Parquet (the slice spans the whole row group
        // and chrom-mismatched rows are rejected by the predicate).
        // The caller may have asked for only a projection of columns; we
        // always read chrom/start/end for the predicate, then return only
        // the projected columns.
        const RegionSlice& s = slices_[i];
        auto empty_table = [&] {
            std::vector<std::shared_ptr<arrow::ChunkedArray>> empty_cols;
            arrow::FieldVector empty_fields;
            for (int c : cols) {
                empty_cols.push_back(std::make_shared<arrow::ChunkedArray>(
                    arrow::ArrayVector{}, schema_->field(c)->type()));
                empty_fields.push_back(schema_->field(c));
            }
            return arrow::Table::Make(arrow::schema(empty_fields), empty_cols, 0);
        };
        const bool runs_known = (size_t)i < slice_runs_known_.size() && slice_runs_known_[(size_t)i];
        if (runs_known && slice_runs_[(size_t)i].empty()) {
            *out = empty_table();
            return arrow::Status::OK();
        }
        // The rows to read, as ranges of the row group: the rows already
        // found to match when the slice has been read before, else the
        // candidates — the slice, or what the page index leaves of it — which
        // are then tested row by row.
        const RowRanges whole{{s.off_in_rg, s.off_in_rg + s.len}};
        const RowRanges& candidate = (size_t)i < slice_ranges_.size() ? slice_ranges_[(size_t)i] : whole;
        RowRanges matched;
        if (runs_known) {
            // A run is a stretch of the candidate rows laid end to end.
            size_t  c = 0;
            int64_t before = 0;           // candidate rows in the ranges before c
            for (auto [first, len] : slice_runs_[(size_t)i]) {
                while (len > 0 && c < candidate.size()) {
                    const int64_t size = candidate[c].second - candidate[c].first;
                    if (first >= before + size) { before += size; ++c; continue; }
                    const int64_t a = candidate[c].first + (first - before);
                    const int64_t n = std::min(len, candidate[c].second - a);
                    if (!matched.empty() && matched.back().second == a) matched.back().second = a + n;
                    else                                                matched.emplace_back(a, a + n);
                    first += n;
                    len   -= n;
                }
            }
        }
        const RowRanges& ranges = runs_known ? matched : candidate;
        int64_t n_read = 0;
        for (const auto& r : ranges) n_read += r.second - r.first;
        if (n_read <= 0) {
            if ((size_t)i < slice_runs_known_.size()) slice_runs_known_[(size_t)i] = 1;
            *out = empty_table();
            return arrow::Status::OK();
        }

        // The columns to read: the requested ones, and Chromosome / Start /
        // End for the row test when the rows are not known yet.
        std::set<int> need_set(cols.begin(), cols.end());
        if (!runs_known) {
            need_set.insert(j_chrom_);
            need_set.insert(j_start_);
            need_set.insert(j_end_);
        }
        std::vector<int> need(need_set.begin(), need_set.end());
        const bool count_read = !runs_known && need.size() <= 3 && cols.size() == 1 && cols[0] == j_chrom_;

        std::shared_ptr<arrow::Table> raw, paged;
        // Reuse a cached decode when a prior slice needed the same
        // (row_group, columns); move the hit to the front (LRU).
        for (size_t k = 0; k < rg_cache_.size(); ++k) {
            if (rg_cache_[k].row_group == s.row_group && rg_cache_[k].need == need) {
                raw = rg_cache_[k].raw;
                if (k != 0)
                    std::rotate(rg_cache_.begin(), rg_cache_.begin() + k,
                                rg_cache_.begin() + k + 1);
                break;
            }
        }
        // Otherwise the rows are decoded from their pages alone when that is
        // the smaller job: for the count pass as decided per row group in
        // open(), else when the pages hold under an eighth of the row group's
        // rows. A failed page read falls back to the whole row group.
        const int64_t rg_rows = meta_->RowGroup(s.row_group)->num_rows();
        if (!raw && paged_reader_) {
            bool by_page = false;
            if (count_read && (size_t)i < slice_count_paged_.size()) {
                by_page = slice_count_paged_[(size_t)i];
            } else {
                const int64_t rows = paged_rows(s.row_group, need, ranges);
                by_page = rows >= 0 && rows * 8 <= rg_rows * (int64_t)need.size();
            }
            if (by_page) {
                auto pst = read_paged(s.row_group, need, ranges, &paged);
                if (pst.ok()) pst = repair_int96(&paged);
                if (pst.ok()) pst = check_dictionaries(*paged);
                if (region_pages_mode() == 2) {
                    if (!pst.ok()) return pst;
                    std::fprintf(stderr, "vv: region: row group %d: %lld of %lld rows from pages\n", s.row_group,
                                 (long long)n_read, (long long)rg_rows);
                }
                if (!pst.ok()) paged.reset();
            }
        }
        if (!raw && !paged) {
#if ARROW_VERSION_MAJOR >= 24
            ARROW_ASSIGN_OR_RAISE(raw, reader_->ReadRowGroups(
                {s.row_group}, arrow_to_leaf_indices(need)));
#else
            ARROW_RETURN_NOT_OK(reader_->ReadRowGroups(
                {s.row_group}, arrow_to_leaf_indices(need), &raw));
#endif
            if (fixed_lists_) { ARROW_ASSIGN_OR_RAISE(raw, restore_fixed_lists(raw, *schema_)); }
            ARROW_RETURN_NOT_OK(repair_int96(&raw));
            ARROW_RETURN_NOT_OK(check_dictionaries(*raw));
            rg_cache_.insert(rg_cache_.begin(),
                             RgCacheEntry{s.row_group, need, raw});
            if (rg_cache_.size() > kRgCacheMax) rg_cache_.pop_back();
        }
        // Slice to the rows to read. (The cached table is the full row group;
        // Slice returns a view and never mutates it.)
        if (paged) {
            raw = std::move(paged);
        } else if (ranges.size() == 1) {
            raw = raw->Slice(ranges[0].first, ranges[0].second - ranges[0].first);
        } else {
            std::vector<std::shared_ptr<arrow::Table>> parts;
            for (const auto& r : ranges) parts.push_back(raw->Slice(r.first, r.second - r.first));
            ARROW_ASSIGN_OR_RAISE(raw, arrow::ConcatenateTables(parts));
        }
        // Locate the columns *within the projected table*.
        auto col_in_raw = [&](int field_idx) -> int {
            for (size_t k = 0; k < need.size(); ++k)
                if (need[k] == field_idx) return (int)k;
            return -1;
        };
        // Project down to just the originally-requested columns.
        auto project = [&](const std::shared_ptr<arrow::Table>& ft) {
            std::vector<std::shared_ptr<arrow::ChunkedArray>> out_cols;
            arrow::FieldVector out_fields;
            for (int c : cols) {
                out_cols.push_back(ft->column(col_in_raw(c)));
                out_fields.push_back(schema_->field(c));
            }
            *out = arrow::Table::Make(arrow::schema(out_fields), out_cols, ft->num_rows());
            return arrow::Status::OK();
        };
        // Rows found to match on an earlier read are all there is to return.
        if (runs_known) return project(raw);

        // The row test below reads each coordinate column as one array.
        for (int c = 0; c < raw->num_columns(); ++c)
            if (raw->column(c)->num_chunks() != 1) {
                ARROW_ASSIGN_OR_RAISE(raw, raw->CombineChunks());
                break;
            }
        int p_chrom = col_in_raw(j_chrom_);
        int p_start = col_in_raw(j_start_);
        int p_end   = col_in_raw(j_end_);
        if (p_chrom < 0 || p_start < 0 || p_end < 0)
            return arrow::Status::Invalid("region: required columns missing");

        // BED-style half-open overlap predicate
        //   chrom == w.chrom AND start < w.end AND end > w.start
        // applied by walking rows and collecting contiguous runs of matches.
        // Avoids depending on Arrow compute kernels (pruned by --gc-sections
        // in the static build). Built by slicing + concatenating the
        // original table — works for every Arrow type the data may carry.
        const int64_t n_rows = raw->num_rows();
        auto chrom_arr = raw->column(p_chrom)->chunk(0);
        auto start_arr = raw->column(p_start)->chunk(0);
        auto end_arr   = raw->column(p_end)->chunk(0);
        // chunk(0) is safe here: ReadRowGroups returns a single chunk per
        // column, and Slice() shares the chunking. (`raw->Slice` may break
        // multi-chunk inputs but ReadRowGroups produces single-chunk
        // tables.) Defend against the unexpected:
        const ChromTest chrom_is(*chrom_arr, s.window.chrom);
        // Genomic coordinate columns use whatever integer width is most
        // compact (UInt32 is common for positions) and may be dictionary-
        // encoded. Reading only Int32/Int64 returned 0 for every other type,
        // which made the window test (en <= w.start) reject every row and
        // silently empty the region result.
        // Float positions (a pandas column that had a gap) round towards the
        // side that keeps the comparison with a whole-number bound the same.
        auto plain_int = [](const arrow::Array& a, int64_t r, bool up) -> int64_t {
            auto whole = [up](double v) -> int64_t {
                v = up ? std::ceil(v) : std::floor(v);
                return v >= 9.2e18 ? INT64_MAX - 1 : v <= -9.2e18 ? INT64_MIN + 1 : (int64_t)v;
            };
            switch (a.type_id()) {
                case arrow::Type::INT8:   return static_cast<const arrow::Int8Array&>(a).Value(r);
                case arrow::Type::INT16:  return static_cast<const arrow::Int16Array&>(a).Value(r);
                case arrow::Type::INT32:  return static_cast<const arrow::Int32Array&>(a).Value(r);
                case arrow::Type::INT64:  return static_cast<const arrow::Int64Array&>(a).Value(r);
                case arrow::Type::UINT8:  return static_cast<const arrow::UInt8Array&>(a).Value(r);
                case arrow::Type::UINT16: return static_cast<const arrow::UInt16Array&>(a).Value(r);
                case arrow::Type::UINT32: return static_cast<const arrow::UInt32Array&>(a).Value(r);
                case arrow::Type::UINT64: return (int64_t)static_cast<const arrow::UInt64Array&>(a).Value(r);
                case arrow::Type::HALF_FLOAT:
                    return whole(half_to_double(static_cast<const arrow::HalfFloatArray&>(a).Value(r)));
                case arrow::Type::FLOAT:  return whole(static_cast<const arrow::FloatArray&>(a).Value(r));
                case arrow::Type::DOUBLE: return whole(static_cast<const arrow::DoubleArray&>(a).Value(r));
                default: return 0;
            }
        };
        auto cell_int = [&](const std::shared_ptr<arrow::Array>& a, int64_t r, bool up) -> int64_t {
            if (a->type_id() == arrow::Type::DICTIONARY) {
                const auto& d = static_cast<const arrow::DictionaryArray&>(*a);
                if (d.IsNull(r)) return 0;
                return plain_int(*d.dictionary(), d.GetValueIndex(r), up);
            }
            return plain_int(*a, r, up);
        };
        // A missing position (null, NaN) overlaps no bounded window.
        auto missing = [](const arrow::Array& a, int64_t r) {
            if (a.IsNull(r)) return true;
            return (a.type_id() == arrow::Type::DOUBLE && std::isnan(static_cast<const arrow::DoubleArray&>(a).Value(r))) ||
                   (a.type_id() == arrow::Type::FLOAT && std::isnan(static_cast<const arrow::FloatArray&>(a).Value(r)));
        };
        const bool bounded = s.window.end != INT64_MAX || s.window.start != INT64_MIN;
        const bool may_miss = bounded && (start_arr->null_count() || end_arr->null_count() ||
                                          !arrow::is_integer(start_arr->type_id()) ||
                                          !arrow::is_integer(end_arr->type_id()));

        // Runs of matching rows, as positions among the rows read (the
        // candidates laid end to end).
        std::vector<std::pair<int64_t, int64_t>> found;
        int64_t run_start = -1;
        auto flush = [&](int64_t r_end) {
            if (run_start >= 0) {
                found.emplace_back(run_start, r_end - run_start);
                run_start = -1;
            }
        };
        for (int64_t r = 0; r < n_rows; ++r) {
            bool match = chrom_is(r);
            if (match && may_miss && (missing(*start_arr, r) || missing(*end_arr, r))) match = false;
            if (match) {
                int64_t st = cell_int(start_arr, r, false);
                int64_t en = cell_int(end_arr,   r, true);
                if (s.window.end   != INT64_MAX && st >= s.window.end)   match = false;
                if (s.window.start != INT64_MIN && en <= s.window.start) match = false;
                if (st < s.window.seen_end) match = false;       // the window before has it
            }
            if (match) { if (run_start < 0) run_start = r; }
            else       { flush(r); }
        }
        flush(n_rows);
        if (!found.empty() && (size_t)i < slice_first_match_.size()) {
            int64_t at = found.front().first;          // among the candidates laid end to end
            for (const auto& [a, b] : candidate) {
                if (at < b - a) { slice_first_match_[(size_t)i] = a + at; break; }
                at -= b - a;
            }
        }
        if (found.size() <= kRunsMax && (size_t)i < slice_runs_known_.size()) {
            slice_runs_[(size_t)i] = found;
            slice_runs_known_[(size_t)i] = 1;
        }
        std::vector<std::shared_ptr<arrow::Table>> runs;
        runs.reserve(found.size());
        for (const auto& [first, len] : found) runs.push_back(raw->Slice(first, len));

        std::shared_ptr<arrow::Table> ft;
        if (runs.empty()) {
            *out = empty_table();
            return arrow::Status::OK();
        }
        if (runs.size() == 1) ft = runs[0];
        else {
            auto cr = arrow::ConcatenateTables(runs);
            if (!cr.ok()) return cr.status();
            ft = cr.ValueOrDie();
        }

        return project(ft);
    }
    arrow::Status read_first(int64_t rows, const std::vector<int>& cols,
                              std::shared_ptr<arrow::Table>* out) override {
        // In region mode, the fast RecordBatchReader path bypasses our
        // predicate filter. Fall back to the default read_chunk-based
        // implementation, which goes through our overridden read_chunk
        // and applies the filter correctly.
        if (region_mode_)
            return TabularSource::read_first(rows, cols, out);

        std::vector<int> rgs;
        int64_t acc = 0;
        for (int i = 0; i < meta_->num_row_groups() && acc < rows; ++i) {
            rgs.push_back(i);
            acc += meta_->RowGroup(i)->num_rows();
        }
        if (rgs.empty()) return arrow::Status::OK();
        // Batches of the rows asked for, up to Arrow's default 64 Ki: the
        // reader's own batch size is -n's (10 by default), which split a
        // 100,000-row read into 10,000 chunks per column. The batch reader
        // consults the size at every ReadNext, so restore it on return.
        reader_->set_batch_size(std::max<int64_t>(1, std::min<int64_t>(rows, 65536)));
        struct Restore {
            parquet::arrow::FileReader* r; int64_t n;
            ~Restore() { r->set_batch_size(n); }
        } restore{reader_.get(), batch_size_};
        ARROW_ASSIGN_OR_RAISE(auto rb_uniq,
            reader_->GetRecordBatchReader(rgs, arrow_to_leaf_indices(cols)));
        std::shared_ptr<arrow::RecordBatchReader> rb(std::move(rb_uniq));
        std::vector<std::shared_ptr<arrow::RecordBatch>> batches;
        int64_t have = 0;
        while (have < rows) {
            std::shared_ptr<arrow::RecordBatch> b;
            ARROW_RETURN_NOT_OK(rb->ReadNext(&b));
            if (!b) break;
            if (have + b->num_rows() > rows) b = b->Slice(0, rows - have);
            have += b->num_rows();
            batches.push_back(std::move(b));
        }
        auto r = arrow::Table::FromRecordBatches(rb->schema(), batches);
        ARROW_RETURN_NOT_OK(r.status());
        std::shared_ptr<arrow::Table> t = r.ValueOrDie();
        if (fixed_lists_) { ARROW_ASSIGN_OR_RAISE(t, restore_fixed_lists(t, *schema_)); }
        ARROW_RETURN_NOT_OK(repair_int96(&t));
        ARROW_RETURN_NOT_OK(check_dictionaries(*t));
        *out = std::move(t);
        return arrow::Status::OK();
    }
    const std::string& path() const override { return path_; }
    bool random_access() const override { return true; }

    std::string footer() const override {
        int64_t sz = 0;
        for (int i = 0; i < meta_->num_row_groups(); ++i)
            sz += meta_->RowGroup(i)->total_compressed_size();
        std::string s;
        if (is_lociss_) s += "Format: LociSSD  |  ";
        s += "Rows: " + std::to_string(meta_->num_rows()) +
             "  |  Row groups: " + std::to_string(meta_->num_row_groups()) +
             "  |  Compressed: " + fmt_size(sz);
        return s;
    }
    // Prominent top banner for LociSSD: genome assembly (+ species) and the
    // total element count. Empty for plain Parquet.
    std::string top_banner() const override {
        if (!is_lociss_) return "";
        std::string s = "LociSSD";
        if (!lociss_assembly_.empty()) {
            s += "  \xe2\x80\xa2  " + lociss_assembly_;
            if (!lociss_species_.empty()) s += " (" + lociss_species_ + ")";
        }
        int64_t n = meta_ ? meta_->num_rows() : -1;
        if (n >= 0)
            s += "  \xe2\x80\xa2  " + digits_with_sep(std::to_string(n)) + " elements";
        return s;
    }
    // Render the banner above the table in non-interactive views (the TUI draws
    // it as a reserved top row).
    std::vector<std::string> preamble_above() const override {
        std::string b = top_banner();
        return b.empty() ? std::vector<std::string>{} : std::vector<std::string>{b};
    }
    std::string created_by() const override { return meta_->created_by(); }
    // A file vv wrote: the header it carried from its own source.
    std::vector<std::string> source_header() const override {
        auto kv = meta_->key_value_metadata();
        auto v = kv ? kv->Get("vv.source_header") : arrow::Result<std::string>(arrow::Status::KeyError(""));
        return v.ok() ? split_lines(*v) : std::vector<std::string>{};
    }

    // One leaf column's storage over all row groups: its Parquet types,
    // encodings, codecs, sizes, nulls and min / max. `summary` gets the line
    // shown beside the column: "string · dictionary · zstd · 1.2 KiB".
    std::vector<DetailItem> leaf_details(int leaf, const std::string& arrow_type,
                                         std::string* summary) const {
        const parquet::ColumnDescriptor* desc = meta_->schema()->Column(leaf);
        std::vector<DetailItem> rows;
        auto add = [&](std::string k, std::string v) { rows.push_back({std::move(k), std::move(v), {}}); };
        if (!arrow_type.empty()) add("Arrow type", arrow_type);
        add("Physical type", parquet::TypeToString(desc->physical_type(), desc->type_length()));
        const auto& lt = desc->logical_type();
        if (lt && lt->is_valid() && !lt->is_none())
            add("Logical type", lt->ToString());
        else if (desc->converted_type() != parquet::ConvertedType::NONE)
            add("Converted type", parquet::ConvertedTypeToString(desc->converted_type()));

        const int n_rg = meta_->num_row_groups();
        int64_t comp = 0, raw = 0, nulls = 0;
        bool nulls_known = true, minmax = n_rg > 0;
        std::set<std::string> codecs, encodings, plain;   // plain: non-dictionary data pages
        int rg_dict = 0, rg_mixed = 0, rg_plain = 0;
        std::vector<std::shared_ptr<parquet::Statistics>> stats;
        for (int g = 0; g < n_rg; ++g) {
            auto cc = meta_->RowGroup(g)->ColumnChunk(leaf);
            comp += cc->total_compressed_size();
            raw  += cc->total_uncompressed_size();
            codecs.insert(pq_codec_name(cc->compression()));
            for (auto e : cc->encodings()) encodings.insert(parquet::EncodingToString(e));
            bool dict = false, other = false;
            if (const auto& es = cc->encoding_stats(); !es.empty()) {
                for (const auto& p : es) {
                    if (p.page_type == parquet::PageType::DICTIONARY_PAGE) continue;
                    if (is_dictionary_encoding(p.encoding)) dict = true;
                    else { other = true; plain.insert(parquet::EncodingToString(p.encoding)); }
                }
            } else {
                // A writer that stored no page encoding stats: the chunk's
                // encodings, less the levels' RLE / BIT_PACKED, say which.
                dict = cc->has_dictionary_page();
                if (!dict)
                    for (auto e : cc->encodings())
                        if (e != parquet::Encoding::RLE && e != parquet::Encoding::BIT_PACKED) {
                            other = true;
                            plain.insert(parquet::EncodingToString(e));
                        }
            }
            if (dict && other) ++rg_mixed;
            else if (dict)     ++rg_dict;
            else               ++rg_plain;
            auto st = cc->is_stats_set() ? cc->statistics() : nullptr;
            if (st && st->HasNullCount()) nulls += st->null_count();
            else if (desc->max_definition_level() > 0) nulls_known = false;
            if (st && st->HasMinMax()) stats.push_back(st);
            else minmax = false;
        }
        const std::string others = plain.empty() ? std::string("PLAIN") : join_names(plain);
        std::string enc, enc_short;
        if (rg_plain == n_rg) {
            enc = enc_short = others;
        } else {
            enc = "dictionary" + of_row_groups(rg_dict + rg_mixed, n_rg);
            enc_short = rg_mixed || rg_plain ? "dictionary + " + others : "dictionary";
            if (rg_mixed)
                enc += ", falls back to " + others +
                       (n_rg > 1 ? " in " + std::to_string(rg_mixed) + " of them" : std::string());
            if (rg_plain) enc += "; " + others + " in the other " + std::to_string(rg_plain);
        }
        add("Encoding", enc);
        add("Page encodings", join_names(encodings));
        add("Codec", join_names(codecs));
        add("Compressed", detail_size(comp));
        const std::string ratio = detail_ratio(raw, comp);
        add("Uncompressed", detail_size(raw) + (ratio.empty() ? "" : " (" + ratio + ")"));
        add("Nulls", nulls_known ? digits_with_sep(std::to_string(nulls)) : "not recorded");
        if (minmax && !stats.empty())
            if (auto merged = merge_stats(stats); merged && merged->HasMinMax()) {
                std::shared_ptr<arrow::Scalar> a, b;
                if (parquet::arrow::StatisticsAsScalars(*merged, &a, &b).ok() && a && b) {
                    std::string mn = a->ToString(), mx = b->ToString();
                    if (mn == "-0") mn = "0";   // a zero minimum is stored as -0.0
                    if (mx == "-0") mx = "0";
                    add("Min", mn);
                    add("Max", mx);
                }
            }
        *summary = (arrow_type.empty() ? std::string() : arrow_type + " \xc2\xb7 ") + enc_short +
                   " \xc2\xb7 " + join_names(codecs) + " \xc2\xb7 " + detail_size(comp);
        return rows;
    }

    void add_details(FileDetails& d) const override {
        const parquet::FileMetaData& m = *meta_;
        DetailItem pq{"Parquet", "", {}}, cols{"Columns", "", {}};
        auto add = [](DetailItem& s, std::string k, std::string v) {
            s.children.push_back({std::move(k), std::move(v), {}});
        };
        try {
            const int n_rg = m.num_row_groups();
            std::vector<int64_t> rows;
            int64_t comp = 0, raw = 0;
            int chunks = 0, col_index = 0, off_index = 0;
            std::map<std::string, int> codec_chunks;
            std::set<std::string> bloom, page_versions;
            for (int g = 0; g < n_rg; ++g) {
                auto rg = m.RowGroup(g);
                rows.push_back(rg->num_rows());
                comp += rg->total_compressed_size();
                raw  += rg->total_byte_size();
                for (int c = 0; c < rg->num_columns(); ++c) {
                    auto cc = rg->ColumnChunk(c);
                    ++chunks;
                    ++codec_chunks[pq_codec_name(cc->compression())];
                    if (cc->GetColumnIndexLocation()) ++col_index;
                    if (cc->GetOffsetIndexLocation()) ++off_index;
                    if (cc->bloom_filter_offset()) bloom.insert(cc->path_in_schema()->ToDotString());
                    for (const auto& p : cc->encoding_stats())
                        if (p.page_type == parquet::PageType::DATA_PAGE) page_versions.insert("v1");
                        else if (p.page_type == parquet::PageType::DATA_PAGE_V2) page_versions.insert("v2");
                }
            }
            std::string rg_text = std::to_string(n_rg);
            if (n_rg > 1) {
                std::vector<int64_t> sorted = rows;
                std::sort(sorted.begin(), sorted.end());
                if (sorted.front() == sorted.back())
                    rg_text += " (" + digits_with_sep(std::to_string(sorted.front())) + " rows each)";
                else
                    rg_text += " (rows per group: " + digits_with_sep(std::to_string(sorted.front())) +
                               " to " + digits_with_sep(std::to_string(sorted.back())) + ", median " +
                               digits_with_sep(std::to_string(sorted[sorted.size() / 2])) + ")";
            }
            add(pq, "Row groups", rg_text);
            add(pq, "Compressed", detail_size(comp));
            const std::string ratio = detail_ratio(raw, comp);
            add(pq, "Uncompressed", detail_size(raw) + (ratio.empty() ? "" : " (" + ratio + ")"));
            std::string codecs;
            for (const auto& [name, n] : codec_chunks)
                codecs += (codecs.empty() ? "" : ", ") + name +
                          (codec_chunks.size() > 1 ? " (" + std::to_string(n) + " column chunks)" : "");
            if (!codecs.empty()) add(pq, "Codecs", codecs);
            if (!page_versions.empty()) add(pq, "Data pages", join_names(page_versions));
            auto coverage = [&](int k) {
                return k == 0 ? std::string("none")
                     : k == chunks ? std::string("every column chunk")
                     : std::to_string(k) + " of " + std::to_string(chunks) + " column chunks";
            };
            add(pq, "Column index", coverage(col_index));
            add(pq, "Offset index", coverage(off_index));
            add(pq, "Bloom filters", bloom.empty() ? std::string("none") : join_names(bloom));
            if (n_rg > 0) {
                std::string sorting;
                for (const auto& sc : m.RowGroup(0)->sorting_columns())
                    if (sc.column_idx >= 0 && sc.column_idx < m.num_columns())
                        sorting += (sorting.empty() ? "" : ", ") +
                                   m.schema()->Column(sc.column_idx)->path()->ToDotString() +
                                   (sc.descending ? " descending" : " ascending");
                if (!sorting.empty()) add(pq, "Sorted by", sorting);
            }
            if (is_lociss_) {
                if (!lociss_assembly_.empty()) add(pq, "LociSSD assembly", lociss_assembly_);
                if (!lociss_species_.empty())  add(pq, "LociSSD species", lociss_species_);
            }

            for (int i = 0; i < schema_->num_fields(); ++i) {
                const auto& f = schema_->field(i);
                const std::vector<int> leaves = arrow_to_leaf_indices({i});
                const std::string type = type_label(*f->type());
                if (leaves.size() == 1) {
                    DetailItem it{f->name(), "", {}};
                    it.children = leaf_details(leaves[0], type, &it.value);
                    cols.children.push_back(std::move(it));
                } else if (!leaves.empty()) {
                    DetailItem it{f->name(), type + " \xc2\xb7 " + std::to_string(leaves.size()) +
                                  " Parquet columns", {}};
                    it.children.push_back({"Arrow type", type, {}});
                    for (int leaf : leaves) {
                        DetailItem l{m.schema()->Column(leaf)->path()->ToDotString(), "", {}};
                        l.children = leaf_details(leaf, "", &l.value);
                        it.children.push_back(std::move(l));
                    }
                    cols.children.push_back(std::move(it));
                }
            }
        } catch (const std::exception& e) {
            add(pq, "Error", std::string("Not a valid Parquet file: ") + e.what());
        }
        d.push_back(std::move(pq));
        if (!cols.children.empty()) d.push_back(std::move(cols));
    }
    // Accessors used by --stats to walk per-row-group and per-column metadata
    // without re-opening the file.
    std::shared_ptr<parquet::FileMetaData> parquet_meta() const { return meta_; }
    std::vector<int> parquet_arrow_leaves_for(int field_idx) const {
        return arrow_to_leaf_indices({field_idx});
    }
    std::vector<std::string> hidden_for_display() const override {
        // LociSSD's MaxEndSoFar is a technical derived column; hide it
        // from human-facing views. Delimited / Parquet output keep it.
        if (is_lociss_) return {"MaxEndSoFar"};
        return {};
    }
};

// A row has at least one level in every leaf column, so a column chunk
// holds at least the row group's row count. A footer whose row count is
// above that is corrupt: Arrow 26's reader believed one claiming 2.9e11
// rows for 2 values and grew past 40 GB. The row count is one field per
// row group, so the first leaf column is enough to test it. Decoding a
// column chunk's metadata throws ParquetException on a corrupt one (Arrow's
// reader turns that into a Status; here it is the message).
std::string parquet_row_count_error(const parquet::FileMetaData& meta) {
    if (meta.num_columns() == 0) return "";
    try {
        for (int g = 0; g < meta.num_row_groups(); ++g) {
            auto rg = meta.RowGroup(g);
            const int64_t rows = rg->num_rows();
            const int64_t values = rg->ColumnChunk(0)->num_values();
            if (rows < 0 || values < rows)
                return "row group " + std::to_string(g) + " claims " + std::to_string(rows) +
                       " rows but column '" + meta.schema()->Column(0)->path()->ToDotString() +
                       "' holds " + std::to_string(values) + " values (a corrupt file)";
        }
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

std::string open_parquet_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<ParquetSource> s;
    std::string e = ParquetSource::open(path, cfg, &s);
    if (e.empty()) *out = std::move(s);
    return e;
}
bool is_parquet_source(const TabularSource& src) {
    return dynamic_cast<const ParquetSource*>(&src) != nullptr;
}

std::string print_stats_only(TabularSource& src, const Config& cfg) {
    const bool json = cfg.json_array || cfg.json_lines;
    auto* pq = dynamic_cast<ParquetSource*>(&src);
    if (!pq) {
        const std::string fmt = format_label_of(src);
        if (json)
            return "--stats reads the Parquet footer; this file is " +
                   (fmt.empty() ? std::string("not Parquet") : fmt) +
                   " (--schema --json gives its columns)";
        print_schema_block(src);
        std::printf("\n%sNote:%s detailed per-column statistics are "
                    "Parquet-only; this file is a %s source.\n",
                    g_color.meta_key, g_color.reset, fmt.c_str());
        return "";
    }
    auto meta = pq->parquet_meta();
    if (!meta) return "Parquet metadata unavailable";

    int64_t total_rows = meta->num_rows();
    int     n_rg       = meta->num_row_groups();
    int64_t comp_sz = 0, raw_sz = 0;
    for (int g = 0; g < n_rg; ++g) {
        comp_sz += meta->RowGroup(g)->total_compressed_size();
        raw_sz  += meta->RowGroup(g)->total_byte_size();
    }
    auto fmt_size = [](int64_t sz) {
        char buf[32];
        if      (sz < 1024)             std::snprintf(buf,sizeof(buf),"%lld B",(long long)sz);
        else if (sz < 1024*1024)        std::snprintf(buf,sizeof(buf),"%.1f KiB",sz/1024.0);
        else if (sz < 1024LL*1024*1024) std::snprintf(buf,sizeof(buf),"%.2f MiB",sz/(1024.0*1024));
        else                            std::snprintf(buf,sizeof(buf),"%.2f GiB",sz/(1024.0*1024*1024));
        return std::string(buf);
    };


    // Per-column rollup: sum (compressed, uncompressed) across all row groups.
    auto schema = src.schema();
    int n_cols = schema->num_fields();
    struct ColAgg {
        int64_t comp = 0;
        int64_t raw  = 0;
        int64_t nulls = 0;
        std::set<parquet::Compression::type> codecs;
        bool has_nulls = false;
    };
    // The leaf columns that store each field: one, or all those of a struct,
    // list or map. Statistics belong to a leaf, whose nulls are not those of
    // the nested field above it: that has no null count or min / max here.
    std::vector<std::vector<int>> leaves_of(n_cols);
    std::vector<int> leaf_for_field(n_cols, -1);
    for (int i = 0; i < n_cols; ++i) {
        leaves_of[i] = pq->parquet_arrow_leaves_for(i);
        if (leaves_of[i].size() == 1 && schema->field(i)->type()->num_fields() == 0)
            leaf_for_field[i] = leaves_of[i][0];
    }
    // Decodes every column chunk's metadata the min / max / null lookups
    // below read again; a corrupt one throws ParquetException here.
    std::vector<ColAgg> agg(n_cols);
    try {
        for (int g = 0; g < n_rg; ++g) {
            auto rg = meta->RowGroup(g);
            for (int i = 0; i < n_cols; ++i) {
                for (int leaf : leaves_of[i]) {
                    if (leaf < 0 || leaf >= rg->num_columns()) continue;
                    auto cc = rg->ColumnChunk(leaf);
                    agg[i].comp += cc->total_compressed_size();
                    agg[i].raw  += cc->total_uncompressed_size();
                    agg[i].codecs.insert(cc->compression());
                    if (leaf == leaf_for_field[i] && cc->is_stats_set()) {
                        auto st = cc->statistics();
                        if (st && st->HasNullCount()) {
                            agg[i].nulls += st->null_count();
                            agg[i].has_nulls = true;
                        }
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        return std::string("Not a valid Parquet file: ") + e.what();
    }

    auto codecs_of = [&](const ColAgg& c) {
        std::vector<std::string> names;
        for (auto k : c.codecs) names.push_back(pq_codec_name(k));
        return names;
    };
    // --select narrows the columns reported (all of them otherwise).
    std::vector<int> sel;
    if (cfg.select_cols.empty()) {
        for (int i = 0; i < n_cols; ++i) sel.push_back(i);
    } else {
        std::vector<std::string> unknown;
        sel = select_field_indices(src, cfg, &unknown, /*include_hidden=*/true);
        if (!unknown.empty()) return "--select: no column matches '" + unknown[0] + "'";
    }
    // Min / max of field `i` in row group `g`, from the column chunk's
    // statistics; false when absent or the field is nested.
    auto rg_minmax = [&](int g, int i, std::string* mn, std::string* mx, bool* numeric) {
        if (schema->field(i)->type()->num_fields() > 0) return false;
        auto rg = meta->RowGroup(g);
        const int leaf = leaf_for_field[i];
        if (leaf < 0 || leaf >= rg->num_columns()) return false;
        auto st = chunk_stats(*rg, leaf);
        if (!st || !st->HasMinMax()) return false;
        std::shared_ptr<arrow::Scalar> a, b;
        if (!parquet::arrow::StatisticsAsScalars(*st, &a, &b).ok() || !a || !b) return false;
        *mn = a->ToString();
        *mx = b->ToString();
        *numeric = arrow::is_integer(a->type->id()) || arrow::is_floating(a->type->id());
        // Writers store a zero minimum as -0.0 (the Parquet spec); show 0.
        if (*mn == "-0") *mn = "0";
        if (*mx == "-0") *mx = "0";
        return true;
    };
    auto rg_nulls = [&](int g, int i, int64_t* n) {
        auto rg = meta->RowGroup(g);
        const int leaf = leaf_for_field[i];
        if (leaf < 0 || leaf >= rg->num_columns()) return false;
        auto st = chunk_stats(*rg, leaf);
        if (!st || !st->HasNullCount()) return false;
        *n = st->null_count();
        return true;
    };
    if (json) {
        std::printf("{\"path\": ");  json_emit_string(src.path());
        std::printf(", \"format\": "); json_emit_string(format_label_of(src));
        std::printf(", \"rows\": %lld, \"row_groups\": %d", (long long)total_rows, n_rg);
        std::printf(", \"compressed_bytes\": %lld, \"uncompressed_bytes\": %lld",
                    (long long)comp_sz, (long long)raw_sz);
        std::printf(", \"created_by\": ");
        if (pq->created_by().empty()) std::printf("null");
        else                          json_emit_string(pq->created_by());
        emit_metadata_json(*schema);
        std::printf(", \"columns\": [");
        for (size_t si = 0; si < sel.size(); ++si) {
            const int i = sel[si];
            auto f = schema->field(i);
            std::printf("%s{\"name\": ", si ? ", " : "");
            json_emit_string(f->name());
            std::printf(", \"type\": "); json_emit_string(type_label(*f->type()));
            std::printf(", \"codecs\": [");
            auto names = codecs_of(agg[i]);
            for (size_t k = 0; k < names.size(); ++k) {
                if (k) std::printf(", ");
                json_emit_string(names[k]);
            }
            std::printf("], \"compressed_bytes\": %lld, \"uncompressed_bytes\": %lld",
                        (long long)agg[i].comp, (long long)agg[i].raw);
            if (agg[i].has_nulls) std::printf(", \"nulls\": %lld}", (long long)agg[i].nulls);
            else                  std::printf(", \"nulls\": null}");
        }
        // Per row group: rows, sizes, and each reported column's nulls /
        // min / max from its statistics (null where the writer stored none).
        std::printf("], \"row_group_stats\": [");
        int64_t first = 0;
        for (int g = 0; g < n_rg; ++g) {
            auto rg = meta->RowGroup(g);
            std::printf("%s{\"index\": %d, \"rows\": %lld, \"first_row\": %lld, "
                        "\"compressed_bytes\": %lld, \"uncompressed_bytes\": %lld, \"columns\": [",
                        g ? ", " : "", g, (long long)rg->num_rows(), (long long)first,
                        (long long)rg->total_compressed_size(), (long long)rg->total_byte_size());
            first += rg->num_rows();
            for (size_t si = 0; si < sel.size(); ++si) {
                const int i = sel[si];
                std::printf("%s{\"name\": ", si ? ", " : "");
                json_emit_string(schema->field(i)->name());
                int64_t nn = 0;
                if (rg_nulls(g, i, &nn)) std::printf(", \"nulls\": %lld", (long long)nn);
                else                     std::printf(", \"nulls\": null");
                std::string mn, mx;
                bool numeric = false;
                if (rg_minmax(g, i, &mn, &mx, &numeric)) {
                    std::printf(", \"min\": ");
                    if (numeric && mn != "nan" && mx != "nan") std::printf("%s", mn.c_str()); else json_emit_string(mn);
                    std::printf(", \"max\": ");
                    if (numeric && mn != "nan" && mx != "nan") std::printf("%s", mx.c_str()); else json_emit_string(mx);
                } else {
                    std::printf(", \"min\": null, \"max\": null");
                }
                std::printf("}");
            }
            std::printf("]}");
        }
        std::printf("]}\n");
        return "";
    }

    // File-level summary
    std::printf("%sFile:%s          %s\n", g_color.meta_key, g_color.reset, src.path().c_str());
    std::printf("%sFormat:%s        Parquet\n", g_color.meta_key, g_color.reset);
    std::printf("%sRows:%s          %s\n", g_color.meta_key, g_color.reset,
                digits_with_sep(std::to_string(total_rows)).c_str());
    std::printf("%sRow groups:%s    %d\n", g_color.meta_key, g_color.reset, n_rg);
    std::printf("%sCompressed:%s    %s\n", g_color.meta_key, g_color.reset, fmt_size(comp_sz).c_str());
    std::printf("%sUncompressed:%s  %s", g_color.meta_key, g_color.reset, fmt_size(raw_sz).c_str());
    if (comp_sz > 0)
        std::printf("  (ratio: %.2fx)", (double)raw_sz / (double)comp_sz);
    std::putchar('\n');
    if (!pq->created_by().empty())
        std::printf("%sCreated by:%s    %s\n", g_color.meta_key, g_color.reset,
                    pq->created_by().c_str());
    print_schema_metadata(*schema);

    // Per-column table
    std::vector<std::array<std::string, 6>> rows;     // name, type, codec, comp, raw, ratio
    std::vector<std::string>                 nulls_col;
    int wN = 6, wT = 4, wK = 5, wC = 10, wR = 12, wRatio = 5, wNulls = 5;
    for (int i : sel) {
        auto f = schema->field(i);
        std::string codec;
        for (const auto& c : codecs_of(agg[i])) {
            if (!codec.empty()) codec += "+";
            codec += c;
        }
        if (codec.empty()) codec = "?";
        std::string ratio = (agg[i].comp > 0)
            ? (std::to_string((double)agg[i].raw / (double)agg[i].comp).substr(0, 5) + "x")
            : "-";
        std::string nulls = agg[i].has_nulls
            ? digits_with_sep(std::to_string(agg[i].nulls))
            : "?";
        rows.push_back({
            f->name(), type_label(*f->type()), codec,
            fmt_size(agg[i].comp), fmt_size(agg[i].raw), ratio
        });
        nulls_col.push_back(nulls);
        wN = std::max(wN, (int)display_width(f->name()));
        wT = std::max(wT, (int)display_width(type_label(*f->type())));
        wK = std::max(wK, (int)display_width(codec));
        wC = std::max(wC, (int)display_width(rows.back()[3]));
        wR = std::max(wR, (int)display_width(rows.back()[4]));
        wRatio = std::max(wRatio, (int)display_width(ratio));
        wNulls = std::max(wNulls, (int)display_width(nulls));
    }
    std::printf("\n%s%-*s  %-*s  %-*s  %*s  %*s  %*s  %*s%s\n",
                g_color.header,
                wN, "Column", wT, "Type", wK, "Codec",
                wC, "Compressed", wR, "Uncompressed",
                wRatio, "Ratio", wNulls, "Nulls",
                g_color.reset);
    std::printf("%s%s  %s  %s  %s  %s  %s  %s%s\n",
                g_color.border,
                std::string(wN,'-').c_str(), std::string(wT,'-').c_str(),
                std::string(wK,'-').c_str(), std::string(wC,'-').c_str(),
                std::string(wR,'-').c_str(), std::string(wRatio,'-').c_str(),
                std::string(wNulls,'-').c_str(),
                g_color.reset);
    for (size_t k = 0; k < rows.size(); ++k) {
        auto& r = rows[k];
        std::printf("%-*s  %-*s  %-*s  %*s  %*s  %*s  %*s\n",
                    wN, truncate(r[0], wN).c_str(),
                    wT, truncate(r[1], wT).c_str(),
                    wK, r[2].c_str(),
                    wC, r[3].c_str(),
                    wR, r[4].c_str(),
                    wRatio, r[5].c_str(),
                    wNulls, nulls_col[k].c_str());
    }

    // Per row group: rows, first row, sizes; with --select, the selected
    // columns' min / max from the row group's statistics. At most 50 row
    // groups are listed (--stats --json lists every one).
    {
        constexpr int kMaxShown = 50;
        std::vector<std::string> head = {"Group", "Rows", "First row", "Compressed", "Uncompressed"};
        const bool with_minmax = !cfg.select_cols.empty();
        if (with_minmax)
            for (int i : sel) {
                head.push_back(schema->field(i)->name() + " min");
                head.push_back(schema->field(i)->name() + " max");
            }
        std::vector<std::vector<std::string>> body;
        int64_t first = 0;
        for (int g = 0; g < n_rg; ++g) {
            auto rg = meta->RowGroup(g);
            if (g < kMaxShown) {
                std::vector<std::string> r = {
                    std::to_string(g), digits_with_sep(std::to_string(rg->num_rows())),
                    digits_with_sep(std::to_string(first)),
                    fmt_size(rg->total_compressed_size()), fmt_size(rg->total_byte_size())};
                if (with_minmax)
                    for (int i : sel) {
                        std::string mn = "-", mx = "-";
                        bool numeric = false;
                        rg_minmax(g, i, &mn, &mx, &numeric);
                        r.push_back(mn);
                        r.push_back(mx);
                    }
                body.push_back(std::move(r));
            }
            first += rg->num_rows();
        }
        std::vector<int> w(head.size());
        for (size_t c = 0; c < head.size(); ++c) {
            w[c] = (int)display_width(head[c]);
            for (const auto& r : body) w[c] = std::max(w[c], (int)display_width(r[c]));
            w[c] = std::min(w[c], 40);
        }
        std::printf("\n%s", g_color.header);
        for (size_t c = 0; c < head.size(); ++c)
            std::printf("%s%*s", c ? "  " : "", w[c], truncate(head[c], w[c]).c_str());
        std::printf("%s\n%s", g_color.reset, g_color.border);
        for (size_t c = 0; c < head.size(); ++c)
            std::printf("%s%s", c ? "  " : "", std::string((size_t)w[c], '-').c_str());
        std::printf("%s\n", g_color.reset);
        for (const auto& r : body) {
            for (size_t c = 0; c < r.size(); ++c)
                std::printf("%s%*s", c ? "  " : "", w[c], truncate(r[c], w[c]).c_str());
            std::printf("\n");
        }
        if (n_rg > kMaxShown)
            std::printf("%s… %d more row groups (--stats --json lists every one)%s\n",
                        g_color.meta_key, n_rg - kMaxShown, g_color.reset);
    }
    return "";
}
