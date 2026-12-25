// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// --check: do genomic files agree on their reference sequences (names,
// naming style, lengths, assembly)?

#include "internal.hpp"
#include "core/rows.hpp"

#include <arrow/util/parallel.h>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace {

// One file's reference sequences, and where vv found them.
struct ContigSet {
    std::string              path;
    std::string              source;      // "header", "index (.fai)", "data (column 'chrom')"
    std::vector<std::string> names;       // in the file's order
    std::vector<int64_t>     lengths;     // per name; <= 0 when not stated
    std::string              assembly;
};

bool ends_with_ci(const std::string& s, const char* suffix) { return fends_ci(s, suffix); }

// Names (and lengths) from a FASTA's .fai: name<TAB>length<TAB>...
bool read_fai(const std::string& fai, ContigSet* out) {
    std::ifstream in(fai);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        const size_t t = line.find('\t');
        if (t == std::string::npos) continue;
        out->names.push_back(line.substr(0, t));
        out->lengths.push_back(std::strtoll(line.c_str() + t + 1, nullptr, 10));
    }
    return !out->names.empty();
}

// The distinct values of a source's chromosome column, in order of first
// appearance (BED, GFF, a TSV or Parquet with a chrom column, ...).
std::string scan_chrom_column(const std::string& path, const Config& cfg, ContigSet* out) {
    Config c = cfg;
    c.path = path;
    c.region.clear();
    c.windows.clear();
    c.filter_expr.clear();
    c.select_cols.clear();
    std::unique_ptr<TabularSource> src;
    if (auto e = open_source(path, c, &src); !e.empty()) return e;
    const auto schema = src->schema();
    const LocusColumns loc = locus_columns(*schema, format_label_of(*src));
    if (loc.chrom < 0)
        return "no reference sequences: no header lists them and no chromosome column was found";
    std::unordered_set<std::string> seen;
    RowStream in;
    in.open(*src, {loc.chrom});
    while (const auto t = in.next())
        for (const auto& arr : t->column(0)->chunks())
            for (int64_t r = 0; r < arr->length(); ++r) {
                if (arr->IsNull(r)) continue;
                std::string v = cell_to_string(*arr, r);
                if (seen.insert(v).second) {
                    out->names.push_back(v);
                    out->lengths.push_back(0);
                }
            }
    if (auto st = run_read_status(*src); !st.ok()) return shorten_reader_error(st.ToString());
    out->source = "data (column '" + schema->field(loc.chrom)->name() + "')";
    return "";
}

std::string collect_contigs(const std::string& path, const Config& cfg, ContigSet* out) {
    out->path = path;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !is_remote_url(path))
        return "no such file";
    const bool hts = ends_with_ci(path, ".bam") || ends_with_ci(path, ".cram") ||
                     ends_with_ci(path, ".sam") || ends_with_ci(path, ".sam.gz") ||
                     ends_with_ci(path, ".vcf") ||
                     ends_with_ci(path, ".vcf.gz") || ends_with_ci(path, ".vcf.bgz") ||
                     ends_with_ci(path, ".bcf");
    if (hts) {
        GenomicHeader h;
        const int level = hts_get_log_level();
        hts_set_log_level(HTS_LOG_ERROR);     // header lint (Number=A …) is not this check's business
        const std::string e = read_genomic_header(path, cfg.pileup_ref, &h);
        hts_set_log_level((htsLogLevel)level);
        if (!e.empty()) return e;
        if (!h.contig_names.empty()) {
            out->names   = h.contig_names;
            out->lengths = h.contig_lengths;
            out->source  = "header";
        }
    } else if (ends_with_ci(path, ".bw") || ends_with_ci(path, ".bigwig") ||
               ends_with_ci(path, ".bb") || ends_with_ci(path, ".bigbed")) {
        if (!big_chrom_list(path, &out->names, &out->lengths)) return "cannot read its chromosome list";
        out->source = "header";
    } else if (ends_with_ci(path, ".2bit")) {
        Config c = cfg;
        c.path = path;
        std::unique_ptr<TabularSource> src;
        if (auto e = open_source(path, c, &src); !e.empty()) return e;
        const auto sch = src->schema();
        const int ni = sch->GetFieldIndex("name"), li = sch->GetFieldIndex("length");
        if (ni < 0 || li < 0) return "no sequence index";
        for (int ch = 0;; ++ch) {
            src->ensure(ch);
            if (ch >= src->num_chunks()) break;
            std::shared_ptr<arrow::Table> t;
            if (!src->read_chunk(ch, {ni, li}, &t).ok() || !t) continue;
            for (int64_t r = 0; r < t->num_rows(); ++r) {
                double len = 0;
                out->names.push_back(cell_to_string(*t->column(0)->chunk(0), r));
                cell_as_double(*t, 1, r, &len);
                out->lengths.push_back((int64_t)len);
            }
        }
        out->source = "index";
    } else if (read_fai(path + ".fai", out)) {
        out->source = "index (.fai)";
    } else if (tabix_seqnames(path, &out->names)) {
        out->lengths.assign(out->names.size(), 0);
        out->source = "index (tabix)";
    }
    if (out->names.empty()) {
        out->lengths.clear();
        if (auto e = scan_chrom_column(path, cfg, out); !e.empty()) return e;
    }
    out->assembly = detect_assembly(out->names, out->lengths);
    return "";
}

