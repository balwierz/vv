// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// NumPy .npy / .npz.

#include "internal.hpp"

#include <zlib.h>

// ── NumPy .npz viewer ────────────────────────────────────────────────────────
//
// .npz is a ZIP archive of .npy files. Each .npy carries its own header
// (shape + dtype + fortran-order flag) followed by the raw binary data, in
// either byte order. We mirror the HDF5 multi-tab pattern: one summary tab
// listing every array, then one tab per displayable array. 1-D arrays
// render as a single column; 2-D as a full table; 3-D+ as a 2-D slice
// along the leading axis (the user can step the slice index with
// `[` / `]` or jump to a specific slice with `:slice N`). A structured
// (record) array has a column per field in place of each of those. Object
// (pickled) arrays show up in the summary but don't get a tab — they'd
// require a pickle decoder we don't have.

namespace npz {

struct NpyField;
struct NpyHeader {
    std::vector<int64_t> shape;
    arrow::Type::type    dtype_id = arrow::Type::NA;
    bool                 fortran_order = false;
    bool                 unsupported = false;  // object, complex, void, ...
    std::string          dtype_str;            // raw "<f4" / "|O" etc.
    size_t               data_offset = 0;
    size_t               item_size = 0;        // bytes per element (0 = unknown)
    // Non-numeric dtypes decoded to Arrow: 'S' (bytes, item_size wide), 'U'
    // (UTF-32, item_size / 4 code points), 'M' (datetime64), 'm'
    // (timedelta64); 0 for the numeric ones. `unit` is the datetime unit
    // ("D", "s", "ns", …) and `mult` its multiplier ([10s] → 10).
    char                 special = 0;
    bool                 big_endian = false;
    std::string          unit;
    int64_t              mult = 1;
    std::vector<NpyField> fields;              // of a structured dtype, nested ones flattened
};

// A field of a structured dtype: `offset` bytes into the item, one element of
// `type` or, with `dims`, a sub-array of them (C order). A field whose own
// type is unsupported (complex, void) is shown as its bytes.
struct NpyField {
    std::string          name;
    size_t               offset = 0;
    std::vector<int64_t> dims;
    int64_t              count = 1;            // the product of dims
    NpyHeader            type;
};

// Map numpy dtype letter codes onto Arrow types.
static arrow::Type::type npy_letter_to_arrow(char kind, int size) {
    // Kind:  i=int, u=uint, f=float, b=bool, O=object, U=unicode, S=bytes
    if (kind == 'b') return arrow::Type::BOOL;
    if (kind == 'i') {
        if (size == 1) return arrow::Type::INT8;
        if (size == 2) return arrow::Type::INT16;
        if (size == 4) return arrow::Type::INT32;
        if (size == 8) return arrow::Type::INT64;
    }
    if (kind == 'u') {
        if (size == 1) return arrow::Type::UINT8;
        if (size == 2) return arrow::Type::UINT16;
        if (size == 4) return arrow::Type::UINT32;
        if (size == 8) return arrow::Type::UINT64;
    }
    if (kind == 'f') {
        if (size == 2) return arrow::Type::HALF_FLOAT;
        if (size == 4) return arrow::Type::FLOAT;
        if (size == 8) return arrow::Type::DOUBLE;
    }
    return arrow::Type::NA;
}

// Reads the Python literals of a .npy header: the dict, and in it a dtype
// that is a string or a list of fields.
class Literal {
    const std::string& s_;
    size_t             p_ = 0;
public:
    explicit Literal(const std::string& s) : s_(s) {}
    size_t pos() const { return p_; }
    char peek() {
        while (p_ < s_.size() && std::isspace((unsigned char)s_[p_])) ++p_;
        return p_ < s_.size() ? s_[p_] : '\0';
    }
    bool take(char c) {
        if (peek() != c || c == '\0') return false;
        ++p_;
        return true;
    }
    bool string(std::string* out) {
        const char q = peek();
        if (q != '\'' && q != '"') return false;
        out->clear();
        for (++p_; p_ < s_.size(); ++p_) {
            char c = s_[p_];
            if (c == q) { ++p_; return true; }
            if (c == '\\' && p_ + 1 < s_.size()) {
                c = s_[++p_];
                if (c == 'n') c = '\n';
                else if (c == 't') c = '\t';
                else if (c == 'r') c = '\r';
                else if (c != '\\' && c != '\'' && c != '"') *out += '\\';   // \xNN stays as written
            }
            *out += c;
        }
        return false;
    }
    // Moves past one value, to the comma or closing bracket after it.
    void skip_value() {
        int depth = 0;
        std::string unused;
        while (peek()) {
            const char c = s_[p_];
            if (c == '\'' || c == '"') { if (!string(&unused)) return; continue; }
            if (c == '(' || c == '[' || c == '{') ++depth;
            else if (c == ')' || c == ']' || c == '}') { if (depth-- == 0) return; }
            else if (c == ',' && depth == 0) return;
            ++p_;
        }
    }
    bool integer(int64_t* v) {
        peek();
        const char* b = s_.data() + p_;
        const auto r = std::from_chars(b, s_.data() + s_.size(), *v);
        p_ += (size_t)(r.ptr - b);
        return r.ec == std::errc() && r.ptr != b;
    }
};

// The text of the header dict's value of `key`; "" without one.
static std::string find_dict_value(const std::string& hdr, const std::string& key) {
    Literal in(hdr);
    if (!in.take('{')) return "";
    std::string k;
    while (in.string(&k)) {
        if (!in.take(':')) return "";
        in.peek();
        const size_t start = in.pos();
        in.skip_value();
        if (k == key) {
            std::string v = hdr.substr(start, in.pos() - start);
            while (!v.empty() && std::isspace((unsigned char)v.back())) v.pop_back();
            return v;
        }
        if (!in.take(',')) return "";
    }
    return "";
}

// Bytes per element that the readers (slab_to_arrow / make_column) actually read
// for each supported Arrow type — numpy bool is 1 byte, not Arrow's 1 bit. 0 for
// unsupported ids. Used to bound-check against what is really read, not the
// header's (attacker-controlled) declared item size.
static size_t npy_element_bytes(arrow::Type::type id) {
    switch (id) {
        case arrow::Type::BOOL:
        case arrow::Type::INT8:  case arrow::Type::UINT8:                       return 1;
        case arrow::Type::INT16: case arrow::Type::UINT16: case arrow::Type::HALF_FLOAT: return 2;
        case arrow::Type::INT32: case arrow::Type::UINT32: case arrow::Type::FLOAT:  return 4;
        case arrow::Type::INT64: case arrow::Type::UINT64: case arrow::Type::DOUBLE: return 8;
        default: return 0;
    }
}

// The element type a dtype string such as "<f8", "|S5" or ">M8[ns]" names.
static void parse_dtype(const std::string& descr, NpyHeader* out) {
    out->dtype_str = descr;
    if (descr.size() >= 2) {
        // Two-char prefix (endian + kind) + size, or kind + N for |O / |Sn / |UN
        char endian = descr[0];
        char kind   = descr[1];
        int sz = 0;
        if (descr.size() >= 3) {
            try { sz = std::stoi(descr.substr(2)); } catch (...) { sz = 0; }
        }
        if (kind == 'S' || kind == 'U') {
            // Fixed-width bytes (|S8) / UTF-32 code points (<U11).
            const bool wide = kind == 'U';
            if (sz <= 0 || sz > (1 << 24) || (wide && endian != '<' && endian != '>' &&
                                              endian != '=' && endian != '|')) {
                out->unsupported = true;
            } else {
                out->special    = kind;
                out->big_endian = endian == '>';
                out->item_size  = (size_t)sz * (wide ? 4 : 1);
                out->dtype_id   = arrow::Type::STRING;
            }
        } else if ((kind == 'M' || kind == 'm') && sz == 8) {
            // datetime64 / timedelta64: "<M8[ns]", "<m8[10s]". NaT is INT64_MIN.
            const size_t lb = descr.find('['), rb = descr.find(']');
            std::string u = (lb != std::string::npos && rb != std::string::npos && rb > lb)
                                ? descr.substr(lb + 1, rb - lb - 1) : "";
            size_t d = 0;
            while (d < u.size() && std::isdigit((unsigned char)u[d])) ++d;
            int64_t mult = 1;
            if (d > 0) { try { mult = std::stoll(u.substr(0, d)); } catch (...) { mult = 0; } }
            u = u.substr(d);
            static const char* kDateUnits[] = {"Y", "M", "W", "D", "h", "m", "s", "ms", "us", "ns"};
            bool known = false;
            for (const char* k : kDateUnits) known |= u == k;
            // A calendar unit has no fixed length, so no timedelta of it.
            if (kind == 'm' && (u == "Y" || u == "M")) known = false;
            if (!known || mult <= 0 || mult > 1000000) {
                out->unsupported = true;
            } else {
                out->special   = kind;
                out->big_endian = endian == '>';
                out->unit      = u;
                out->mult      = mult;
                out->item_size = 8;
                out->dtype_id  = kind == 'm' ? arrow::Type::DURATION
                               : (u == "Y" || u == "M" || u == "W" || u == "D") ? arrow::Type::DATE32
                               : arrow::Type::TIMESTAMP;
            }
        } else if (kind == 'O' || kind == 'S' || kind == 'U' || kind == 'V'
            || kind == 'M' || kind == 'm') {
            out->unsupported = true;
        } else {
            out->dtype_id   = npy_letter_to_arrow(kind, sz);
            out->big_endian = endian == '>';
            if (out->dtype_id == arrow::Type::NA) out->unsupported = true;
            out->item_size = (size_t)std::max(sz, 0);
        }
    } else {
        out->unsupported = true;
    }

    // The readers read a fixed number of bytes per element from the Arrow type,
    // not the header's declared item size — so a crafted dtype whose declared
    // size differs (e.g. "|b0" → item_size 0 for a 1-byte bool) would slip past
    // the shape-fits check below (item_size 0 skips it) and read out of bounds.
    // Pin item_size to what is actually read for a supported dtype.
    if (!out->unsupported && out->dtype_id != arrow::Type::NA && !out->special) {
        size_t real = npy_element_bytes(out->dtype_id);
        if (real == 0) out->unsupported = true;   // supported id with no known size
        else           out->item_size = real;
    }
}

// The fields of a structured dtype, "[('a', '<i4'), ('v', '<f8', (3,)), ...]",
// added to `out` with their offsets from `*offset`, which moves past them.
// A nested dtype's fields are named "outer.inner", and "outer[i].inner" when
// it is a sub-array. False when this is not one that can be read.
static bool parse_fields(Literal& in, const std::string& prefix, int depth, size_t* offset,
                         std::vector<NpyField>* out) {
    constexpr size_t kMaxFields = 65536, kMaxItem = size_t{1} << 28;
    if (depth > 32 || !in.take('[')) return false;
    while (!in.take(']')) {
        std::string name, title;
        if (!in.take('(')) return false;
        if (in.take('(')) {                                       // (title, name)
            if (!in.string(&title) || !in.take(',') || !in.string(&name) || !in.take(')')) return false;
        } else if (!in.string(&name)) {
            return false;
        }
        if (!in.take(',')) return false;
        NpyField f;
        f.name = prefix + name;
        std::vector<NpyField> inner;
        size_t size = 0;
        const bool nested = in.peek() == '[';
        if (nested) {
            if (!parse_fields(in, "", depth + 1, &size, &inner)) return false;
        } else {
            std::string d;
            if (!in.string(&d)) return false;
            parse_dtype(d, &f.type);
            if (d.size() >= 2 && d[1] == 'O') return false;       // the data is a pickle
            if (f.type.unsupported) {
                size_t digits = 2;
                while (digits < d.size() && std::isdigit((unsigned char)d[digits])) ++digits;
                int64_t width = 0;
                if (d.size() < 3 || std::from_chars(d.data() + 2, d.data() + digits, width).ec != std::errc())
                    return false;
                if (width < 0 || (uint64_t)width > kMaxItem / 4) return false;
                f.type.item_size = (size_t)width * (d[1] == 'U' ? 4 : 1);
            }
            size = f.type.item_size;
        }
        if (in.take(',') && in.peek() != ')') {                   // a sub-array's shape
            const bool tuple = in.take('(');
            do {
                int64_t n = 0;
                if (tuple && in.peek() == ')') break;
                if (!in.integer(&n) || n < 0 || n > (int64_t)kMaxItem) return false;
                f.dims.push_back(n);
                f.count *= n;
                if (f.count > (int64_t)kMaxItem) return false;
            } while (tuple && in.take(','));
            if (tuple && !in.take(')')) return false;
            in.take(',');
        }
        if (!in.take(')')) return false;
        if (size > 0 && (uint64_t)f.count > (kMaxItem - std::min(*offset, kMaxItem)) / size) return false;
        if (nested) {
            for (int64_t i = 0; i < f.count && !inner.empty(); ++i)
                for (NpyField g : inner) {
                    if (out->size() >= kMaxFields) return false;
                    g.name = f.name + (f.dims.empty() ? "." : "[" + std::to_string(i) + "].") + g.name;
                    g.offset += *offset + (size_t)i * size;
                    out->push_back(std::move(g));
                }
        } else if (!(name.empty() && f.type.dtype_str.find('V') != std::string::npos)) {   // not padding
            if (out->size() >= kMaxFields) return false;
            f.offset = *offset;
            out->push_back(std::move(f));
        }
        *offset += size * (size_t)f.count;
        if (!in.take(',') && in.peek() != ']') return false;
    }
    return true;
}

// `total`: the bytes the whole .npy holds, when `buf` is only its start (an
// .npz member's header, checked against the member's declared size); else n.
static std::string parse_npy_header(const uint8_t* buf, size_t n, NpyHeader* out,
                                    uint64_t total = UINT64_MAX) {
    if (n < 10) return "npy: too short";
    if (std::memcmp(buf, "\x93NUMPY", 6) != 0) return "npy: bad magic";
    uint8_t major = buf[6], minor = buf[7]; (void)minor;
    size_t hdr_len, hdr_start;
    if (major == 1) {
        uint16_t l = (uint16_t)buf[8] | ((uint16_t)buf[9] << 8);
        hdr_len = l; hdr_start = 10;
    } else if (major == 2 || major == 3) {
        if (n < 12) return "npy: too short";
        uint32_t l = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8)
                   | ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
        hdr_len = l; hdr_start = 12;
    } else {
        return "npy: unsupported version " + std::to_string(major);
    }
    if (n < hdr_start + hdr_len) return "npy: header truncated";
    std::string hdr((const char*)(buf + hdr_start), hdr_len);

