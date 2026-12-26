// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Flow cytometry standard files (.fcs, 2.0 to 3.2): a header with the offsets
// of the segments, a TEXT segment of keyword / value pairs and a DATA segment
// of events, a value per parameter. Tabs: `events` (a column per parameter,
// read by its place in the file, a chunk at a time), `parameters` and
// `keywords`; a file of several data sets has these for each. Values are as
// stored: no compensation, gain or logarithmic scale is applied.

#include "internal.hpp"

namespace {

constexpr int64_t kChunkRows  = 65536;
constexpr int64_t kMaxText    = 256 << 20;       // a TEXT segment larger than this is not one
constexpr int     kMaxParams  = 100000;
constexpr size_t  kMaxDatasets = 1000;

struct Param {
    std::string name, stain, range, column;      // $PnN, $PnS, $PnR, the column's name
    char        type  = 'F';                     // I, F or D
    int         bytes = 4;
    int64_t     offset = 0;                      // in the event's record
    uint64_t    mask  = ~(uint64_t)0;            // of an integer: the bits $PnR allows
};

struct Dataset {
    std::string                                      version;
    std::vector<std::pair<std::string, std::string>> keywords;    // in file order
    std::vector<Param>                               params;
    bool        big_endian = false;
    int64_t     data = 0, events = 0, held = 0, record = 0;       // held: whole events the file has
    std::string refused;                                          // why the events cannot be read
    std::shared_ptr<arrow::Schema> schema;