// "chr" when the standard chromosomes are named chr1 / chrX, "plain" for
// 1 / X, "" when the file names none of them (scaffolds only).
std::string naming_style(const ContigSet& s) {
    int chr = 0, plain = 0;
    for (const auto& n : s.names) {
        if (chrom_alias(n).empty()) continue;      // not a standard chromosome
        (n.rfind("chr", 0) == 0 ? chr : plain)++;
    }
    if (chr == 0 && plain == 0) return "";
    return chr >= plain ? "chr" : "plain";
}

std::string json_str(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

std::string list_some(const std::vector<std::string>& v, size_t max = 5) {
    std::string o;
    for (size_t i = 0; i < v.size() && i < max; ++i) o += (i ? ", " : "") + v[i];
    if (v.size() > max) o += ", … (" + std::to_string(v.size()) + " in all)";
    return o;
}

}  // namespace

std::string run_check(const Config& cfg, bool* compatible) {
    *compatible = true;
    const std::vector<std::string>& paths = cfg.paths;
    if (paths.size() < 2) return "--check compares two or more files; give the reference first";
    std::vector<ContigSet> sets(paths.size());
    for (size_t i = 0; i < paths.size(); ++i)
        if (auto e = collect_contigs(paths[i], cfg, &sets[i]); !e.empty())
            return paths[i] + ": " + e;

    const ContigSet& ref = sets[0];
    std::unordered_map<std::string, size_t> ref_at;
    for (size_t i = 0; i < ref.names.size(); ++i) ref_at.emplace(ref.names[i], i);
    const std::string ref_style = naming_style(ref);

    struct Result { std::vector<std::string> problems; };
    std::vector<Result> res(sets.size());
    for (size_t f = 1; f < sets.size(); ++f) {
        const ContigSet& s = sets[f];
        auto& probs = res[f].problems;
        const std::string style = naming_style(s);
        if (!style.empty() && !ref_style.empty() && style != ref_style)
            probs.push_back("naming: " + display_basename(s.path) + " writes " +
                            (style == "chr" ? "chr1" : "1") + ", " + display_basename(ref.path) +
                            " " + (ref_style == "chr" ? "chr1" : "1"));
        std::vector<std::string> missing, lengths;
        for (size_t i = 0; i < s.names.size(); ++i) {
            auto it = ref_at.find(s.names[i]);
            if (it == ref_at.end()) {
                const std::string alias = chrom_alias(s.names[i]);
                if (!alias.empty()) it = ref_at.find(alias);
            }
            if (it == ref_at.end()) { missing.push_back(s.names[i]); continue; }
            const int64_t a = ref.lengths[it->second], b = s.lengths[i];
            if (a > 0 && b > 0 && a != b)
                lengths.push_back(s.names[i] + " " + std::to_string(b) + " vs " + std::to_string(a));
        }
        if (!missing.empty())
            probs.push_back(std::to_string(missing.size()) + " not in " + display_basename(ref.path) +
                            ": " + list_some(missing));
        if (!lengths.empty())
            probs.push_back(std::to_string(lengths.size()) + " of another length: " + list_some(lengths));
        if (!s.assembly.empty() && !ref.assembly.empty() && s.assembly != ref.assembly)
            probs.push_back("assembly: " + s.assembly + ", " + display_basename(ref.path) + " " +
                            ref.assembly);
        if (!probs.empty()) *compatible = false;
    }

    if (cfg.json_array || cfg.json_lines) {
        std::string o = "{\"reference\": " + json_str(display_path(ref.path)) +
                        ", \"compatible\": " + (*compatible ? "true" : "false") + ", \"files\": [";
        for (size_t f = 0; f < sets.size(); ++f) {
            const ContigSet& s = sets[f];
            const std::string style = naming_style(s);
            o += std::string(f ? ", " : "") + "{\"path\": " + json_str(display_path(s.path)) +
                 ", \"source\": " + json_str(s.source) +
                 ", \"contigs\": " + std::to_string(s.names.size()) +
                 ", \"naming\": " + (style.empty() ? "null" : json_str(style)) +
                 ", \"assembly\": " + (s.assembly.empty() ? "null" : json_str(s.assembly)) +
                 ", \"problems\": [";
            for (size_t p = 0; p < res[f].problems.size(); ++p)
                o += (p ? ", " : "") + json_str(res[f].problems[p]);
            o += "]}";
        }
        std::printf("%s]}\n", o.c_str());
        return "";
    }
    int w = 0;
    for (const auto& s : sets) w = std::max(w, display_width(display_basename(s.path)));
    for (size_t f = 0; f < sets.size(); ++f) {
        const ContigSet& s = sets[f];
        const std::string name = display_basename(s.path);
        const std::string style = naming_style(s);
        std::string line = name + std::string((size_t)(w - display_width(name) + 2), ' ') +
                           std::to_string(s.names.size()) + " sequences from the " + s.source;
        if (!style.empty()) line += ", " + std::string(style == "chr" ? "chr1" : "1") + " naming";
        if (!s.assembly.empty()) line += ", " + s.assembly;
        if (f == 0) line += "  (the reference)";
        else line += res[f].problems.empty() ? "  ok" : "  MISMATCH";
        std::printf("%s\n", line.c_str());
        for (const auto& p : res[f].problems) std::printf("    %s\n", p.c_str());
    }
    return "";
}