    std::string descr = find_dict_value(hdr, "descr");
    // Strip the surrounding quotes — but only when both ends are the *same*
    // quote. A malformed/unterminated value (e.g. "'<f8" with no closing quote)
    // would otherwise have its real last character chopped by the blind
    // substr(1, size-2).
    if (descr.size() >= 2 &&
        (descr.front() == '\'' || descr.front() == '"') &&
        descr.back() == descr.front()) {
        descr = descr.substr(1, descr.size() - 2);
    }
    if (!descr.empty() && descr.front() == '[') {
        out->dtype_str = descr;
        Literal in(descr);
        out->unsupported = !parse_fields(in, "", 0, &out->item_size, &out->fields) || out->fields.empty() ||
                           out->item_size == 0;
    } else {
        parse_dtype(descr, out);
    }

    std::string fo = find_dict_value(hdr, "fortran_order");
    out->fortran_order = (fo.find("True") != std::string::npos);

    std::string sh = find_dict_value(hdr, "shape");
    // shape is a tuple like (100, 167, 512) or () or (100,)
    if (!sh.empty() && sh.front() == '(') sh.erase(0, 1);
    if (!sh.empty() && sh.back()  == ')') sh.pop_back();
    out->shape.clear();
    std::stringstream ss(sh);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        // strip whitespace
        size_t a = 0; while (a < tok.size() && std::isspace((unsigned char)tok[a])) ++a;
        size_t b = tok.size(); while (b > a && std::isspace((unsigned char)tok[b-1])) --b;
        if (a >= b) continue;
        try { out->shape.push_back(std::stoll(tok.substr(a, b - a))); }
        catch (...) { return "npy: bad shape '" + sh + "'"; }
    }
    out->data_offset = hdr_start + hdr_len;

    // Validate the declared shape against the data actually present. .npy/.npz
    // input is untrusted (zip members), and the downstream readers derive
    // element counts and byte offsets straight from the shape. Without this, a
    // header like (1000000000,), a negative dimension, or dims whose product
    // overflows would drive out-of-bounds reads, huge allocations, or
    // wrapped-offset pointer arithmetic. Unsupported dtypes are never read, so
    // they skip the check.
    if (!out->unsupported && out->item_size > 0) {
        uint64_t elems = 1;
        // Product of the NON-ZERO dimensions, tracked separately. A single
        // zero dim makes `elems` zero, after which every later overflow guard
        // is vacuous and the total-size check passes for free — but the
        // readers still multiply sub-ranges of the shape to compute strides
        // and slice sizes, and those products can overflow int64. A crafted
        // shape like (1, 392361265078550784, 29, 0) declares an empty array,
        // sails through the size check, then overflows when the 3-D+ path
        // collapses the trailing dims. Every sub-product divides this one, so
        // bounding it bounds all of them.
        uint64_t nz = 1;
        for (int64_t d : out->shape) {
            if (d < 0) return "npy: negative dimension in shape (" + sh + ")";
            uint64_t dd = (uint64_t)d;
            if (dd != 0 && elems > UINT64_MAX / dd)
                return "npy: shape too large (" + sh + ")";
            elems *= dd;
            if (dd != 0) {
                if (nz > (uint64_t)INT64_MAX / dd)
                    return "npy: shape too large (" + sh + ")";
                nz *= dd;
            }
        }
        if (elems > UINT64_MAX / (uint64_t)out->item_size)
            return "npy: shape too large (" + sh + ")";
        uint64_t need  = elems * (uint64_t)out->item_size;
        const uint64_t whole = total == UINT64_MAX ? (uint64_t)n : total;
        uint64_t avail = whole >= out->data_offset ? whole - (uint64_t)out->data_offset : 0;
        if (need > avail)
            return "npy: declared shape needs " + std::to_string(need) +
                   " bytes but only " + std::to_string(avail) + " present";
    }
    return "";
}

static std::string shape_str(const std::vector<int64_t>& s) {
    std::string r = "(";
    for (size_t i = 0; i < s.size(); ++i) {
        if (i) r += ", ";
        r += std::to_string(s[i]);
    }
    if (s.size() == 1) r += ",";
    r += ")";
    return r;
}

// Build an Arrow Column from a contiguous slab of N elements of dtype_id. The
// slab starts at the .npy data offset, which is not aligned to CType — read each
// element via memcpy (a typed load would be a misaligned access: UB, and it
// faults on aarch64).
template <typename CType, typename ArrowBuilder>
static std::shared_ptr<arrow::Array> make_column(const uint8_t* data, int64_t n) {
    ArrowBuilder b;
    (void)b.Reserve(n);
    for (int64_t i = 0; i < n; ++i) {
        CType v;
        std::memcpy(&v, data + (size_t)i * sizeof(CType), sizeof(CType));
        (void)b.UnsafeAppend(v);
    }
    std::shared_ptr<arrow::Array> a; (void)b.Finish(&a);
    return a;
}