    const std::string* find(const std::string& key) const {
        for (const auto& [k, v] : keywords)
            if (k.size() == key.size() && std::equal(k.begin(), k.end(), key.begin(), [](char a, char b) {
                    return std::toupper((unsigned char)a) == std::toupper((unsigned char)b); }))
                return &v;
        return nullptr;
    }
    std::string text(const std::string& key) const {
        const std::string* v = find(key);
        if (!v) return "";
        const size_t a = v->find_first_not_of(" \t\r\n"), b = v->find_last_not_of(" \t\r\n");
        return a == std::string::npos ? "" : v->substr(a, b - a + 1);
    }
    bool number(const std::string& key, int64_t* out) const {
        const std::string t = text(key);
        const auto r = std::from_chars(t.data(), t.data() + t.size(), *out);
        return !t.empty() && r.ec == std::errc() && r.ptr == t.data() + t.size();
    }
};

struct FcsFile {
    std::string                                  path;
    std::shared_ptr<arrow::io::RandomAccessFile> file;
    int64_t                                      size = 0;
    std::vector<Dataset>                         sets;
};

std::string read_at(FcsFile& f, int64_t at, int64_t n, std::string* out) {
    if (at < 0 || n < 0 || at > f.size || n > f.size - at) return "a segment lies outside the file";
    out->resize((size_t)n);
    auto got = f.file->ReadAt(at, n, out->data());
    if (!got.ok()) return got.status().ToString();
    if (*got != n) return "the file ends early";
    return "";
}

// The keyword / value pairs of a TEXT segment. Its first byte is the
// delimiter, which is doubled inside a value. An empty value is against the
// standard and common all the same: "//" is then an empty value. `empty`
// chooses between the readings.
std::vector<std::pair<std::string, std::string>> split_text(const std::string& t, bool empty, bool* even) {
    std::vector<std::string> parts;
    std::vector<std::pair<std::string, std::string>> out;
    *even = true;
    if (t.size() < 2) return out;
    const char d = t[0];
    std::string cur;
    bool open = false;
    for (size_t i = 1; i < t.size(); ++i) {
        if (t[i] != d) { cur += t[i]; open = true; continue; }
        if (!empty && i + 1 < t.size() && t[i + 1] == d) { cur += d; ++i; open = true; continue; }
        parts.push_back(std::move(cur));
        cur.clear();
        open = false;
    }
    // Padding after the last delimiter is no keyword.
    if (open && cur.find_first_not_of(std::string(" \t\r\n\0", 5)) != std::string::npos) parts.push_back(std::move(cur));
    *even = parts.size() % 2 == 0;
    for (size_t i = 0; i + 1 < parts.size(); i += 2) out.emplace_back(std::move(parts[i]), std::move(parts[i + 1]));
    return out;
}

// An offset field of the header: eight characters, blank for none.
int64_t header_offset(const std::string& head, size_t at) {
    std::string t = head.substr(at, 8);
    const size_t a = t.find_first_not_of(' ');
    if (a == std::string::npos) return 0;
    t = t.substr(a, t.find_last_not_of(' ') - a + 1);
    int64_t v = 0;
    const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
    return r.ec == std::errc() && r.ptr == t.data() + t.size() && v >= 0 ? v : -1;
}

// $PAR parameters: names, types and places. "" or why the events are not read.
std::string read_layout(Dataset& s) {
    int64_t par = 0;
    if (!s.number("$PAR", &par) || par < 0) return "no number of parameters ($PAR)";
    if (par > kMaxParams) return "$PAR says " + std::to_string(par) + " parameters";
    std::string mode = s.text("$MODE");
    if (!mode.empty() && mode != "L" && mode != "l")
        return "$MODE " + mode + ": histogram data, which FCS 3.1 dropped, is not read";
    std::string type = s.text("$DATATYPE");
    if (type.size() == 1) type[0] = (char)std::toupper((unsigned char)type[0]);
    if (type == "A") return "$DATATYPE A: values as text, which FCS 3.1 deprecated, are not read";
    if (type != "I" && type != "F" && type != "D") return "$DATATYPE '" + type + "' is none of I, F and D";
    // "1,2,3,4": least significant byte first. "4,3,2,1" and "2,1": last.
    const std::string order = s.text("$BYTEORD");
    std::string up, down;
    int n = (int)std::count(order.begin(), order.end(), ',') + 1;
    for (int k = 1; k <= n; ++k) {
        up += (k > 1 ? "," : "") + std::to_string(k);
        down = std::to_string(k) + (k > 1 ? "," : "") + down;
    }
    if (order == down && n > 1) s.big_endian = true;
    else if (order != up && !order.empty()) return "$BYTEORD " + order + " is not read";

    std::set<std::string> names;
    std::map<std::string, int> stains;
    for (int64_t k = 1; k <= par; ++k) {
        const std::string p = "$P" + std::to_string(k);
        Param q;
        q.name  = valid_utf8(s.text(p + "N"));
        q.stain = valid_utf8(s.text(p + "S"));
        q.range = valid_utf8(s.text(p + "R"));
        if (!q.stain.empty()) ++stains[q.stain];
        q.type = type[0];
        // FCS 3.2: a parameter may have a type of its own.
        if (const std::string own = s.text(p + "DATATYPE"); own == "I" || own == "F" || own == "D") q.type = own[0];
        int64_t bits = 0;
        const bool have_bits = s.number(p + "B", &bits);
        if (q.type == 'I') {
            if (!have_bits || bits < 8 || bits > 64 || bits % 8)
                return p + "B " + s.text(p + "B") + ": integers of 8 to 64 bits in whole bytes are read";
            q.bytes = (int)bits / 8;
            // $PnR is one past the largest value: bits above it are no data.
            uint64_t range = 0;
            const auto r = std::from_chars(q.range.data(), q.range.data() + q.range.size(), range);
            if (r.ec == std::errc() && r.ptr == q.range.data() + q.range.size() && range > 1) {
                q.mask = range - 1;
                for (int b = 1; b < 64; b *= 2) q.mask |= q.mask >> b;
            }
        } else {
            q.bytes = q.type == 'F' ? 4 : 8;
            if (have_bits && bits != q.bytes * 8) return p + "B " + std::to_string(bits) + " does not fit its type " + q.type;
        }
        q.offset = s.record;
        s.record += q.bytes;
        s.params.push_back(std::move(q));
    }
    // A column is named by its marker ($PnS), which is what an analysis asks
    // for, or by its channel ($PnN) when it has none or shares it.
    for (size_t k = 0; k < s.params.size(); ++k) {
        Param& q = s.params[k];
        std::string base = !q.stain.empty() && stains[q.stain] == 1 ? q.stain : q.name;
        if (base.empty()) base = "P" + std::to_string(k + 1);
        q.column = base;
        for (int d = 2; !names.insert(q.column).second; ++d) q.column = base + "_" + std::to_string(d);
    }
    return "";
}

arrow::FieldVector event_fields(const Dataset& s) {
    arrow::FieldVector f;
    for (const Param& q : s.params)
        f.push_back(arrow::field(q.column, q.type == 'F' ? arrow::float32() : q.type == 'D' ? arrow::float64()
                                         : q.bytes == 1 ? arrow::uint8() : q.bytes == 2 ? arrow::uint16()
                                         : q.bytes <= 4 ? arrow::uint32() : arrow::uint64(), /*nullable=*/false));
    return f;
}

// The data set whose header is at `base`; *next is where the following one is, 0 for none.
std::string read_dataset(FcsFile& f, int64_t base, Dataset* out, int64_t* next) {
    Dataset& s = *out;
    std::string head, text;
    if (f.size - base < 58) return "too short for an FCS header";
    if (auto e = read_at(f, base, 58, &head); !e.empty()) return e;
    if (head.compare(0, 3, "FCS") != 0) return "no FCS header";
    s.version = head.substr(3, 3);
    const int64_t t0 = header_offset(head, 10), t1 = header_offset(head, 18);
    int64_t d0 = header_offset(head, 26), d1 = header_offset(head, 34);
    if (t0 < 58 || t1 < t0 || t1 - t0 >= kMaxText) return "its TEXT segment has no valid place";
    if (auto e = read_at(f, base + t0, t1 - t0 + 1, &text); !e.empty()) return "TEXT: " + e;
    // Doubled delimiters as the standard has them; where that leaves a keyword
    // without a value, or loses $PAR, the file has empty values.
    bool even = false;
    s.keywords = split_text(text, false, &even);
    if (const bool has = s.find("$PAR"); !even || !has) {
        bool even2 = false;
        auto first = std::exchange(s.keywords, split_text(text, true, &even2));
        if (!s.find("$PAR") || (has && !even2)) s.keywords = std::move(first);
    }
    if (s.keywords.empty()) return "its TEXT segment holds no keywords";
    // More keywords, in the supplemental TEXT segment.
    if (int64_t a = 0, b = 0; s.number("$BEGINSTEXT", &a) && s.number("$ENDSTEXT", &b) && a >= 58 && b > a &&
                              b - a < kMaxText && a != t0 && base + b < f.size) {
        std::string more;
        if (read_at(f, base + a, b - a + 1, &more).empty()) {
            if (more[0] != text[0]) more = text[0] + more;
            for (auto& kv : split_text(more, false, &even)) s.keywords.push_back(std::move(kv));
        }
    }
    // The header's fields have eight digits: past 99,999,999 the place of the
    // data is in the keywords.
    if (int64_t a = 0, b = 0; (d0 <= 0 || d1 <= 0) && s.number("$BEGINDATA", &a) && s.number("$ENDDATA", &b)) { d0 = a; d1 = b; }
    *next = 0;
    if (int64_t n = 0; s.number("$NEXTDATA", &n) && n >= 58 && n < f.size - base) *next = base + n;

    s.refused = read_layout(s);
    if (!s.refused.empty()) { s.params.clear(); s.record = 0; }
    s.schema = arrow::schema(event_fields(s));
    if (s.record == 0) return "";
    int64_t tot = -1;
    const bool told = s.number("$TOT", &tot) && tot >= 0;
    if (d0 < 58 || d0 > f.size - base) {
        if (told && tot == 0) return "";
        s.refused = "its DATA segment has no valid place";
        s.params.clear();
        s.schema = arrow::schema(arrow::FieldVector{});
        return "";
    }
    s.data = base + d0;
    // FCS 2.0 may leave $TOT out: the segment's length tells.
    s.events = told ? tot : (d1 >= d0 ? (d1 - d0 + 1) / s.record : 0);
    s.held = std::min(s.events, (f.size - s.data) / s.record);
    return "";
}

class EventsSource : public TabularSource {
    std::shared_ptr<FcsFile> f_;
    size_t                   set_;
    arrow::Status            status_;
    const Dataset& ds() const { return f_->sets[set_]; }