// ── --diff A B ───────────────────────────────────────────────────────────────
//
// Two tables compared as their values read: the columns only in one, the
// row counts, and the cells of the columns both have, row by row in file
// order (no key, no join). Cells compare as the text the exporters write
// (floats shortest round-trip, so 0.5 in a CSV equals 0.5 in a Parquet
// double), a null apart from any text. A column of another type or in
// another order is noted; the values decide whether the tables are the same.

namespace {

// Rows of one source, read chunk by chunk through --filter, as text cells of
// `cols`.
class RowCursor {
public:
    RowCursor(TabularSource& src, std::vector<int> cols, const FilterExpr* fx) {
        in_.open(src, std::move(cols), fx);
    }
    // The next row's cells; false at the end.
    bool next(std::vector<std::string>* cells) {
        while (!t_ || r_ >= t_->num_rows()) {
            const auto t = in_.next();
            if (!t) return false;
            auto one = t->CombineChunks();
            if (!one.ok()) { note_chunk_error(one.status()); continue; }
            t_ = *one;
            r_ = 0;
        }
        cells->resize(in_.columns().size());
        for (size_t k = 0; k < cells->size(); ++k) {
            std::string& s = (*cells)[k];
            s.clear();
            const auto& col = t_->column((int)k);
            const arrow::Array& a = *col->chunk(0);
            if (a.IsNull(r_)) s = std::string("\0null", 5);
            else append_cell(a, r_, s);
        }
        ++r_;
        return true;
    }

private:
    RowStream                     in_;
    std::shared_ptr<arrow::Table> t_;
    int64_t                       r_ = 0;
};

std::string shown(const std::string& cell) {
    return cell == std::string("\0null", 5) ? std::string("null") : cell;
}

// ── --diff --key: rows matched by the values of key columns ─────────────────
//
// One side is read whole into a table of hashes: per row, 128 bits of its key
// and 64 of its other cells (about 35 bytes a row with the table). The other
// side is read against it. Only the rows that are printed keep their text;
// those of the first side are read once more for it.

struct Hash128 {
    uint64_t a = 0, b = 0;
    bool operator==(const Hash128&) const = default;
};

uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
uint64_t fmix(uint64_t k) {
    k = (k ^ (k >> 33)) * 0xff51afd7ed558ccdULL;
    k = (k ^ (k >> 33)) * 0xc4ceb9fe1a85ec53ULL;
    return k ^ (k >> 33);
}

// MurmurHash3_x64_128 (Austin Appleby, public domain).
Hash128 murmur3(std::string_view s) {
    const uint64_t c1 = 0x87c37b91114253d5ULL, c2 = 0x4cf5ad432745937fULL;
    uint64_t h1 = 0, h2 = 0;
    const size_t blocks = s.size() / 16;
    for (size_t i = 0; i < blocks; ++i) {
        uint64_t k[2];
        std::memcpy(k, s.data() + i * 16, 16);
        h1 ^= rotl(k[0] * c1, 31) * c2;
        h1 = (rotl(h1, 27) + h2) * 5 + 0x52dce729;
        h2 ^= rotl(k[1] * c2, 33) * c1;
        h2 = (rotl(h2, 31) + h1) * 5 + 0x38495ab5;
    }
    uint64_t tail[2] = {0, 0};
    std::memcpy(tail, s.data() + blocks * 16, s.size() - blocks * 16);
    h2 ^= rotl(tail[1] * c2, 33) * c1;
    h1 ^= rotl(tail[0] * c1, 31) * c2;
    h1 ^= s.size();
    h2 ^= s.size();
    h1 += h2;
    h2 += h1;
    h1 = fmix(h1);
    h2 = fmix(h2);
    h1 += h2;
    return {h1, h2 + h1};
}

// Key → the row that has it, by open addressing over the rows' hashes.
class KeyTable {
public:
    static constexpr uint32_t kNone = UINT32_MAX;
    std::vector<Hash128>  key;
    std::vector<uint64_t> cells;