// Days from 1970-01-01 to y-m-d (proleptic Gregorian; H. Hinnant's algorithm).
static int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static std::shared_ptr<arrow::DataType> special_type(const NpyHeader& h) {
    if (h.special == 'M') {
        if (h.dtype_id == arrow::Type::DATE32) return arrow::date32();
        const std::string& u = h.unit;
        return arrow::timestamp(u == "ms" ? arrow::TimeUnit::MILLI : u == "us" ? arrow::TimeUnit::MICRO
                              : u == "ns" ? arrow::TimeUnit::NANO : arrow::TimeUnit::SECOND);
    }
    if (h.special == 'm') {
        const std::string& u = h.unit;
        return arrow::duration(u == "ms" ? arrow::TimeUnit::MILLI : u == "us" ? arrow::TimeUnit::MICRO
                             : u == "ns" ? arrow::TimeUnit::NANO : arrow::TimeUnit::SECOND);
    }
    return arrow::utf8();
}

// Decode n elements of a string / datetime dtype. A value that does not fit
// the Arrow type (a date beyond int32 days, a multiplied count that
// overflows) is null, as is NaT. |S values become binary when one of them is
// not UTF-8, or when `force_binary` (another block of the column was not).
static std::shared_ptr<arrow::Array> decode_special(const NpyHeader& h, const uint8_t* data, int64_t n,
                                                    bool force_binary = false) {
    std::shared_ptr<arrow::Array> a;
    if (h.special == 'S' || h.special == 'U') {
        std::vector<std::string> vals((size_t)n);
        bool all_utf8 = true;
        for (int64_t i = 0; i < n; ++i) {
            const uint8_t* p = data + (size_t)i * h.item_size;
            std::string& v = vals[(size_t)i];
            if (h.special == 'S') {
                size_t len = h.item_size;
                while (len > 0 && p[len - 1] == 0) --len;       // numpy pads with NULs
                v.assign((const char*)p, len);
                if (all_utf8 && valid_utf8(v) != v) all_utf8 = false;
            } else {
                size_t chars = h.item_size / 4;
                auto cp_at = [&](size_t k) {
                    const uint8_t* q = p + k * 4;
                    return h.big_endian ? (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]
                                        : (uint32_t)q[3] << 24 | (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
                };
                while (chars > 0 && cp_at(chars - 1) == 0) --chars;
                for (size_t k = 0; k < chars; ++k) {
                    uint32_t c = cp_at(k);
                    if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
                    if (c < 0x80) v += (char)c;
                    else if (c < 0x800) { v += (char)(0xC0 | c >> 6); v += (char)(0x80 | (c & 0x3F)); }
                    else if (c < 0x10000) { v += (char)(0xE0 | c >> 12); v += (char)(0x80 | (c >> 6 & 0x3F));
                                            v += (char)(0x80 | (c & 0x3F)); }
                    else { v += (char)(0xF0 | c >> 18); v += (char)(0x80 | (c >> 12 & 0x3F));
                           v += (char)(0x80 | (c >> 6 & 0x3F)); v += (char)(0x80 | (c & 0x3F)); }
                }
            }
        }
        if (all_utf8 && !force_binary) {
            arrow::StringBuilder b;
            for (auto& v : vals) (void)b.Append(v);
            (void)b.Finish(&a);
        } else {                                     // |S holding arbitrary bytes
            arrow::BinaryBuilder b;
            for (auto& v : vals) (void)b.Append(v);
            (void)b.Finish(&a);
        }
        return a;
    }
    // datetime64 / timedelta64
    const std::string& u = h.unit;
    int64_t scale = h.mult;                          // multiply raw counts by this
    if (u == "h") scale *= 3600;
    else if (u == "m") scale *= 60;
    else if (u == "W") scale *= 7;
    else if (u == "D" && h.special == 'm') scale *= 86400;
    auto checked = [&](int64_t v, int64_t k, int64_t* out) {
        return !__builtin_mul_overflow(v, k, out);
    };
    if (h.dtype_id == arrow::Type::DATE32) {
        arrow::Date32Builder b; (void)b.Reserve(n);
        for (int64_t i = 0; i < n; ++i) {
            int64_t v; std::memcpy(&v, data + (size_t)i * 8, 8);
            int64_t days = 0;
            bool ok = v != INT64_MIN;
            if (ok && (u == "Y" || u == "M")) {
                int64_t cnt;
                ok = checked(v, h.mult, &cnt) && cnt > -100000000 && cnt < 100000000;
                if (ok) {
                    int64_t y = 1970, mo = 1;
                    if (u == "Y") y += cnt;
                    else { int64_t q = cnt >= 0 ? cnt / 12 : -((-cnt + 11) / 12); y += q; mo += cnt - q * 12; }
                    days = days_from_civil(y, mo, 1);
                }
            } else if (ok) {
                ok = checked(v, scale, &days);
            }
            if (ok && days >= INT32_MIN && days <= INT32_MAX) (void)b.UnsafeAppend((int32_t)days);
            else (void)b.UnsafeAppendNull();
        }
        (void)b.Finish(&a);
        return a;
    }
    std::unique_ptr<arrow::ArrayBuilder> ab;
    (void)arrow::MakeBuilder(arrow::default_memory_pool(), special_type(h), &ab);
    for (int64_t i = 0; i < n; ++i) {
        int64_t v; std::memcpy(&v, data + (size_t)i * 8, 8);
        int64_t t;
        if (v == INT64_MIN || !checked(v, scale, &t)) { (void)ab->AppendNull(); continue; }
        if (h.special == 'm') (void)static_cast<arrow::DurationBuilder*>(ab.get())->Append(t);
        else                  (void)static_cast<arrow::TimestampBuilder*>(ab.get())->Append(t);
    }
    (void)ab->Finish(&a);
    return a;
}

static std::shared_ptr<arrow::Array>
slab_to_arrow(const NpyHeader& h, const uint8_t* data, int64_t n, bool force_binary = false) {
    using T = arrow::Type;
    if (h.unsupported) {                             // a field shown as its bytes
        arrow::BinaryBuilder b;
        for (int64_t i = 0; i < n; ++i) (void)b.Append(data + (size_t)i * h.item_size, (int32_t)h.item_size);
        std::shared_ptr<arrow::Array> a;
        (void)b.Finish(&a);
        return a;
    }
    if (h.big_endian && h.special != 'S' && h.special != 'U' && h.item_size > 1) {
        std::vector<uint8_t> swapped((size_t)n * h.item_size);
        for (size_t at = 0; at < swapped.size(); at += h.item_size)
            std::reverse_copy(data + at, data + at + h.item_size, swapped.data() + at);
        NpyHeader native = h;
        native.big_endian = false;
        return slab_to_arrow(native, swapped.empty() ? data : swapped.data(), n, force_binary);
    }
    if (h.special) return decode_special(h, data, n, force_binary);
    switch (h.dtype_id) {
        case T::BOOL: {
            // numpy bool is 1 byte (0/1). Arrow BoolBuilder appends bool.
            arrow::BooleanBuilder b; (void)b.Reserve(n);
            for (int64_t i = 0; i < n; ++i) (void)b.UnsafeAppend(data[i] != 0);
            std::shared_ptr<arrow::Array> a; (void)b.Finish(&a);
            return a;
        }
        case T::INT8:   return make_column<int8_t,   arrow::Int8Builder>(data, n);
        case T::INT16:  return make_column<int16_t,  arrow::Int16Builder>(data, n);
        case T::INT32:  return make_column<int32_t,  arrow::Int32Builder>(data, n);
        case T::INT64:  return make_column<int64_t,  arrow::Int64Builder>(data, n);
        case T::UINT8:  return make_column<uint8_t,  arrow::UInt8Builder>(data, n);
        case T::UINT16: return make_column<uint16_t, arrow::UInt16Builder>(data, n);
        case T::UINT32: return make_column<uint32_t, arrow::UInt32Builder>(data, n);
        case T::UINT64: return make_column<uint64_t, arrow::UInt64Builder>(data, n);
        case T::HALF_FLOAT: return make_column<uint16_t, arrow::HalfFloatBuilder>(data, n);
        case T::FLOAT:  return make_column<float,    arrow::FloatBuilder>(data, n);
        case T::DOUBLE: return make_column<double,   arrow::DoubleBuilder>(data, n);
        default: return nullptr;
    }
}

// The Arrow type of an array's column; |S columns holding non-UTF-8 bytes
// are binary.
static std::shared_ptr<arrow::DataType> column_type(const NpyHeader& h, bool binary) {
    using T = arrow::Type;
    if (h.unsupported) return arrow::binary();
    if (h.special == 'S') return binary ? arrow::binary() : arrow::utf8();
    if (h.special) return special_type(h);
    switch (h.dtype_id) {
        case T::BOOL:   return arrow::boolean();
        case T::INT8:   return arrow::int8();
        case T::INT16:  return arrow::int16();
        case T::INT32:  return arrow::int32();
        case T::INT64:  return arrow::int64();
        case T::UINT8:  return arrow::uint8();
        case T::UINT16: return arrow::uint16();
        case T::UINT32: return arrow::uint32();
        case T::UINT64: return arrow::uint64();
        case T::HALF_FLOAT: return arrow::float16();
        case T::FLOAT:  return arrow::float32();
        case T::DOUBLE: return arrow::float64();
        default:        return nullptr;
    }
}

static std::shared_ptr<arrow::DataType> field_type(const NpyField& f, bool binary) {
    auto t = column_type(f.type, binary);
    for (size_t k = f.dims.size(); k-- > 0;) t = arrow::list(t);
    return t;
}

// The column of field `f` from n values of it, sub-arrays as lists.
static arrow::Result<std::shared_ptr<arrow::Array>> field_array(const NpyField& f, const uint8_t* data, int64_t n,
                                                                bool binary) {
    auto a = slab_to_arrow(f.type, data, n * f.count, binary);
    for (size_t k = f.dims.size(); k-- > 0;) {
        int64_t lists = n;
        for (size_t j = 0; j < k; ++j) lists *= f.dims[j];
        ARROW_ASSIGN_OR_RAISE(std::shared_ptr<arrow::Buffer> offsets, arrow::AllocateBuffer((lists + 1) * 4));
        auto* o = reinterpret_cast<int32_t*>(offsets->mutable_data());
        for (int64_t i = 0; i <= lists; ++i) o[i] = (int32_t)(i * f.dims[k]);
        a = std::make_shared<arrow::ListArray>(arrow::list(a->type()), lists, std::move(offsets), a);
    }
    return a;
}

// The bytes of one array's data (what follows its .npy header).
class NpyBytes {
public:
    virtual ~NpyBytes() = default;
    // Bytes [off, off + n) of the data: a pointer into the source when it
    // holds them, else copied into *buf. nullptr with *err set on a failure.
    virtual const uint8_t* get(int64_t off, int64_t n, std::vector<uint8_t>* buf, std::string* err) = 0;
    // Any range costs the same (memory, a mapping); false for a source read
    // in order (a deflated .npz member), where a range far from the last one
    // costs a re-read.
    virtual bool random() const { return true; }
};

// Data in memory or in a mapped file; `keep` owns it.
class ViewBytes final : public NpyBytes {
    std::shared_ptr<const void> keep_;
    const uint8_t*              data_;
    int64_t                     size_;
    const MappedFile*           map_;   // to tell a truncated file, or null
public:
    ViewBytes(std::shared_ptr<const void> keep, const uint8_t* data, int64_t size, const MappedFile* map = nullptr)
        : keep_(std::move(keep)), data_(data), size_(size), map_(map) {}
    const uint8_t* get(int64_t off, int64_t n, std::vector<uint8_t>*, std::string* err) override {
        if (off < 0 || n < 0 || off > size_ || n > size_ - off) {
            *err = "array data ends at byte " + std::to_string(size_);
            return nullptr;
        }
        if (map_ && map_->truncated()) {
            *err = "the file was truncated while it was read";
            return nullptr;
        }
        return data_ + off;
    }
};

// Widest schema an array tab gets: one Arrow field per column, and the table
// view builds every column of the rows it prints (1,455,328 columns: 320 MB
// of schema, 7.9 s and 3.9 GB for `-t -n 3`). A wider array shows its first
// kNpyMaxCols columns as a preview, which exports refuse. An array with no
// rows declares its width without data to back it, so a header could claim
// any width; the cap bounds that too.
static constexpr int64_t kNpyMaxCols = 65536;

// One array as a table read on demand: a block of rows, only the columns
// asked for. 0-D: one cell. 1-D: one column named after the array. 2-D:
// rows × columns c0…. 3-D+: slice i of the leading axis, axis 1 as rows and
// the rest flattened (C order) as columns; change_slice moves the slice. The
// grid columns so counted are the table's, or with a structured dtype of F
// fields each is F of them: field c % F of grid column c / F.
class NpyArraySource final : public TabularSource {
    std::string               path_, name_;
    bool                      bare_;
    NpyHeader                 h_;
    std::vector<NpyField>     fields_;    // the dtype's, or one that is the whole element
    std::shared_ptr<NpyBytes> bytes_;
    int64_t                   slice_ = 0;
    // Layout of the current view: element (r, g) of the grid is
    // base_ + r * row_stride_ + col_offset(g), in elements of the data.
    int64_t                   rows_ = 0, cols_ = 0, full_cols_ = 0, block_ = 1;
    int64_t                   base_ = 0, row_stride_ = 0;
    size_t                    row_axis_ = 0;
    std::vector<int64_t>      strides_;   // F order: element stride per axis
    // The column types, set by types() on first use: an |S column's needs a
    // scan of its values, which tab listing should not pay for.
    mutable std::vector<bool>         binary_;    // per column: |S values not all UTF-8
    mutable std::shared_ptr<arrow::Schema> schema_;
    std::string               footer_;
    mutable arrow::Status     status_;

    int64_t col_offset(int64_t c) const {
        if (!h_.fortran_order || h_.shape.size() < 2) return c;
        int64_t off = 0, rem = c;
        for (size_t axis = h_.shape.size(); axis-- > row_axis_ + 1;) {
            off += (rem % h_.shape[axis]) * strides_[axis];
            rem /= h_.shape[axis];
        }
        return off;
    }
    // Elements [first, last] spanning column c's rows [r0, r0 + n).
    std::pair<int64_t, int64_t> col_span(int64_t c, int64_t r0, int64_t n) const {
        const int64_t first = base_ + r0 * row_stride_ + col_offset(c);
        return {first, first + (n - 1) * row_stride_};
    }
    // Rows [r0, r0 + n) of the columns in `want` (each set column true),
    // gathered one column at a time into contiguous slabs: `fn(c, slab)`.
    template <typename Fn>
    arrow::Status gather(int64_t r0, int64_t n, const std::vector<int64_t>& cols, Fn fn) {
        if (n <= 0 || cols.empty()) {
            for (int64_t c : cols) fn(c, (const uint8_t*)nullptr);
            return arrow::Status::OK();
        }
        const size_t item = h_.item_size;
        // One read covering every requested column's rows: for C order a run
        // of whole rows, at most a block's worth of elements.
        int64_t lo = INT64_MAX, hi = -1;
        for (int64_t c : cols) {
            const auto [a, b] = col_span(c, r0, n);
            lo = std::min(lo, a);
            hi = std::max(hi, b);
        }
        // A source read in order (a deflated member) fetches whole rows of
        // a C-order chunk, which it keeps, so another set of columns of the
        // same rows does not inflate that stretch of the member again.
        if (!bytes_->random() && !(h_.fortran_order && h_.shape.size() >= 2)) {
            lo = base_ + r0 * row_stride_;
            hi = base_ + (r0 + n) * row_stride_ - 1;
        }
        std::vector<uint8_t> buf, slab((size_t)n * item);
        std::string err;
        const uint8_t* base = bytes_->get(lo * (int64_t)item, (hi - lo + 1) * (int64_t)item, &buf, &err);
        if (!base) return arrow::Status::IOError("'", path_, "' / '", name_, "': ", err);
        for (int64_t c : cols) {
            const int64_t first = col_span(c, r0, n).first - lo;
            if (row_stride_ == 1) {
                std::memcpy(slab.data(), base + first * item, (size_t)n * item);
            } else {
                for (int64_t r = 0; r < n; ++r)
                    std::memcpy(slab.data() + (size_t)r * item, base + (first + r * row_stride_) * item, item);
            }
            fn(c, slab.data());
        }
        return arrow::Status::OK();
    }

    void layout() {
        const auto& sh = h_.shape;
        const std::string fmt = std::string("Format: NumPy ") + (bare_ ? "NPY" : "NPZ");
        base_ = 0;
        row_axis_ = 0;
        strides_.assign(sh.size(), 1);
        for (size_t i = 1; i < sh.size(); ++i) strides_[i] = strides_[i - 1] * sh[i - 1];
        if (sh.empty()) {
            rows_ = 1; cols_ = 1; row_stride_ = 1;
            footer_ = fmt + "  |  Array: " + name_ + "  |  scalar  |  dtype: " + h_.dtype_str;
        } else if (sh.size() == 1) {
            rows_ = sh[0]; cols_ = 1; row_stride_ = 1;
            footer_ = fmt + "  |  Array: " + name_ + "  |  " + shape_str(sh) + "  |  dtype: " + h_.dtype_str;
        } else if (sh.size() == 2) {
            rows_ = sh[0]; cols_ = sh[1];
            row_stride_ = h_.fortran_order ? 1 : sh[1];
            footer_ = fmt + "  |  Array: " + name_ + "  |  " + shape_str(sh) + "  |  dtype: " + h_.dtype_str;
        } else if (sh[0] <= 0) {
            // Empty leading axis (e.g. shape (0, …)): nothing to slice.
            rows_ = 0; cols_ = 1; row_stride_ = 1;
            footer_ = fmt + "  |  Array: " + name_ + "  |  " + shape_str(sh) + "  |  dtype: " + h_.dtype_str +
                      "  |  empty";
        } else {
            slice_ = std::clamp<int64_t>(slice_, 0, sh[0] - 1);
            rows_ = sh[1];
            cols_ = 1;
            for (size_t i = 2; i < sh.size(); ++i) cols_ *= sh[i];
            row_axis_ = 1;
            if (h_.fortran_order) {
                base_ = slice_;                // strides_[0] == 1
                row_stride_ = strides_[1];
            } else {
                base_ = slice_ * rows_ * cols_;
                row_stride_ = cols_;
            }
            std::string desc = "[" + std::to_string(slice_) + ", :, :";
            for (size_t i = 3; i < sh.size(); ++i) desc += ", :";
            desc += "]";
            footer_ = fmt + "  |  Array: " + name_ + "  |  " + shape_str(sh) + "  |  dtype: " + h_.dtype_str +
                      "  |  slice " + desc + " (" + std::to_string(slice_ + 1) + "/" + std::to_string(sh[0]) +
                      ")  |  [ / ] step slice  •  :slice N jumps";
        }
        if (__builtin_mul_overflow(cols_, (int64_t)fields_.size(), &full_cols_)) full_cols_ = INT64_MAX;
        const int64_t grid = cols_;
        cols_ = std::min(full_cols_, kNpyMaxCols);
        if (cols_ < full_cols_)
            footer_ += "  |  showing first " + std::to_string(cols_) + " of " + std::to_string(full_cols_) +
                       " columns";
        block_ = std::clamp<int64_t>((int64_t{1} << 20) / std::max<int64_t>(cols_, 1), 1, 65536);
        // A row of long strings or records: at most 64 MiB of them a block.
        const int64_t row_bytes = std::min<int64_t>(grid, kNpyMaxCols) * (int64_t)h_.item_size;
        block_ = std::min(block_, std::max<int64_t>((int64_t{64} << 20) / std::max<int64_t>(row_bytes, 1), 1));
        schema_.reset();
    }

    // Field f's values in `slab`, n whole elements: in place, or copied to *buf.
    const uint8_t* field_values(const NpyField& f, const uint8_t* slab, int64_t n, std::vector<uint8_t>* buf) const {
        static const uint8_t kNone = 0;
        const size_t len = f.type.item_size * (size_t)f.count;
        if (!slab || n <= 0 || len == 0) return &kNone;
        if (len == h_.item_size) return slab;
        buf->resize((size_t)n * len);
        for (int64_t r = 0; r < n; ++r)
            std::memcpy(buf->data() + (size_t)r * len, slab + (size_t)r * h_.item_size + f.offset, len);
        return buf->data();
    }
    const NpyField& field_of(int64_t c) const { return fields_[(size_t)c % fields_.size()]; }
    // The grid columns of the sorted columns `cols`, each once.
    std::vector<int64_t> grid_of(const std::vector<int64_t>& cols) const {
        std::vector<int64_t> g;
        for (int64_t c : cols)
            if (g.empty() || g.back() != c / (int64_t)fields_.size()) g.push_back(c / (int64_t)fields_.size());
        return g;
    }

    void types() const {
        if (schema_) return;
        auto* self = const_cast<NpyArraySource*>(this);
        // |S: a column is binary when any of its values is not UTF-8, as the
        // whole-column build decided.
        binary_.assign((size_t)cols_, false);
        const int64_t nf = (int64_t)fields_.size();
        std::vector<int64_t> bytes;                  // the |S columns
        for (int64_t c = 0; c < cols_; ++c)
            if (field_of(c).type.special == 'S') bytes.push_back(c);
        if (!bytes.empty() && rows_ > 0) {
            std::vector<uint8_t> buf;
            for (int64_t r0 = 0; r0 < rows_ && status_.ok(); r0 += block_) {
                const int64_t n = std::min(block_, rows_ - r0);
                status_ = self->gather(r0, n, grid_of(bytes), [&](int64_t g, const uint8_t* slab) {
                    for (int64_t c = g * nf; c < std::min(cols_, (g + 1) * nf); ++c) {
                        const NpyField& f = field_of(c);
                        if (f.type.special != 'S' || binary_[(size_t)c]) continue;
                        const uint8_t* vals = field_values(f, slab, n, &buf);
                        for (int64_t r = 0; r < n * f.count && !binary_[(size_t)c]; ++r) {
                            const uint8_t* p = vals + (size_t)r * f.type.item_size;
                            size_t len = f.type.item_size;
                            while (len > 0 && p[len - 1] == 0) --len;
                            std::string v((const char*)p, len);
                            if (valid_utf8(v) != v) binary_[(size_t)c] = true;
                        }
                    }
                });
            }
        }
        arrow::FieldVector fields;
        fields.reserve((size_t)cols_);
        for (int64_t c = 0; c < cols_; ++c) {
            const NpyField& f = field_of(c);
            std::string name = h_.shape.size() <= 1 ? f.name : "c" + std::to_string(c / nf);
            if (h_.shape.size() > 1 && !h_.fields.empty()) name += "." + f.name;
            fields.push_back(arrow::field(std::move(name), field_type(f, binary_[(size_t)c])));
        }
        schema_ = arrow::schema(std::move(fields));
    }

public:
    NpyArraySource(std::string path, std::string name, bool bare, NpyHeader h, std::shared_ptr<NpyBytes> bytes,
                   int64_t slice = 0)
        : path_(std::move(path)), name_(std::move(name)), bare_(bare), h_(std::move(h)), bytes_(std::move(bytes)),
          slice_(std::max<int64_t>(slice, 0)) {
        fields_ = h_.fields;
        if (fields_.empty()) {
            NpyField whole;
            whole.name = name_;
            whole.type = h_;
            fields_.push_back(std::move(whole));
        }
        layout();
        // layout() keeps the slice in range. Another one than --slice named
        // is an error; stepping to a slice clears it.
        if (slice_count() >= 0 && slice > slice_)
            status_ = arrow::Status::IndexError("--slice ", slice, ": '", name_, "' has ", slice_count(),
                                                slice_count() == 1 ? " slice" : " slices",
                                                " (0 to ", std::max<int64_t>(slice_count() - 1, 0), ")");
    }
    std::shared_ptr<arrow::Schema> schema() const override { types(); return schema_; }
    int64_t total_rows() const override { return rows_; }
    int num_chunks() const override { return (int)((rows_ + block_ - 1) / block_); }
    ChunkMeta chunk_meta(int i) const override {
        const int64_t first = (int64_t)i * block_;
        return {first, std::max<int64_t>(0, std::min(block_, rows_ - first))};
    }
    bool random_access() const override { return true; }
    arrow::Status read_status() const override { types(); return status_; }
    const std::string& path() const override { return path_; }
    std::string footer() const override { return footer_; }
    std::string tab_label() const override { return name_; }
    PreviewLimit preview_limit() const override {
        if (cols_ >= full_cols_) return PreviewLimit{};
        return PreviewLimit{rows_, rows_, cols_, full_cols_};
    }
    arrow::Status read_chunk(int i, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) override {
        types();
        ARROW_RETURN_NOT_OK(status_);
        const ChunkMeta m = chunk_meta(i);
        std::vector<int64_t> want;   // distinct, in order
        for (int c : cols) {
            if (c < 0 || c >= cols_) return arrow::Status::IndexError("column ", c, " of ", cols_);
            want.push_back(c);
        }
        std::sort(want.begin(), want.end());
        want.erase(std::unique(want.begin(), want.end()), want.end());
        std::unordered_map<int64_t, std::shared_ptr<arrow::Array>> by_col;
        const int64_t nf = (int64_t)fields_.size();
        arrow::Status made;
        std::vector<uint8_t> buf;
        auto st = gather(m.first_row, m.num_rows, grid_of(want), [&](int64_t g, const uint8_t* slab) {
            for (auto c = std::lower_bound(want.begin(), want.end(), g * nf); c != want.end() && *c / nf == g; ++c) {
                const NpyField& f = field_of(*c);
                auto a = field_array(f, field_values(f, slab, m.num_rows, &buf), m.num_rows, binary_[(size_t)*c]);
                if (a.ok()) by_col[*c] = *a;
                else made = a.status();
            }
        });
        if (st.ok()) st = made;
        if (!st.ok()) {
            status_ = st;
            return st;
        }
        arrow::FieldVector fields;
        arrow::ArrayVector arrays;
        for (int c : cols) {
            fields.push_back(schema_->field(c));
            arrays.push_back(by_col[c]);
        }
        *out = arrow::Table::Make(arrow::schema(std::move(fields)), arrays, m.num_rows);
        return arrow::Status::OK();
    }
    int64_t slice_count() const override { return h_.shape.size() >= 3 ? h_.shape[0] : -1; }
    int64_t slice() const override { return slice_; }
    bool change_slice(int delta, bool absolute, int64_t target) override {
        if (h_.shape.size() < 3 || h_.shape[0] <= 0) return false;
        int64_t idx = absolute ? target : slice_ + delta;
        idx = std::clamp<int64_t>(idx, 0, h_.shape[0] - 1);
        if (idx == slice_) return false;
        slice_ = idx;
        status_ = arrow::Status::OK();
        layout();
        return true;
    }
};

// One ZIP member (one .npy): its name, parsed header and where its bytes
// are. Only the header is read at open; the data when its tab reads it.
struct Entry {
    std::string name;                 // without .npy suffix
    NpyHeader   header;
    uint64_t    cd_pos   = 0;         // its central-directory entry (unzSetOffset64)
    bool        stored   = false;     // compression method 0
    int64_t     data_pos = -1;        // stored: file offset of the member's first byte, -1 unknown
    uint64_t    size     = 0;         // declared uncompressed size
    // A deflated member found in the mapped archive: where its compressed
    // bytes are. comp_pos -1: read through the zip library.
    int64_t     comp_pos  = -1;
    uint64_t    comp_size = 0;
};

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

// Where a member's bytes are, read from its central-directory entry at `cd`
// and its local header (ZIP64 sizes and offsets included). False when a
// signature does not match or a field points outside the file; the member
// is then read through the zip library instead.
struct MemberLoc {
    uint64_t data      = 0;   // file offset of the member's first byte
    uint64_t comp_size = 0;   // bytes it occupies in the archive
    uint16_t method    = 0;   // 0 stored, 8 deflated
    uint16_t flags     = 0;   // bit 0: encrypted
};
static bool member_location(const MappedFile& f, uint64_t cd, MemberLoc* out) {
    const uint8_t* d = f.data();
    const uint64_t n = f.size();
    if (cd > n || n - cd < 46 || le32(d + cd) != 0x02014b50) return false;
    const uint8_t* c = d + cd;
    const uint16_t name_len = le16(c + 28), extra_len = le16(c + 30);
    if (n - cd < 46u + name_len + extra_len) return false;
    uint64_t comp = le32(c + 20), local = le32(c + 42);
    const bool comp64 = comp == 0xFFFFFFFFu, local64 = local == 0xFFFFFFFFu;
    if (comp64 || local64) {
        // ZIP64 extra field: the 8-byte values present are those whose
        // 32-bit field is 0xFFFFFFFF, in the order uncompressed, compressed,
        // local header offset.
        const uint8_t* x = c + 46 + name_len;
        const uint8_t* end = x + extra_len;
        bool found = false;
        while (x + 4 <= end) {
            const uint16_t id = le16(x), len = le16(x + 2);
            if (x + 4 + len > end) break;
            if (id == 0x0001) {
                size_t at = 0;
                if (le32(c + 24) == 0xFFFFFFFFu) at += 8;
                if (comp64) {
                    if (at + 8 > len) return false;
                    comp = le64(x + 4 + at);
                    at += 8;
                }
                if (local64) {
                    if (at + 8 > len) return false;
                    local = le64(x + 4 + at);
                }
                found = true;
                break;
            }
            x += 4 + len;
        }
        if (!found) return false;
    }
    if (local > n || n - local < 30 || le32(d + local) != 0x04034b50) return false;
    const uint64_t data = local + 30 + le16(d + local + 26) + le16(d + local + 28);
    if (data > n) return false;
    out->data      = data;
    out->comp_size = comp;
    out->method    = le16(c + 10);
    out->flags     = le16(c + 8);
    return true;
}

// File offset of a stored member's first data byte; -1 when the member is
// not found (member_location) or the .npy magic is not there.
static int64_t member_data_pos(const MappedFile& f, uint64_t cd) {
    MemberLoc loc;
    if (!member_location(f, cd, &loc)) return -1;
    if (f.size() - loc.data < 6 || std::memcmp(f.data() + loc.data, "\x93NUMPY", 6) != 0) return -1;
    return (int64_t)loc.data;
}

// The first bytes of a member, through the end of its .npy header.
// `next(buf, n)` returns up to n further member bytes: 0 at the member's end,
// negative on a read error.
template <class Next>
static std::string read_member_header(Next next, std::vector<uint8_t>* out) {
    auto read_to = [&](size_t want) -> bool {
        while (out->size() < want) {
            uint8_t chunk[64 * 1024];
            const int r = next(chunk, (unsigned)std::min<size_t>(sizeof(chunk), want - out->size()));
            if (r <= 0) return r == 0;
            out->insert(out->end(), chunk, chunk + r);
        }
        return true;
    };
    out->clear();
    if (!read_to(12)) return "read error";
    if (out->size() < 10) return "";   // parse_npy_header reports it
    const uint8_t major = (*out)[6];
    size_t need = 0;
    if (major == 1) need = 10 + le16(out->data() + 8);
    else if ((major == 2 || major == 3) && out->size() >= 12) need = 12 + (size_t)le32(out->data() + 8);
    else return "";
    if (need > (size_t{1} << 24)) return "npy: header of " + std::to_string(need) + " bytes";
    if (!read_to(need)) return "read error";
    return "";
}

// List the archive: each member's name, header and location. Member data is
// not read.
static std::string load_archive(const std::string& path, const MappedFile* map, std::vector<Entry>* out) {
    unzFile zf = unzOpen(path.c_str());
    if (!zf) return "Cannot open '" + path + "' as NPZ (zip)";
    std::unique_ptr<void, int (*)(unzFile)> guard(zf, unzClose);
    if (unzGoToFirstFile(zf) != UNZ_OK) return "'" + path + "': NPZ archive is empty";
    do {
        char name_buf[1024] = {0};
        unz_file_info64 info{};
        if (unzGetCurrentFileInfo64(zf, &info, name_buf, sizeof(name_buf) - 1, nullptr, 0, nullptr, 0) != UNZ_OK)
            return "'" + path + "': cannot read NPZ entry metadata";
        std::string name = name_buf;
        // Strip .npy suffix.
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".npy") == 0)
            name.resize(name.size() - 4);
        Entry e;
        e.name   = name;
        e.cd_pos = (uint64_t)unzGetOffset64(zf);
        e.stored = info.compression_method == 0;
        e.size   = (uint64_t)info.uncompressed_size;
        // A stored member's header is read from the mapped archive, so it
        // does not depend on the zip library's ZIP64 support (minizip 1.1
        // on LP64 does not read ZIP64 local-header offsets).
        if (e.stored && map) e.data_pos = member_data_pos(*map, e.cd_pos);
        if (MemberLoc loc; !e.stored && map && member_location(*map, e.cd_pos, &loc) &&
                           loc.method == 8 && !(loc.flags & 1)) {
            e.comp_pos  = (int64_t)loc.data;
            e.comp_size = std::min<uint64_t>(loc.comp_size, map->size() - loc.data);
        }
        std::vector<uint8_t> head;
        std::string err;
        if (e.data_pos >= 0) {
            const uint8_t* p = map->data() + e.data_pos;
            uint64_t left = std::min<uint64_t>(e.size, map->size() - (uint64_t)e.data_pos);
            err = read_member_header([&](uint8_t* buf, unsigned n) -> int {
                const unsigned k = (unsigned)std::min<uint64_t>(n, left);
                std::memcpy(buf, p, k);
                p += k;
                left -= k;
                return (int)k;
            }, &head);
        } else {
            if (unzOpenCurrentFile(zf) != UNZ_OK)
                return "'" + path + "': cannot open '" + name + "' inside NPZ";
            err = read_member_header([&](uint8_t* buf, unsigned n) {
                return unzReadCurrentFile(zf, buf, n);
            }, &head);
            unzCloseCurrentFile(zf);
        }
        if (err == "read error") return "'" + path + "': read error in '" + name + "'";
        if (!err.empty()) return "'" + path + "' / '" + name + "': " + err;
        // `uncompressed_size` comes from the central directory, so it is
        // untrusted: the data is checked against it here, and against what
        // the member really holds when it is read.
        err = parse_npy_header(head.data(), head.size(), &e.header, e.size);
        if (!err.empty()) return "'" + path + "' / '" + name + "': " + err;
        // A ZIP may carry two members with the same name; numpy's np.load keeps
        // the last (its central-directory dict overwrites earlier keys), so the
        // earlier bytes are dead. Match that — overwrite the existing entry in
        // place (its first position, the later value) instead of appending a
        // second, unreachable tab. Warn so the replaced member is not dropped
        // silently.
        bool merged = false;
        for (auto& prev : *out) {
            if (prev.name == name) {
                std::fprintf(stderr,
                    "vv: NPZ '%s': member '%s' appears more than once; "
                    "showing the last, as numpy does\n",
                    path.c_str(), name.c_str());
                prev = std::move(e);
                merged = true;
                break;
            }
        }
        if (!merged) out->push_back(std::move(e));
    } while (unzGoToNextFile(zf) == UNZ_OK);
    return "";
}