    template <typename T, typename Wide>
    static void column(const uint8_t* rows, int64_t n, int64_t step, const Param& p, bool big, T* out) {
        for (int64_t r = 0; r < n; ++r, rows += step) {
            Wide v = 0;
            if (big) for (int b = 0; b < p.bytes; ++b) v = (Wide)((v << 8) | rows[b]);
            else     for (int b = p.bytes; b-- > 0;)   v = (Wide)((v << 8) | rows[b]);
            if constexpr (std::is_floating_point_v<T>) std::memcpy(&out[r], &v, sizeof(T));
            else out[r] = (T)(v & (Wide)p.mask);
        }
    }
public:
    EventsSource(std::shared_ptr<FcsFile> f, size_t set) : f_(std::move(f)), set_(set) {
        const Dataset& s = ds();
        if (!s.refused.empty()) status_ = arrow::Status::NotImplemented("FCS events: ", s.refused);
        else if (s.held < s.events)
            status_ = arrow::Status::IOError("the file ends after ", s.held, " of its ", s.events, " events (truncated?)");
    }
    std::shared_ptr<arrow::Schema> schema() const override { return ds().schema; }
    int64_t total_rows() const override { return ds().held; }
    int     num_chunks() const override { return (int)((ds().held + kChunkRows - 1) / kChunkRows); }
    ChunkMeta chunk_meta(int i) const override {
        return {i * kChunkRows, std::min(kChunkRows, ds().held - i * kChunkRows)};
    }
    bool random_access() const override { return true; }
    arrow::Status read_status() const override { return status_; }
    arrow::Status read_chunk(int i, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) override {
        if (i < 0 || i >= num_chunks()) return arrow::Status::IndexError("chunk ", i, " out of range");
        const auto [first, n] = chunk_meta(i);
        return read_rows(first, n, cols, out);
    }
    arrow::Status read_first(int64_t rows, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) override {
        return read_rows(0, std::min(rows, ds().held), cols, out);
    }
    arrow::Status read_rows(int64_t first, int64_t n, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) {
        const Dataset& s = ds();
        ARROW_ASSIGN_OR_RAISE(auto buf, f_->file->ReadAt(s.data + first * s.record, n * s.record));
        if (buf->size() != n * s.record) return arrow::Status::IOError("the file ends early");
        arrow::FieldVector fields;
        arrow::ArrayVector arrays;
        for (int c : cols) {
            const Param& p = s.params[(size_t)c];
            const auto& field = s.schema->field(c);
            ARROW_ASSIGN_OR_RAISE(auto mem, arrow::AllocateBuffer(n * field->type()->byte_width()));
            const uint8_t* at = buf->data() + p.offset;
            uint8_t* to = mem->mutable_data();
            switch (field->type()->id()) {
                case arrow::Type::FLOAT:  column<float, uint32_t>(at, n, s.record, p, s.big_endian, (float*)to); break;
                case arrow::Type::DOUBLE: column<double, uint64_t>(at, n, s.record, p, s.big_endian, (double*)to); break;
                case arrow::Type::UINT8:  column<uint8_t, uint32_t>(at, n, s.record, p, s.big_endian, to); break;
                case arrow::Type::UINT16: column<uint16_t, uint32_t>(at, n, s.record, p, s.big_endian, (uint16_t*)to); break;
                case arrow::Type::UINT32: column<uint32_t, uint32_t>(at, n, s.record, p, s.big_endian, (uint32_t*)to); break;
                default:                  column<uint64_t, uint64_t>(at, n, s.record, p, s.big_endian, (uint64_t*)to); break;
            }
            arrays.push_back(arrow::MakeArray(arrow::ArrayData::Make(field->type(), n, {nullptr, std::move(mem)}, 0)));
            fields.push_back(field);
        }
        *out = arrow::Table::Make(arrow::schema(fields), arrays, n);
        return arrow::Status::OK();
    }
    const std::string& path() const override { return f_->path; }
    std::string tab_label() const override { return set_ ? "events " + std::to_string(set_ + 1) : "events"; }
    std::string footer() const override {
        std::string t = "Format: FCS " + ds().version + "  |  values as stored (no compensation, gain or log scale)";
        for (const char* k : {"$CYT", "$FIL"})
            if (const std::string v = ds().text(k); !v.empty()) t += "  |  " + valid_utf8(v);
        return t;
    }
    std::vector<std::unique_ptr<TabularSource>> expand_tabs() const override;
};

std::shared_ptr<arrow::Array> strings(const std::vector<std::string>& v) {
    arrow::StringBuilder b;
    for (const auto& s : v) (void)(s.empty() ? b.AppendNull() : b.Append(s));
    std::shared_ptr<arrow::Array> a;
    (void)b.Finish(&a);
    return a;
}

std::unique_ptr<TabularSource> table_tab(const std::string& path, const std::string& label, const std::string& footer,
                                         const std::vector<std::string>& names, const arrow::ArrayVector& cols) {
    struct Named : MemoryTableSource {
        std::string tab;
        Named(std::shared_ptr<arrow::Table> t, std::string p, std::string f, std::string l)
            : MemoryTableSource(std::move(t), std::move(p), std::move(f)), tab(std::move(l)) {}
        std::string tab_label() const override { return tab; }
    };
    arrow::FieldVector f;
    for (size_t k = 0; k < names.size(); ++k) f.push_back(arrow::field(names[k], cols[k]->type()));
    return std::make_unique<Named>(arrow::Table::Make(arrow::schema(f), cols), path, footer, label);
}

std::vector<std::unique_ptr<TabularSource>> EventsSource::expand_tabs() const {
    std::vector<std::unique_ptr<TabularSource>> v;
    if (set_ != 0) return v;
    for (size_t k = 0; k < f_->sets.size(); ++k) {
        const Dataset& s = f_->sets[k];
        const std::string nth = k ? " " + std::to_string(k + 1) : "", fmt = "Format: FCS " + s.version;
        if (k) v.push_back(std::make_unique<EventsSource>(f_, k));
        std::vector<std::string> col, name, stain, type, range, gain, amp, volt;
        arrow::Int64Builder num, bits;
        for (size_t p = 0; p < s.params.size(); ++p) {
            const Param& q = s.params[p];
            const std::string key = "$P" + std::to_string(p + 1);
            (void)num.Append((int64_t)p + 1);
            (void)bits.Append(q.bytes * 8);
            col.push_back(q.column); name.push_back(q.name); stain.push_back(q.stain); range.push_back(q.range);
            type.push_back(q.type == 'I' ? "integer" : q.type == 'F' ? "float" : "double");
            gain.push_back(valid_utf8(s.text(key + "G")));
            amp.push_back(valid_utf8(s.text(key + "E")));
            volt.push_back(valid_utf8(s.text(key + "V")));
        }
        std::shared_ptr<arrow::Array> n, b;
        (void)num.Finish(&n); (void)bits.Finish(&b);
        v.push_back(table_tab(f_->path, "parameters" + nth, fmt + " parameters",
                              {"parameter", "column", "name", "stain", "type", "bits", "range", "gain", "amplification", "voltage"},
                              {n, strings(col), strings(name), strings(stain), strings(type), b, strings(range),
                               strings(gain), strings(amp), strings(volt)}));
        std::vector<std::string> keys, values;
        for (const auto& [a, c] : s.keywords) { keys.push_back(valid_utf8(a)); values.push_back(valid_utf8(c)); }
        v.push_back(table_tab(f_->path, "keywords" + nth, fmt + " keywords", {"keyword", "value"}, {strings(keys), strings(values)}));
    }
    return v;
}

}  // namespace

std::string open_fcs_source(const std::string& path, std::unique_ptr<TabularSource>* out) {
    auto f = std::make_shared<FcsFile>();
    f->path = path;
    auto file = open_input_file(path);
    if (!file.ok()) return "Cannot open '" + path + "': " + file.status().ToString();
    f->file = *file;
    auto size = f->file->GetSize();
    if (!size.ok()) return size.status().ToString();
    f->size = *size;
    for (int64_t at = 0, next = 0; f->sets.size() < kMaxDatasets; at = next) {
        Dataset s;
        if (auto e = read_dataset(*f, at, &s, &next); !e.empty()) {
            if (f->sets.empty()) return "not a readable FCS file: " + e;
            std::fprintf(stderr, "vv: %s: data set %zu is not read: %s\n", path.c_str(), f->sets.size() + 1, e.c_str());
            break;
        }
        f->sets.push_back(std::move(s));
        if (next <= at) break;
    }
    *out = std::make_unique<EventsSource>(f, 0);
    return "";
}