    // The row with key `k`; kNone.
    uint32_t find(const Hash128& k) const {
        if (slots_.empty()) return kNone;
        for (size_t i = (size_t)k.a & mask_;; i = (i + 1) & mask_) {
            const uint32_t r = slots_[i];
            if (r == kNone || key[r] == k) return r;
        }
    }
    void add(const Hash128& k, uint64_t c) {
        if ((key.size() + 1) * 3 > slots_.size() * 2) grow();
        put(k, (uint32_t)key.size());
        key.push_back(k);
        cells.push_back(c);
    }

private:
    std::vector<uint32_t> slots_;
    size_t                mask_ = 0;
    void put(const Hash128& k, uint32_t r) {
        size_t i = (size_t)k.a & mask_;
        while (slots_[i] != kNone) i = (i + 1) & mask_;
        slots_[i] = r;
    }
    void grow() {
        const size_t n = std::max<size_t>(slots_.size() * 2, 1024);
        slots_.assign(n, kNone);
        mask_ = n - 1;
        for (size_t r = 0; r < key.size(); ++r) put(key[r], (uint32_t)r);
    }
};

// The rows of one side as hashes, a chunk at a time, hashed on Arrow's
// threads; the cells of a row as text on request.
class HashedRows {
public:
    HashedRows(TabularSource& src, const std::vector<int>& key, const std::vector<int>& rest, const FilterExpr* fx)
        : n_key_(key.size()) {
        std::vector<int> cols = key;
        cols.insert(cols.end(), rest.begin(), rest.end());
        in_.open(src, std::move(cols), fx);
    }
    // The next chunk; false at the end. Its first row is row first().
    bool next() {
        first_ += rows();
        t_.reset();
        while (!t_) {
            const auto t = in_.next();
            if (!t) return false;
            auto one = t->CombineChunks();
            if (!one.ok()) { note_chunk_error(one.status()); continue; }
            t_ = *one;
        }
        const int64_t n = t_->num_rows();
        keys.resize((size_t)n);
        cells.resize((size_t)n);
        constexpr int64_t kRun = 4096;
        bool threads = true;
        for (int k = 0; k < t_->num_columns(); ++k) {
            const arrow::Array& a = *t_->column(k)->chunk(0);
            threads = threads && format_thread_safe(*a.type());
            prepare_parallel_format(a);
        }
        const auto st = arrow::internal::OptionalParallelFor(threads, (int)((n + kRun - 1) / kRun), [&](int part) {
            ExactFloats exact;                       // per thread
            std::string s;
            for (int64_t r = part * kRun; r < std::min(n, (part + 1) * kRun); ++r) {
                s.clear();
                for (size_t k = 0; k < n_key_; ++k) append(k, r, &s);
                keys[(size_t)r] = murmur3(s);
                s.clear();
                for (size_t k = n_key_; k < (size_t)t_->num_columns(); ++k) append(k, r, &s);
                cells[(size_t)r] = murmur3(s).a;
            }
            return arrow::Status::OK();
        });
        if (!st.ok()) note_chunk_error(st);
        return true;
    }
    int64_t first() const { return first_; }
    int64_t rows() const { return t_ ? t_->num_rows() : 0; }
    // Row r of the chunk: its key's cells, then the others.
    std::vector<std::string> text(int64_t r) const {
        std::vector<std::string> out;
        for (int k = 0; k < t_->num_columns(); ++k) {
            const arrow::Array& a = *t_->column(k)->chunk(0);
            out.emplace_back();
            if (a.IsNull(r)) out.back() = std::string("\0null", 5);
            else append_cell(a, r, out.back());
        }
        return out;
    }
    std::vector<Hash128>  keys;
    std::vector<uint64_t> cells;

private:
    // The cell's text after its length, so that ("ab", "c") is not ("a", "bc");
    // a null has a length no text has.
    void append(size_t k, int64_t r, std::string* s) const {
        const arrow::Array& a = *t_->column((int)k)->chunk(0);
        const size_t at = s->size();
        uint32_t len = UINT32_MAX;
        s->append(sizeof len, '\0');
        if (!a.IsNull(r)) {
            append_cell(a, r, *s);
            len = (uint32_t)(s->size() - at - sizeof len);
        }
        std::memcpy(s->data() + at, &len, sizeof len);
    }
    RowStream                     in_;
    std::shared_ptr<arrow::Table> t_;
    int64_t                       first_ = 0;
    size_t                        n_key_;
};

struct KeyedDiff {
    struct Changed { std::vector<std::string> key, a, b; };     // the other cells of each side
    int64_t rows[2] = {0, 0}, only[2] = {0, 0}, changed = 0;
    bool    reordered = false;
    std::vector<std::vector<std::string>> only_keys[2];         // the first ones' keys
    std::vector<Changed>                  first;                // the first changed rows
};

// "Chr=chr1, Start=100"
std::string key_text(const std::vector<std::string>& names, const std::vector<std::string>& cells) {
    std::string o;
    for (size_t k = 0; k < names.size(); ++k) o += (k ? ", " : "") + names[k] + "=" + shown(cells[k]);
    return o;
}

// Compare by key. Sides: 0 is A, 1 is B; `h` is the one hashed, which
// open_again() opens a second time.
std::string diff_by_key(const std::vector<std::string>& paths, const std::vector<std::string>& key_names,
                        std::unique_ptr<TabularSource> (&src)[2], const std::vector<int> (&key)[2],
                        const std::vector<int> (&rest)[2], const FilterExpr* const (&fx)[2], int h, int64_t show,
                        const std::function<std::string(int, std::unique_ptr<TabularSource>*)>& open_again,
                        KeyedDiff* d) {
    const int s = 1 - h;
    const auto broken = [&](int i, const TabularSource& x) {
        const auto st = run_read_status(x);
        return st.ok() ? std::string() : paths[(size_t)i] + ": " + shorten_reader_error(st.ToString());
    };
    const auto repeated = [&](int i, const std::vector<std::string>& cells, const std::string& rows) {
        return paths[(size_t)i] + ": --key: " + key_text(key_names, cells) + " is on more than one row (" + rows +
               "); name another column that tells them apart";
    };
    KeyTable t;
    {
        HashedRows in(*src[h], key[h], rest[h], fx[h]);
        while (in.next()) {
            if (in.first() + in.rows() >= (int64_t)KeyTable::kNone)
                return paths[(size_t)h] + ": --diff --key: more than 4,294,967,294 rows";
            for (int64_t r = 0; r < in.rows(); ++r) {
                const uint32_t at = t.find(in.keys[(size_t)r]);
                if (at != KeyTable::kNone)
                    return repeated(h, in.text(r), "rows " + std::to_string(at + 1) + " and " +
                                                       std::to_string(in.first() + r + 1));
                t.add(in.keys[(size_t)r], in.cells[(size_t)r]);
            }
        }
        if (auto e = broken(h, *src[h]); !e.empty()) return e;
        d->rows[h] = in.first();
    }
    src[h].reset();
    std::vector<bool> met(t.key.size(), false);
    std::unordered_map<uint32_t, size_t> changed_at;      // hashed row → its place in d->first
    KeyTable others;                                      // the keys only side s has
    {
        HashedRows in(*src[s], key[s], rest[s], fx[s]);
        uint32_t last = 0;
        while (in.next())
            for (int64_t r = 0; r < in.rows(); ++r) {
                const Hash128& k = in.keys[(size_t)r];
                const uint32_t at = t.find(k);
                if (at == KeyTable::kNone) {
                    if (others.find(k) != KeyTable::kNone)
                        return repeated(s, in.text(r), "row " + std::to_string(in.first() + r + 1) + " and before");
                    others.add(k, 0);
                    if (d->only[s]++ < show) {
                        d->only_keys[s].push_back(in.text(r));
                        d->only_keys[s].back().resize(key_names.size());
                    }
                    continue;
                }
                if (met[at])
                    return repeated(s, in.text(r), "row " + std::to_string(in.first() + r + 1) + " and before");
                met[at] = true;
                if (at < last) d->reordered = true;
                last = at;
                if (t.cells[at] == in.cells[(size_t)r]) continue;
                if (d->changed++ >= show) continue;
                std::vector<std::string> cells = in.text(r);
                KeyedDiff::Changed c;
                c.key.assign(cells.begin(), cells.begin() + (long)key_names.size());
                (s == 0 ? c.a : c.b).assign(cells.begin() + (long)key_names.size(), cells.end());
                changed_at.emplace(at, d->first.size());
                d->first.push_back(std::move(c));
            }
        if (auto e = broken(s, *src[s]); !e.empty()) return e;
        d->rows[s] = in.first();
    }
    // The hashed side's rows to print, in file order.
    std::vector<uint32_t> want;
    for (uint32_t r = 0; r < (uint32_t)met.size(); ++r)
        if (!met[r] && d->only[h]++ < show) want.push_back(r);
    for (const auto& [r, at] : changed_at) want.push_back(r);
    if (want.empty()) return "";
    std::sort(want.begin(), want.end());
    if (auto e = open_again(h, &src[h]); !e.empty()) return e;
    HashedRows in(*src[h], key[h], rest[h], fx[h]);
    size_t w = 0;
    while (w < want.size() && in.next())
        for (; w < want.size() && want[w] < in.first() + in.rows(); ++w) {
            const int64_t r = want[w] - in.first();
            if (!(in.keys[(size_t)r] == t.key[want[w]]))
                return paths[(size_t)h] + ": the file changed while it was compared";
            std::vector<std::string> cells = in.text(r);
            const auto c = changed_at.find(want[w]);
            if (c == changed_at.end()) {
                cells.resize(key_names.size());
                d->only_keys[h].push_back(std::move(cells));
            } else {
                auto& to = d->first[c->second];
                (h == 0 ? to.a : to.b).assign(cells.begin() + (long)key_names.size(), cells.end());
            }
        }
    if (auto e = broken(h, *src[h]); !e.empty()) return e;
    return w == want.size() ? "" : paths[(size_t)h] + ": the file changed while it was compared";
}

}  // namespace