// A deflated member's data, inflated in order through the zip library (the
// path for a member DeflateBytes cannot take: no mapping, or not found in
// it): get() reads forward from where the last one stopped, and a range
// before it inflates the member again from its start. Only the range asked
// for is kept.
class ZipStreamBytes final : public NpyBytes {
    std::string path_, name_;
    uint64_t    cd_pos_, skip_;      // skip_: the .npy header's bytes
    unzFile     zf_  = nullptr;
    uint64_t    pos_ = 0;            // member bytes inflated so far
    // The last range read, kept: a range inside it is served from here.
    std::vector<uint8_t> last_;
    int64_t              last_off_ = -1;
    void close() {
        if (zf_) { unzCloseCurrentFile(zf_); unzClose(zf_); zf_ = nullptr; }
    }
    bool reopen(std::string* err) {
        close();
        pos_ = 0;
        zf_ = unzOpen(path_.c_str());
        if (!zf_ || unzSetOffset64(zf_, cd_pos_) != UNZ_OK || unzOpenCurrentFile(zf_) != UNZ_OK) {
            close();
            *err = "cannot open '" + name_ + "' inside NPZ";
            return false;
        }
        return true;
    }
    // Inflate n bytes, appended to *dst (null: discarded). *dst grows with
    // the bytes inflated, not with n: sizes come from the archive and are
    // untrusted, so a member that is shorter fails here at its real end.
    bool read(std::vector<uint8_t>* dst, uint64_t n, std::string* err) {
        uint8_t chunk[64 * 1024];
        while (n > 0) {
            const unsigned want = (unsigned)std::min<uint64_t>(n, sizeof(chunk));
            const int r = unzReadCurrentFile(zf_, chunk, want);
            if (r <= 0) {
                *err = r < 0 ? "read error in '" + name_ + "'"
                             : "'" + name_ + "' ends at byte " + std::to_string(pos_) + ", before its data does";
                close();
                return false;
            }
            if (dst) dst->insert(dst->end(), chunk, chunk + r);
            pos_ += (uint64_t)r;
            n -= (uint64_t)r;
        }
        return true;
    }
public:
    ZipStreamBytes(std::string path, std::string name, uint64_t cd_pos, uint64_t header_bytes)
        : path_(std::move(path)), name_(std::move(name)), cd_pos_(cd_pos), skip_(header_bytes) {}
    ~ZipStreamBytes() override { close(); }
    bool random() const override { return false; }
    const uint8_t* get(int64_t off, int64_t n, std::vector<uint8_t>* buf, std::string* err) override {
        if (last_off_ >= 0 && off >= last_off_ && off + n <= last_off_ + (int64_t)last_.size())
            return last_.data() + (off - last_off_);
        (void)buf;
        const uint64_t at = skip_ + (uint64_t)off;
        if (!zf_ || at < pos_)
            if (!reopen(err)) return nullptr;
        last_off_ = -1;
        if (!read(nullptr, at - pos_, err)) return nullptr;
        last_.clear();
        last_.reserve((size_t)std::min<int64_t>(n, int64_t{64} << 20));
        if (!read(&last_, (uint64_t)n, err)) return nullptr;
        last_off_ = off;
        static const uint8_t kEmpty = 0;
        return last_.empty() ? &kEmpty : last_.data();
    }
};