static void print_keyed_diff(const Config& cfg, const KeyedDiff& d, bool same, const std::vector<std::string>& key,
                             const std::vector<std::string>& compared, const std::vector<std::string>& only_a,
                             const std::vector<std::string>& only_b, const std::vector<std::string>& types,
                             bool columns_reordered, int64_t show) {
    const std::string name[2] = {display_basename(cfg.paths[0]), display_basename(cfg.paths[1])};
    if (cfg.json_array || cfg.json_lines) {
        auto arr = [&](const std::vector<std::string>& v) {
            std::string o = "[";
            for (size_t i = 0; i < v.size(); ++i) o += (i ? ", " : "") + json_str(v[i]);
            return o + "]";
        };
        auto keys = [&](const std::vector<std::string>& cells) {
            std::string o = "{";
            for (size_t k = 0; k < key.size(); ++k)
                o += (k ? ", " : "") + json_str(key[k]) + ": " + json_str(shown(cells[k]));
            return o + "}";
        };
        std::string o = "{\"same\": " + std::string(same ? "true" : "false") +
                        ", \"a\": " + json_str(display_path(cfg.paths[0])) +
                        ", \"b\": " + json_str(display_path(cfg.paths[1])) + ", \"key\": " + arr(key) +
                        ", \"only_in_a\": " + arr(only_a) + ", \"only_in_b\": " + arr(only_b) +
                        ", \"type_changes\": " + arr(types) +
                        ", \"reordered\": " + (columns_reordered ? "true" : "false") +
                        ", \"rows_reordered\": " + (d.reordered ? "true" : "false") +
                        ", \"rows_a\": " + std::to_string(d.rows[0]) + ", \"rows_b\": " + std::to_string(d.rows[1]) +
                        ", \"rows_only_in_a\": " + std::to_string(d.only[0]) +
                        ", \"rows_only_in_b\": " + std::to_string(d.only[1]) +
                        ", \"rows_differing\": " + std::to_string(d.changed);
        for (int i = 0; i < 2; ++i) {
            o += std::string(", \"first_only_in_") + (i ? "b" : "a") + "\": [";
            for (size_t r = 0; r < d.only_keys[i].size(); ++r) o += (r ? ", " : "") + keys(d.only_keys[i][r]);
            o += "]";
        }
        o += ", \"first_differences\": [";
        int64_t n = 0;
        for (const auto& c : d.first)
            for (size_t k = 0; k < compared.size() && n < show; ++k)
                if (c.a[k] != c.b[k])
                    o += (n++ ? ", " : "") + std::string("{\"key\": ") + keys(c.key) + ", \"column\": " +
                         json_str(compared[k]) + ", \"a\": " + json_str(shown(c.a[k])) + ", \"b\": " +
                         json_str(shown(c.b[k])) + "}";
        std::printf("%s]}\n", o.c_str());
        return;
    }
    if (same) std::printf("same: %lld rows, %zu columns\n", (long long)d.rows[0], key.size() + compared.size());
    if (!only_a.empty()) std::printf("columns only in %s: %s\n", name[0].c_str(), list_some(only_a, 20).c_str());
    if (!only_b.empty()) std::printf("columns only in %s: %s\n", name[1].c_str(), list_some(only_b, 20).c_str());
    for (const auto& t : types) std::printf("note: type of %s\n", t.c_str());
    if (columns_reordered) std::printf("note: the columns are in another order\n");
    if (d.reordered) std::printf("note: the rows are in another order\n");
    if (same) return;
    const auto row = [](const std::vector<std::string>& cells) {
        std::string o;
        for (size_t k = 0; k < cells.size(); ++k) o += (k ? "\t" : "") + shown(cells[k]);
        return o;
    };
    const auto more = [](int64_t n, const char* what) {
        if (n > 0) std::printf("\xe2\x80\xa6 %lld more%s (-n N shows more)\n", (long long)n, what);
    };
    for (int i = 0; i < 2; ++i) {
        if (d.only[i] == 0) continue;
        std::printf("rows only in %s: %lld of %lld\n%s\n", name[i].c_str(), (long long)d.only[i],
                    (long long)d.rows[i], row(key).c_str());
        for (const auto& k : d.only_keys[i]) std::printf("%s\n", row(k).c_str());
        more(d.only[i] - (int64_t)d.only_keys[i].size(), "");
    }
    if (d.changed == 0) return;
    std::printf("rows that differ: %lld of the %lld with a key in both\n%s\tcolumn\t%s\t%s\n", (long long)d.changed,
                (long long)(d.rows[0] - d.only[0]), row(key).c_str(), name[0].c_str(), name[1].c_str());
    int64_t cells = 0, listed = 0;           // of the rows in d.first
    for (const auto& c : d.first)
        for (size_t k = 0; k < compared.size(); ++k) {
            if (c.a[k] == c.b[k] || ++cells > show) continue;
            ++listed;
            std::printf("%s\t%s\t%s\t%s\n", row(c.key).c_str(), compared[k].c_str(), shown(c.a[k]).c_str(),
                        shown(c.b[k]).c_str());
        }
    if (d.changed > (int64_t)d.first.size())
        more(d.changed - (int64_t)d.first.size(), " rows");
    else
        more(cells - listed, " cells");
}

std::string run_diff(const Config& cfg, bool* same) {
    *same = true;
    if (cfg.paths.size() != 2) return "--diff compares two files";
    ExactFloats exact;   // cells as the exporters write them, floats lossless
    std::unique_ptr<TabularSource> src[2];
    const auto open_side = [&](int i, std::unique_ptr<TabularSource>* out) -> std::string {
        Config c = cfg;
        c.path = cfg.paths[(size_t)i];
        if (auto e = open_source(c.path, c, out); !e.empty())
            return cfg.paths[(size_t)i] + ": " + e;
        if (!cfg.tab.empty())
            if (auto e = select_tab(*out, cfg.tab); !e.empty()) return cfg.paths[(size_t)i] + ": " + e;
        // A capped matrix preview is compared in full, or not at all.
        if ((*out)->preview_limit().capped())
            if (auto full = (*out)->full_matrix()) *out = std::move(full);
        if (auto e = preview_refusal(**out, "--diff"); !e.empty()) return cfg.paths[(size_t)i] + ": " + e;
        return "";
    };
    for (int i = 0; i < 2; ++i)
        if (auto e = open_side(i, &src[i]); !e.empty()) return e;
    // The columns: --select applied to each side by name.
    std::vector<int> cols[2];
    std::shared_ptr<arrow::Schema> sch[2];
    FilterExpr fx[2];
    for (int i = 0; i < 2; ++i) {
        sch[i] = src[i]->schema();
        std::vector<std::string> unknown;
        cols[i] = select_field_indices(*src[i], cfg, &unknown, true);
        if (!unknown.empty())
            return cfg.paths[(size_t)i] + ": " + unknown_columns_error(*src[i], unknown);
        if (!cfg.filter_expr.empty()) {
            std::string ferr;
            if (!parse_filter_expr(cfg.filter_expr, *sch[i], &fx[i], &ferr))
                return cfg.paths[(size_t)i] + ": --filter: " + ferr;
        }
    }
    const std::string an = display_basename(cfg.paths[0]), bn = display_basename(cfg.paths[1]);
    auto name = [&](int i, int c) { return sch[i]->field(c)->name(); };
    std::vector<std::string> only_a, only_b, types, a_order, b_order;
    std::vector<int> common_a, common_b;
    for (int c : cols[0]) {
        // Of several columns with one name, the first goes with the first.
        int match = -1;
        for (int d : cols[1])
            if (name(1, d) == name(0, c) && std::find(common_b.begin(), common_b.end(), d) == common_b.end()) {
                match = d;
                break;
            }
        if (match < 0) { only_a.push_back(name(0, c)); continue; }
        common_a.push_back(c);
        common_b.push_back(match);
        a_order.push_back(name(0, c));
        const std::string ta = type_label(*sch[0]->field(c)->type());
        const std::string tb = type_label(*sch[1]->field(match)->type());
        if (ta != tb) types.push_back(name(0, c) + ": " + ta + " in " + an + ", " + tb + " in " + bn);
    }
    for (int d : cols[1]) {
        if (std::find(common_b.begin(), common_b.end(), d) == common_b.end()) only_b.push_back(name(1, d));
        else b_order.push_back(name(1, d));
    }
    const bool reordered = a_order != b_order;
    const int64_t show = cfg.head_rows_set && cfg.head_rows > 0 ? (int64_t)cfg.head_rows : 10;
    if (!cfg.diff_key.empty()) {
        // The key columns, whether --select names them or not; the others
        // both sides have are compared.
        std::vector<std::string> names;
        std::vector<int> key[2], rest[2];
        const std::string* spec = &cfg.diff_key;
        const bool whole = sch[0]->GetFieldIndex(*spec) >= 0 && sch[1]->GetFieldIndex(*spec) >= 0;
        names = whole ? std::vector<std::string>{*spec} : expand_terms(*spec);
        if (names.empty()) return "--key names no column";
        for (const auto& n : names)
            for (int i = 0; i < 2; ++i) {
                const int c = sch[i]->GetFieldIndex(n);
                if (c < 0) {
                    if (sch[i]->GetAllFieldIndices(n).size() > 1)
                        return cfg.paths[(size_t)i] + ": --key: more than one column is named '" + n + "'";
                    return cfg.paths[(size_t)i] + ": --key: " + unknown_columns_error(*src[i], {n});
                }
                key[i].push_back(c);
            }
        std::vector<std::string> compared;
        for (size_t k = 0; k < common_a.size(); ++k) {
            if (std::find(key[0].begin(), key[0].end(), common_a[k]) != key[0].end()) continue;
            rest[0].push_back(common_a[k]);
            rest[1].push_back(common_b[k]);
            compared.push_back(name(0, common_a[k]));
        }
        // The side hashed is read twice, which standard input cannot be.
        const auto once = [&](int i) { return cfg.paths[(size_t)i] == "-" || path_is_pipe(cfg.paths[(size_t)i]); };
        if (once(0) && once(1)) return "--diff --key reads one of the files twice, and both are pipes; save one to a file";
        const FilterExpr* const f[2] = {cfg.filter_expr.empty() ? nullptr : &fx[0],
                                        cfg.filter_expr.empty() ? nullptr : &fx[1]};
        KeyedDiff d;
        if (auto e = diff_by_key(cfg.paths, names, src, key, rest, f, once(0) ? 1 : 0, show, open_side, &d); !e.empty())
            return e;
        *same = only_a.empty() && only_b.empty() && d.only[0] == 0 && d.only[1] == 0 && d.changed == 0;
        print_keyed_diff(cfg, d, *same, names, compared, only_a, only_b, types, reordered, show);
        return "";
    }

    // The rows.
    RowCursor ra(*src[0], common_a, cfg.filter_expr.empty() ? nullptr : &fx[0]);
    RowCursor rb(*src[1], common_b, cfg.filter_expr.empty() ? nullptr : &fx[1]);
    struct Cell { int64_t row; std::string col, a, b; };
    std::vector<Cell> cells;
    int64_t rows_a = 0, rows_b = 0, differing = 0, cells_differing = 0;
    std::vector<std::string> va, vb;
    for (;;) {
        const bool ha = ra.next(&va), hb = rb.next(&vb);
        if (ha) ++rows_a;
        if (hb) ++rows_b;
        if (!ha || !hb) {
            // Count the rest of the longer side.
            while (ha && ra.next(&va)) ++rows_a;
            while (hb && rb.next(&vb)) ++rows_b;
            break;
        }
        bool row_differs = false;
        for (size_t k = 0; k < va.size(); ++k) {
            if (va[k] == vb[k]) continue;
            row_differs = true;
            ++cells_differing;
            if ((int64_t)cells.size() < show) cells.push_back({rows_a, a_order[k], shown(va[k]), shown(vb[k])});
        }
        if (row_differs) ++differing;
    }
    for (int i = 0; i < 2; ++i)
        if (auto st = run_read_status(*src[i]); !st.ok())
            return cfg.paths[(size_t)i] + ": " + shorten_reader_error(st.ToString());
    // The values decide; a type or an order a format imposes (a CSV has no
    // float32) is noted, not a difference.
    *same = only_a.empty() && only_b.empty() && rows_a == rows_b && differing == 0;

    if (cfg.json_array || cfg.json_lines) {
        auto arr = [&](const std::vector<std::string>& v) {
            std::string o = "[";
            for (size_t i = 0; i < v.size(); ++i) o += (i ? ", " : "") + json_str(v[i]);
            return o + "]";
        };
        std::string o = "{\"same\": " + std::string(*same ? "true" : "false") +
                        ", \"a\": " + json_str(display_path(cfg.paths[0])) +
                        ", \"b\": " + json_str(display_path(cfg.paths[1])) +
                        ", \"only_in_a\": " + arr(only_a) + ", \"only_in_b\": " + arr(only_b) +
                        ", \"type_changes\": " + arr(types) +
                        ", \"reordered\": " + (reordered ? "true" : "false") +
                        ", \"rows_a\": " + std::to_string(rows_a) +
                        ", \"rows_b\": " + std::to_string(rows_b) +
                        ", \"rows_differing\": " + std::to_string(differing) +
                        ", \"cells_differing\": " + std::to_string(cells_differing) +
                        ", \"first_differences\": [";
        for (size_t i = 0; i < cells.size(); ++i)
            o += std::string(i ? ", " : "") + "{\"row\": " + std::to_string(cells[i].row) +
                 ", \"column\": " + json_str(cells[i].col) + ", \"a\": " + json_str(cells[i].a) +
                 ", \"b\": " + json_str(cells[i].b) + "}";
        std::printf("%s]}\n", o.c_str());
        return "";
    }
    if (*same) std::printf("same: %lld rows, %zu columns\n", (long long)rows_a, common_a.size());
    if (!only_a.empty()) std::printf("columns only in %s: %s\n", an.c_str(), list_some(only_a, 20).c_str());
    if (!only_b.empty()) std::printf("columns only in %s: %s\n", bn.c_str(), list_some(only_b, 20).c_str());
    for (const auto& t : types) std::printf("note: type of %s\n", t.c_str());
    if (reordered) std::printf("note: the columns are in another order\n");
    if (*same) return "";
    if (rows_a != rows_b)
        std::printf("rows: %lld in %s, %lld in %s\n", (long long)rows_a, an.c_str(),
                    (long long)rows_b, bn.c_str());
    if (differing > 0) {
        std::printf("rows that differ: %lld of %lld compared (%lld cells)\n", (long long)differing,
                    (long long)std::min(rows_a, rows_b), (long long)cells_differing);
        std::printf("row\tcolumn\t%s\t%s\n", an.c_str(), bn.c_str());
        for (const auto& c : cells)
            std::printf("%lld\t%s\t%s\t%s\n", (long long)c.row, c.col.c_str(), c.a.c_str(), c.b.c_str());
        if (cells_differing > (int64_t)cells.size())
            std::printf("… %lld more (-n N shows more)\n", (long long)(cells_differing - (int64_t)cells.size()));
    }
    return "";
}