// Output bytes between two inflate checkpoints of a deflated member:
// 4 MiB, or 1/1024 of a larger member, so a member keeps at most 1024
// checkpoints (32 KiB of window each). VV_NPZ_CHECKPOINT_BYTES overrides it
// (the test suite restores from checkpoints in a small member that way).
static uint64_t checkpoint_span(uint64_t member_size) {
    static const uint64_t forced = [] () -> uint64_t {
        if (const char* e = std::getenv("VV_NPZ_CHECKPOINT_BYTES")) {
            char*     end = nullptr;
            long long v   = std::strtoll(e, &end, 10);
            if (end != e && v > 0) return (uint64_t)v;
        }
        return 0;
    }();
    if (forced) return forced;
    return std::max<uint64_t>(uint64_t{4} << 20, member_size / 1024);
}

// A deflated member's data, inflated from the mapped archive. A range ahead
// of the stream is read forward; one behind it restarts from the nearest
// checkpoint, not from the member's start. A checkpoint is the inflate state
// at a deflate block boundary (input offset, the bits of its last byte still
// unused, the 32 KiB of output before it), recorded every `span` bytes the
// first time the stream passes there. Only the range asked for is kept.
class DeflateBytes final : public NpyBytes {
    struct Point {
        uint64_t             out = 0, in = 0;   // member bytes produced / compressed bytes consumed
        int                  bits = 0;          // unused bits of in[in - 1]
        std::vector<uint8_t> window;
    };
    std::shared_ptr<const void> keep_;
    const MappedFile*           map_;           // to tell a truncated file, or null
    std::string                 name_;
    const uint8_t*              in_;
    uint64_t                    in_size_, skip_, span_;
    z_stream                    zs_{};
    bool                        init_ = false;  // zs_ holds an inflate state
    bool                        live_ = false;  // ... positioned at pos_
    uint64_t                    pos_ = 0;       // member bytes produced by zs_
    uint64_t                    frontier_ = 0;  // member bytes checkpointed through
    std::vector<Point>          points_;        // ascending; [0] is the member's start
    // The last range read, kept: a range inside it is served from here.
    std::vector<uint8_t>        last_;
    int64_t                     last_off_ = -1;

    bool restore(const Point& p, std::string* err) {
        live_ = false;
        const int rc = init_ ? inflateReset2(&zs_, -15) : inflateInit2(&zs_, -15);
        if (rc != Z_OK) {
            *err = "cannot inflate '" + name_ + "'";
            return false;
        }
        init_ = true;
        zs_.next_in  = const_cast<Bytef*>(in_ + p.in);
        zs_.avail_in = 0;
        if (p.bits && inflatePrime(&zs_, p.bits, in_[p.in - 1] >> (8 - p.bits)) != Z_OK) {
            *err = "cannot inflate '" + name_ + "'";
            return false;
        }
        if (!p.window.empty() &&
            inflateSetDictionary(&zs_, p.window.data(), (uInt)p.window.size()) != Z_OK) {
            *err = "cannot inflate '" + name_ + "'";
            return false;
        }
        pos_  = p.out;
        live_ = true;
        return true;
    }
    // Inflate n bytes, appended to *dst (null: discarded). *dst grows with
    // the bytes inflated, not with n: sizes come from the archive and are
    // untrusted, so a member that is shorter fails here at its real end.
    bool read(std::vector<uint8_t>* dst, uint64_t n, std::string* err) {
        uint8_t chunk[64 * 1024];
        while (n > 0) {
            if (map_ && map_->truncated()) {
                *err = "the file was truncated while it was read";
                live_ = false;
                return false;
            }
            if (zs_.avail_in == 0) {
                const uint64_t left = in_size_ - (uint64_t)(zs_.next_in - in_);
                zs_.avail_in = (uInt)std::min<uint64_t>(left, uint64_t{1} << 30);
            }
            const uInt had_in = zs_.avail_in;
            zs_.next_out  = chunk;
            zs_.avail_out = (uInt)std::min<uint64_t>(n, sizeof(chunk));
            const int    rc  = inflate(&zs_, Z_BLOCK);
            const size_t got = (size_t)(zs_.next_out - chunk);
            if (dst) dst->insert(dst->end(), chunk, chunk + got);
            pos_ += got;
            n    -= got;
            if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
                *err = "read error in '" + name_ + "'";
                live_ = false;
                return false;
            }
            if (n > 0 && (rc == Z_STREAM_END || (got == 0 && zs_.avail_in == had_in))) {
                // The stream ended, or made no progress with all its input.
                *err = "'" + name_ + "' ends at byte " + std::to_string(pos_) + ", before its data does";
                live_ = false;
                return false;
            }
            if (pos_ <= frontier_) continue;
            frontier_ = pos_;
            // At a block boundary that is not the stream's end, far enough
            // past the last checkpoint: record one.
            if (rc == Z_OK && (zs_.data_type & 128) && !(zs_.data_type & 64) &&
                pos_ - points_.back().out >= span_) {
                Point p;
                p.out  = pos_;
                p.in   = (uint64_t)(zs_.next_in - in_);
                p.bits = zs_.data_type & 7;
                p.window.resize(32768);
                uInt len = 0;
                if (inflateGetDictionary(&zs_, p.window.data(), &len) != Z_OK) continue;
                p.window.resize(len);
                p.window.shrink_to_fit();
                points_.push_back(std::move(p));
            }
        }
        return true;
    }
public:
    DeflateBytes(std::shared_ptr<const void> keep, const MappedFile* map, std::string name,
                 const uint8_t* in, uint64_t in_size, uint64_t header_bytes, uint64_t span)
        : keep_(std::move(keep)), map_(map), name_(std::move(name)), in_(in), in_size_(in_size),
          skip_(header_bytes), span_(std::max<uint64_t>(span, 1)), points_(1) {}
    ~DeflateBytes() override { if (init_) inflateEnd(&zs_); }
    bool random() const override { return false; }
    const uint8_t* get(int64_t off, int64_t n, std::vector<uint8_t>*, std::string* err) override {
        if (last_off_ >= 0 && off >= last_off_ && off + n <= last_off_ + (int64_t)last_.size())
            return last_.data() + (off - last_off_);
        const uint64_t at = skip_ + (uint64_t)off;
        // The last checkpoint at or before the range; the stream itself when
        // it stands between that checkpoint and the range.
        auto it = std::upper_bound(points_.begin(), points_.end(), at,
                                   [](uint64_t v, const Point& p) { return v < p.out; });
        const Point& from = *std::prev(it);
        if (!(live_ && pos_ <= at && pos_ >= from.out))
            if (!restore(from, err)) return nullptr;
        last_off_ = -1;
        if (!read(nullptr, at - pos_, err)) return nullptr;
        last_.clear();
        last_.reserve((size_t)std::min<int64_t>(n, int64_t{64} << 20));
        if (!read(&last_, (uint64_t)n, err)) return nullptr;
        last_off_ = off;
        static const uint8_t kEmpty = 0;
        return last_.empty() ? &kEmpty : last_.data();
    }
};

// A deflated member read whole on first use (an F-order array, whose
// columns are far apart in the member), then served from memory.
class ZipWholeBytes final : public NpyBytes {
    ZipStreamBytes        stream_;   // keeps the whole member as its last range
    uint64_t              size_;
    const uint8_t*        data_ = nullptr;
    int64_t               have_ = 0;
    bool                  loaded_ = false;
    std::string           error_;
public:
    ZipWholeBytes(std::string path, std::string name, uint64_t cd_pos, uint64_t header_bytes, uint64_t data_size)
        : stream_(std::move(path), std::move(name), cd_pos, header_bytes), size_(data_size) {}
    const uint8_t* get(int64_t off, int64_t n, std::vector<uint8_t>*, std::string* err) override {
        if (!loaded_) {
            loaded_ = true;
            std::vector<uint8_t> unused;
            data_ = stream_.get(0, (int64_t)size_, &unused, &error_);
            have_ = data_ ? (int64_t)size_ : 0;
        }
        if (!error_.empty()) { *err = error_; return nullptr; }
        if (off < 0 || n < 0 || off > have_ || n > have_ - off) {
            *err = "array data ends at byte " + std::to_string(have_);
            return nullptr;
        }
        return data_ + off;
    }
};

// The summary tab's table: one row per member.
static std::shared_ptr<arrow::Table> summary_table(const std::vector<Entry>& a) {
    arrow::StringBuilder nb, sb, db, kb;
    for (const auto& e : a) {
        (void)nb.Append(e.name);
        (void)sb.Append(shape_str(e.header.shape));
        (void)db.Append(e.header.dtype_str);
        std::string kind;
        if (e.header.unsupported) {
            // descr is endian + kind + size ("<U11", "|O", "<M8[ns]").
            const char k = e.header.dtype_str.size() >= 2 ? e.header.dtype_str[1] : '?';
            kind = k == 'O' ? "(pickled / object — skipped)"
                 : (k == 'S' || k == 'U') ? "(strings — unsupported width)"
                 : (k == 'M' || k == 'm') ? "(datetime — unsupported unit)"
                 : "(unsupported dtype — skipped)";
        }
        else if (e.header.shape.empty()) kind = "scalar";
        else if (e.header.shape.size() == 1) kind = "1-D";
        else if (e.header.shape.size() == 2) kind = "2-D";
        else kind = std::to_string(e.header.shape.size()) + "-D";
        (void)kb.Append(kind);
    }
    std::shared_ptr<arrow::Array> na, sa, da, ka;
    (void)nb.Finish(&na); (void)sb.Finish(&sa);
    (void)db.Finish(&da); (void)kb.Finish(&ka);
    auto schema = arrow::schema({
        arrow::field("name",  arrow::utf8()),
        arrow::field("shape", arrow::utf8()),
        arrow::field("dtype", arrow::utf8()),
        arrow::field("kind",  arrow::utf8()),
    });
    return arrow::Table::Make(schema, {na, sa, da, ka}, (int64_t)a.size());
}

// A member's data as NpyBytes: a stored member found in the mapped
// archive is read from the mapping; a deflated one is inflated from it with
// checkpoints (C order or one axis) or whole on first use (Fortran order).
// A member not found in the mapping is inflated through the zip library.
static std::shared_ptr<NpyBytes> entry_bytes(const std::string& path, const Entry& e,
                                             const std::shared_ptr<const MappedFile>& map) {
    const NpyHeader& h = e.header;
    const uint64_t data_size = e.size >= h.data_offset ? e.size - h.data_offset : 0;
    if (e.stored && e.data_pos >= 0 && map) {
        const uint64_t at = (uint64_t)e.data_pos + h.data_offset;
        const uint64_t have = at <= map->size() ? map->size() - at : 0;
        return std::make_shared<ViewBytes>(map, map->data() + std::min<uint64_t>(at, map->size()),
                                           (int64_t)std::min(have, data_size), map.get());
    }
    if (h.fortran_order && h.shape.size() >= 2)
        return std::make_shared<ZipWholeBytes>(path, e.name, e.cd_pos, h.data_offset, data_size);
    if (e.comp_pos >= 0 && map)
        return std::make_shared<DeflateBytes>(map, map.get(), e.name, map->data() + e.comp_pos, e.comp_size,
                                              h.data_offset, checkpoint_span(e.size));
    return std::make_shared<ZipStreamBytes>(path, e.name, e.cd_pos, h.data_offset);
}

#ifdef VV_FUZZ
// Fuzz entry (see tests/fuzz/fuzz_npy.cpp): parse an untrusted .npy buffer and
// read its table, as an array tab does. parse_npy_header validates the
// declared shape against the buffer size, so an accepted header never drives
// the reads out of bounds — the harness fuzzes the real parse + read path
// (header parsing, the layout, every chunk of every column, a slice step).
void npy_fuzz_one(const uint8_t* buf, size_t n) {
    NpyHeader h;
    if (!parse_npy_header(buf, n, &h).empty()) return;
    if (h.unsupported) return;
    auto bytes = std::make_shared<ViewBytes>(nullptr, buf + h.data_offset, (int64_t)(n - h.data_offset));
    NpyArraySource src("fuzz.npy", "x", true, h, bytes);
    std::vector<int> cols;
    for (int c = 0; c < src.schema()->num_fields() && c < 64; ++c) cols.push_back(c);
    for (int i = 0; i < src.num_chunks() && i < 64; ++i) {
        std::shared_ptr<arrow::Table> t;
        (void)src.read_chunk(i, cols, &t);
    }
    if (src.has_slices()) (void)src.change_slice(1, false, 0);
}

// Fuzz entry: `buf` as a raw deflate stream (a deflated .npz member's bytes)
// read through DeflateBytes with a 4 KiB checkpoint span: forward in pieces,
// then the same pieces from the last to the first, each restored from a
// checkpoint. When zlib inflates the stream in one pass without an error,
// every piece must equal those bytes.
void deflate_fuzz_one(const uint8_t* buf, size_t n) {
    constexpr size_t kCap = size_t{1} << 20;   // inflated bytes compared
    std::vector<uint8_t> ref;
    bool valid = false;                        // no error within the first kCap bytes
    {
        z_stream zs{};
        if (inflateInit2(&zs, -15) != Z_OK) return;
        zs.next_in  = const_cast<Bytef*>(buf);
        zs.avail_in = (uInt)n;
        uint8_t chunk[64 * 1024];
        for (;;) {
            zs.next_out  = chunk;
            zs.avail_out = sizeof(chunk);
            const int rc = inflate(&zs, Z_NO_FLUSH);
            ref.insert(ref.end(), chunk, zs.next_out);
            if (rc == Z_STREAM_END || ref.size() >= kCap) { valid = true; break; }
            if (rc != Z_OK || (zs.next_out == chunk && zs.avail_in == 0)) break;
        }
        inflateEnd(&zs);
        if (ref.size() > kCap) ref.resize(kCap);
    }
    if (ref.empty()) return;
    DeflateBytes bytes(nullptr, nullptr, "fuzz", buf, n, 0, 4096);
    const size_t piece = 257 + (size_t)buf[0] * 61;
    std::vector<uint8_t> unused;
    auto check = [&](size_t off) {
        const size_t len = std::min(piece, ref.size() - off);
        std::string err;
        const uint8_t* p = bytes.get((int64_t)off, (int64_t)len, &unused, &err);
        if (valid && (!p || std::memcmp(p, ref.data() + off, len) != 0)) std::abort();
    };
    for (size_t off = 0; off < ref.size(); off += piece) check(off);
    for (size_t off = (ref.size() - 1) / piece * piece;; off -= piece) {
        check(off);
        if (off == 0) break;
    }
}
#endif

// The summary tab of an .npz; its siblings are the array tabs.
class NpzSource : public WorkbookSource {
    std::shared_ptr<std::vector<Entry>> archive_;
    std::shared_ptr<const MappedFile>   map_;      // the archive, for stored members
    int64_t                             slice_;    // where the arrays of 3+ axes open

    NpzSource(std::shared_ptr<arrow::Table> table, std::string path, std::string footer,
              std::shared_ptr<std::vector<Entry>> archive, std::shared_ptr<const MappedFile> map, int64_t slice)
        : WorkbookSource(std::move(table), std::move(path), std::move(footer)),
          archive_(std::move(archive)), map_(std::move(map)), slice_(slice) {}

public:
    // A bare .npy is a single array with no container around it: one array
    // tab over the file, mapped, with the NPZ path's parser and hardening.
    static std::string open_npy(const std::string& path, int64_t slice, std::unique_ptr<TabularSource>* out) {
        auto map = std::make_shared<MappedFile>();
        if (auto e = map->open(path); !e.empty()) return e;
        if (map->size() == 0) return "'" + path + "': empty file";
        // Tab label: the basename without the .npy suffix, mirroring how an
        // in-archive member is named.
        std::string name = path;
        if (auto slash = name.find_last_of('/'); slash != std::string::npos) name.erase(0, slash + 1);
        if (name.size() > 4 && fends_ci(name, ".npy")) name.erase(name.size() - 4);
        if (name.empty()) name = "array";
        NpyHeader h;
        std::string err = parse_npy_header(map->data(), map->size(), &h);
        if (!err.empty()) return "'" + path + "': " + err;
        if (h.unsupported)
            return "'" + path + "': unsupported dtype '" + h.dtype_str +
                   "' (arrays of Python objects, complex numbers and raw bytes are not displayed)";
        const uint8_t* data = map->data() + h.data_offset;
        const int64_t size = (int64_t)(map->size() - h.data_offset);
        const MappedFile* m = map.get();
        auto bytes = std::make_shared<ViewBytes>(std::move(map), data, size, m);
        auto array = std::make_unique<NpyArraySource>(path, name, true, std::move(h), std::move(bytes), slice);
        if (auto st = array->read_status(); !st.ok()) return st.message();
        *out = std::move(array);
        return "";
    }

    static std::string open_first(const std::string& path, int64_t slice, std::unique_ptr<NpzSource>* out) {
        auto archive = std::make_shared<std::vector<Entry>>();
        // Stored members (np.savez) are read straight from a mapping; without
        // one (an empty or unmappable file) every member goes through the zip
        // library.
        auto map = std::make_shared<MappedFile>();
        std::shared_ptr<const MappedFile> mapped;
        if (map->open(path).empty() && map->size() > 0) mapped = map;
        std::string err = load_archive(path, mapped.get(), archive.get());
        if (!err.empty()) return err;
        if (archive->empty()) return "'" + path + "': NPZ has no arrays";
        size_t tabs = 0;
        for (const auto& e : *archive) tabs += !e.header.unsupported;
        std::string footer = "Format: NumPy NPZ  |  Tab: summary  |  Arrays: " + std::to_string(archive->size());
        if (tabs) footer += "  |  +" + std::to_string(tabs) + " more tab(s)";
        auto table = summary_table(*archive);
        out->reset(new NpzSource(std::move(table), path, std::move(footer), std::move(archive), std::move(mapped),
                                 slice));
        return "";
    }

    std::string tab_label() const override { return "summary"; }

    // One tab per displayable array, in archive order.
    std::vector<std::unique_ptr<TabularSource>> open_sibling_sheets() const override {
        std::vector<std::unique_ptr<TabularSource>> result;
        for (const auto& e : *archive_) {
            if (e.header.unsupported) continue;
            result.push_back(std::make_unique<NpyArraySource>(path(), e.name, false, e.header,
                                                              entry_bytes(path(), e, map_), slice_));
        }
        return result;
    }
};

std::string open_npz_source(const std::string& path, int64_t slice, std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<NpzSource> s;
    std::string e = NpzSource::open_first(path, slice, &s);
    if (e.empty()) *out = std::move(s);
    return e;
}
std::string open_npy_source(const std::string& path, int64_t slice, std::unique_ptr<TabularSource>* out) {
    return NpzSource::open_npy(path, slice, out);
}

}  // namespace npz
