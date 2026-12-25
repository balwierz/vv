// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Region strings, chromosome aliasing and htslib region conventions.

#include "internal.hpp"

// ── UCSC <-> Ensembl chromosome-name aliasing for region queries ─────────────
// A `-r chr1:…` query against a file that names the contig `1` (or vice versa)
// otherwise silently returns zero rows. The alias applies ONLY to human/mouse
// standard chromosomes — autosomes 1..22 (covers human 1-22 and mouse 1-19), X,
// Y, and the mitochondrion — so scaffolds / patches / alt-contigs are never
// remapped. The mitochondrion is `chrM` <-> `MT` (never `M`).
std::string chrom_alias(const std::string& n) {
    auto std_core = [](const std::string& c) -> bool {   // 1..22, X, Y
        if (c == "X" || c == "Y") return true;
        if (c.empty() || c.size() > 2) return false;
        for (char ch : c) if (ch < '0' || ch > '9') return false;
        int v = std::atoi(c.c_str());
        return v >= 1 && v <= 22;
    };
    if (n.size() > 3 && n.compare(0, 3, "chr") == 0) {    // UCSC -> Ensembl
        std::string core = n.substr(3);
        if (core == "M" || core == "MT") return "MT";      // chrM -> MT
        if (std_core(core)) return core;                   // chr1 -> 1, chrX -> X
        return "";
    }
    if (n == "MT" || n == "M") return "chrM";              // MT -> chrM
    if (std_core(n)) return "chr" + n;                     // 1 -> chr1, X -> chrX
    return "";
}


// Streams the lines emitted by a tabix iterator (one or more comma-separated
// regions over a tabix-indexed bgzipped file) as if they were the data portion
// of the original file. Used to feed Arrow's CSV/TSV reader with only the
// records that overlap a requested region.


// All four preamble strippers read through the buffered LineReader (8 KiB
// reads) rather than one byte at a time — a VCF with a 50–100 KiB ## header
// otherwise meant 100 K single-byte Read()s, each allocating an Arrow Buffer.
// When the first data line is reached it (plus any bytes the LineReader read
// ahead, via leftover()) is handed back through *put_back, which the caller
// replays with a PrependInputStream — so there is no need to Seek the
// underlying stream back, and the gz / stdin (non-seekable) and regular-file
// paths are now identical.

// Reads and strips "track"/"browser" preamble lines from the current position.
std::vector<std::string> strip_bed_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input, std::string* put_back)
{
    std::vector<std::string> headers;
    LineReader lr(input);
    for (;;) {
        std::string line;
        bool ok = lr.read_line(&line);
        if (!ok && line.empty()) break;
        auto has_prefix = [&](const char* p, size_t n) {
            return line.size() >= n && line.compare(0, n, p, n) == 0 &&
                   (line.size() == n || line[n] == ' ' || line[n] == '\t');
        };
        if (has_prefix("track", 5) || has_prefix("browser", 7) || (!line.empty() && line[0] == '#')) {
            headers.push_back(line);
            if (!ok) break;
        } else {
            if (put_back) *put_back = line + "\n" + lr.leftover();
            break;
        }
    }
    return headers;
}

// Strips lines whose first character equals prefix_char (e.g. '#' for GFF3,
// '@' for SAM); the first data line (+ look-ahead) goes to *put_back.
std::vector<std::string> strip_prefix_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    char prefix_char, std::string* put_back)
{
    std::vector<std::string> preamble;
    LineReader lr(input);
    for (;;) {
        std::string line;
        bool ok = lr.read_line(&line);
        if (!ok && line.empty()) break;
        if (!line.empty() && line[0] == prefix_char) {
            preamble.push_back(line);
            if (!ok) break;
        } else {
            if (put_back) *put_back = line + "\n" + lr.leftover();
            break;
        }
    }
    return preamble;
}

// PSL: the header psl tools write ("psLayout version 3", two lines of column
// titles, a line of dashes) and any "#", track or browser lines.
std::vector<std::string> strip_psl_preamble(const std::shared_ptr<arrow::io::InputStream>& input,
                                            std::string* put_back) {
    std::vector<std::string> preamble;
    LineReader lr(input);
    bool titles = false;
    for (std::string line;;) {
        const bool ok = lr.read_line(&line);
        if (!ok && line.empty()) break;
        if (line.rfind("psLayout", 0) == 0) titles = true;
        const bool data = !titles && !line.empty() && line[0] != '#' && line.rfind("track", 0) != 0 &&
                          line.rfind("browser", 0) != 0;
        if (data) { *put_back = line + "\n" + lr.leftover(); break; }
        if (line.rfind("-----", 0) == 0) titles = false;
        preamble.push_back(line);
        if (!ok) break;
    }
    return preamble;
}

// GCT (GenePattern): "#1.2" / "#1.3", a dimensions line (rows, columns[,
// row-metadata columns, column-metadata rows]), the header, then — in 1.3 —
// one row per column-metadata field before the data. The version, dimensions
// and metadata rows are returned as preamble; the header fills *col_names.
std::vector<std::string> strip_gct_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    std::string* put_back, std::vector<std::string>* col_names)
{
    std::vector<std::string> preamble;
    LineReader lr(input);
    std::string line;
    if (!lr.read_line(&line) && line.empty()) return preamble;
    preamble.push_back(line);                        // #1.2 / #1.3
    if (!lr.read_line(&line) && line.empty()) return preamble;
    preamble.push_back(line);                        // dimensions
    std::istringstream dims(line);
    long long nrow = 0, ncol = 0, nrowmeta = 0, ncolmeta = 0;
    dims >> nrow >> ncol >> nrowmeta >> ncolmeta;
    bool more = lr.read_line(&line);
    if (!more && line.empty()) return preamble;
    col_names->clear();                              // header
    for (size_t a = 0;;) {
        size_t b = line.find('\t', a);
        col_names->push_back(line.substr(a, b == std::string::npos ? b : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    for (long long k = 0; k < ncolmeta && more; ++k) {
        more = lr.read_line(&line);
        if (!line.empty()) preamble.push_back(line); // column-metadata row
    }
    *put_back = lr.leftover();
    return preamble;
}

// 4DN .pairs: "## pairs format v1.0", then "#" header lines, one of which is
// "#columns: readID chrom1 pos1 chrom2 pos2 strand1 strand2 …" naming the
// data columns (the first seven are mandatory; without the line, those seven
// names are used). The header lines are returned as preamble.
std::vector<std::string> strip_pairs_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    std::string* put_back, std::vector<std::string>* col_names)
{
    std::vector<std::string> preamble;
    LineReader lr(input);
    for (;;) {
        std::string line;
        bool ok = lr.read_line(&line);
        if (!ok && line.empty()) break;
        if (!line.empty() && line[0] == '#') {
            preamble.push_back(line);
            if (line.rfind("#columns:", 0) == 0) {
                col_names->clear();
                std::istringstream names(line.substr(9));
                for (std::string w; names >> w;) col_names->push_back(w);
            }
            if (!ok) break;
        } else {
            *put_back = line + "\n" + lr.leftover();
            break;
        }
    }
    if (col_names->empty())
        *col_names = {"readID", "chrom1", "pos1", "chrom2", "pos2", "strand1", "strand2"};
    return preamble;
}

// VCF: strips ## meta-information lines; reads the #CHROM header line for column names.
// The #CHROM line is consumed; stream is left at the first data line.
// *col_names_out is populated from #CHROM; returned vector contains ## lines only.
std::vector<std::string> strip_vcf_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    std::vector<std::string>* col_names_out, std::string* put_back)
{
    std::vector<std::string> preamble;
    LineReader lr(input);
    for (;;) {
        std::string line;
        bool ok = lr.read_line(&line);
        if (!ok && line.empty()) break;
        if (line.size() >= 2 && line[0] == '#' && line[1] == '#') {
            preamble.push_back(line);
            if (!ok) break;
        } else if (!line.empty() && line[0] == '#') {
            // #CHROM line: strip leading '#', split on tab → column names. The
            // data follows it; hand the LineReader's look-ahead back so the CSV
            // reader resumes exactly at the first record.
            std::istringstream ss(line.substr(1));
            std::string tok;
            while (std::getline(ss, tok, '\t'))
                col_names_out->push_back(tok);
            if (put_back) *put_back = lr.leftover();
            break;
        } else {
            // data before #CHROM (malformed): replay it rather than drop it.
            if (put_back) *put_back = line + "\n" + lr.leftover();
            break;
        }
    }
    return preamble;
}

// CSV/TSV: strips any leading '#'-prefixed lines as preamble. If the last such
// line has a single '#' (not '##') and its field count matches the first data
// line, treat it as the header row (returned via *col_names_out, stripped of
// the leading '#'); otherwise leave it in the preamble.
std::vector<std::string> strip_tsv_csv_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    char delim, std::string* put_back,
    std::vector<std::string>* col_names_out)
{
    std::vector<std::string> preamble;
    std::string first_data_line;
    LineReader lr(input);
    for (;;) {
        std::string line;
        bool ok = lr.read_line(&line);
        if (!ok && line.empty()) break;
        if (!line.empty() && line[0] == '#') {
            preamble.push_back(line);
            if (!ok) break;
        } else {
            first_data_line = line;
            if (put_back) *put_back = line + "\n" + lr.leftover();
            break;
        }
    }
    if (!preamble.empty() && !first_data_line.empty()) {
        const std::string& last = preamble.back();
        if (last.size() >= 2 && last[0] == '#' && last[1] != '#') {
            auto count_fields = [&](const std::string& s) {
                int n = 1;
                for (char c : s) if (c == delim) ++n;
                return n;
            };
            if (count_fields(last.substr(1)) == count_fields(first_data_line)) {
                std::istringstream ss(last.substr(1));
                std::string tok;
                while (std::getline(ss, tok, delim))
                    col_names_out->push_back(tok);
                preamble.pop_back();
            }
        }
    }
    return preamble;
}


// ── -r lists ─────────────────────────────────────────────────────────────────
//
//   list    = window *("," [space] window)
//   window  = name [":" [start] ["-" [end]]]
//   name    = a contig name, or "{" name "}" for any name whatever it holds
//
// Positions may be grouped by thousands (1,000-2,000): a piece of exactly
// three digits after a number of one to three digits continues that number.
// A name may hold colons: the positions are what follows the last one. A last
// part that is no position belongs to the name when the name has a `*` or
// another colon (HLA-A*24:09N), and is an error otherwise (chr1:5x).

namespace {

// "", "5", "5-", "-5", "5-9": what may follow the colon.
bool is_position_text(std::string_view s) {
    size_t dashes = 0;
    for (char c : s) {
        if (c == '-') ++dashes;
        else if (c < '0' || c > '9') return false;
    }
    return dashes <= 1;
}

// Does `piece`, the text up to the next comma, continue the number `tok` ends
// in? `grouped`: that number already has a group of three.
bool continues_number(const std::string& tok, std::string_view piece, bool grouped) {
    const size_t colon = tok.rfind(':');
    if (colon == std::string::npos || !is_position_text(std::string_view(tok).substr(colon + 1))) return false;
    const size_t run = tok.size() - 1 - tok.find_last_of(":-");
    if (run == 0 || (!grouped && run > 3)) return false;
    const size_t digits = std::min(piece.find_first_not_of("0123456789"), piece.size());
    if (digits != 3) return false;
    return piece.size() == 3 || (piece[3] == '-' && is_position_text(piece) &&
                                 tok.find('-', colon) == std::string::npos);
}

std::string parse_window(const std::string& text, bool braces, const std::string& name_in_braces,
                         std::string_view after, bool one_based, Region* out) {
    const std::string bad = "Invalid region '" + text + "' (expected chrom[:start[-end]])";
    std::string_view pos;
    *out = Region{};
    if (braces) {
        out->chrom = name_in_braces;
        if (!after.empty() && after[0] != ':') return bad;
        if (!after.empty()) pos = after.substr(1);
        if (!is_position_text(pos)) return bad;
    } else {
        const size_t colon = text.rfind(':');
        out->chrom = text;
        if (colon != std::string::npos) {
            const std::string_view rest = std::string_view(text).substr(colon + 1);
            if (is_position_text(rest)) {
                pos = rest;
                out->chrom = text.substr(0, colon);
                if (!rest.empty()) out->whole = text;
            } else if (text.find_first_of(":*") == colon) {
                return bad;                       // chr1:5x, chr1:-5-10, chr1:x-y
            }
        }
    }
    if (out->chrom.empty()) return bad;
    if (pos.empty()) return "";
    const size_t dash = pos.find('-');
    const std::string_view a = pos.substr(0, dash);
    const std::string_view b = dash == std::string_view::npos ? std::string_view() : pos.substr(dash + 1);
    auto number = [](std::string_view t, int64_t* v) {
        const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), *v);
        return ec == std::errc() && end == t.data() + t.size();
    };
    int64_t first = 0, last = 0;
    if ((!a.empty() && !number(a, &first)) || (!b.empty() && !number(b, &last))) return bad;
    //            0-based half-open     1-based inclusive
    //   "a-b"    [a, b)                [a - 1, b)
    //   "a"      [a, a + 1)            [a - 1, a)
    //   "a-"     [a, …)                [a - 1, …)
    //   "-b"     […, b)                […, b)
    if (!a.empty()) out->start = one_based ? std::max<int64_t>(0, first - 1) : first;
    if (!b.empty()) out->end = last;
    else if (dash == std::string_view::npos) out->end = one_based ? first : first == INT64_MAX ? first : first + 1;
    if (out->end != INT64_MAX && out->end < out->start)
        return "Invalid region '" + text + "': the end is before the start";
    return "";
}

}  // namespace

std::string parse_region_list(const std::string& spec, bool one_based, std::vector<Region>* out) {
    auto trimmed = [](std::string t) {
        while (!t.empty() && std::isspace((unsigned char)t.back())) t.pop_back();
        size_t a = 0;
        while (a < t.size() && std::isspace((unsigned char)t[a])) ++a;
        return t.substr(a);
    };
    size_t p = 0;
    while (p < spec.size()) {
        if (spec[p] == ',' || std::isspace((unsigned char)spec[p])) { ++p; continue; }
        Region r;
        if (spec[p] == '{') {
            const size_t close = spec.find('}', p);
            if (close == std::string::npos) return "Invalid region '" + spec.substr(p) + "': no closing }";
            const std::string name = spec.substr(p + 1, close - p - 1);
            size_t e = std::min(spec.find(',', close), spec.size());
            std::string after = trimmed(spec.substr(close + 1, e - close - 1));
            // Thousands groups follow the braces as they do a plain name.
            for (bool grouped = false; e < spec.size();) {
                const size_t n = std::min(spec.find(',', e + 1), spec.size());
                const std::string piece = trimmed(spec.substr(e + 1, n - e - 1));
                if (spec[e + 1 < spec.size() ? e + 1 : e] == ' ' || !continues_number(after, piece, grouped)) break;
                after += piece;
                grouped = piece.size() == 3;
                e = n;
            }
            if (auto err = parse_window(spec.substr(p, e - p), true, name, after, one_based, &r); !err.empty())
                return err;
            p = e;
        } else {
            size_t e = std::min(spec.find(',', p), spec.size());
            std::string tok = trimmed(spec.substr(p, e - p));
            for (bool grouped = false; e < spec.size();) {
                const size_t n = std::min(spec.find(',', e + 1), spec.size());
                const std::string piece = spec.substr(e + 1, n - e - 1);
                if (!continues_number(tok, piece, grouped)) break;
                tok += piece;
                grouped = piece.size() == 3;
                e = n;
            }
            if (auto err = parse_window(tok, false, "", "", one_based, &r); !err.empty()) return err;
            p = e;
        }
        out->push_back(std::move(r));
    }
    return "";
}

std::string region_list_text(const std::vector<Region>& windows) {
    std::string s;
    for (const Region& r : windows) {
        if (!s.empty()) s += ",";
        const bool braces = r.chrom.find_first_of(":,{ ") != std::string::npos;
        s += (braces ? "{" : "") + r.chrom + (braces ? "}" : "") + ":";
        if (r.start != INT64_MIN) s += std::to_string(r.start);
        s += "-";
        if (r.end != INT64_MAX) s += std::to_string(r.end);
    }
    return s;
}

// vv's windows are 0-based half-open; htslib reads region text as 1-based
// inclusive at both ends: [s, e) is "chrom:(s+1)-e".
std::string region_to_htslib(const FileWindow& w) {
    std::string s = w.chrom.find_first_of(":,") == std::string::npos ? w.chrom : "{" + w.chrom + "}";
    if (w.start == INT64_MIN && w.end == INT64_MAX) return s;
    s += ":" + std::to_string(std::max<int64_t>(w.start == INT64_MIN ? 0 : w.start, 0) + 1);
    if (w.end != INT64_MAX) s += "-" + std::to_string(w.end);
    return s;
}

namespace {
struct RegionNotes {
    std::mutex mu;
    bool       to_stderr = true;
    std::map<std::string, std::string>           said;     // path → its notes
    std::map<std::string, std::set<std::string>> absent;   // path → contigs already named
};
RegionNotes& region_notes() { static RegionNotes n; return n; }

void add_region_note(RegionNotes& n, const std::string& path, const std::string& text) {
    if (n.to_stderr) std::fprintf(stderr, "vv: %s: %s\n", path.c_str(), text.c_str());
    std::string& s = n.said[path];
    s += (s.empty() ? "" : "; ") + text;
}
}  // namespace

void region_note(const std::string& path, const std::string& text) {
    RegionNotes& n = region_notes();
    std::lock_guard<std::mutex> lock(n.mu);
    add_region_note(n, path, text);
}

std::string take_region_note(const std::string& path) {
    RegionNotes& n = region_notes();
    std::lock_guard<std::mutex> lock(n.mu);
    n.absent.erase(path);
    auto node = n.said.extract(path);
    return node.empty() ? std::string() : std::move(node.mapped());
}

void region_notes_on_stderr(bool on) {
    RegionNotes& n = region_notes();
    std::lock_guard<std::mutex> lock(n.mu);
    n.to_stderr = on;
}

void note_absent_contigs(const std::vector<std::string>& names, const std::string& path) {
    RegionNotes& notes = region_notes();
    std::lock_guard<std::mutex> lock(notes.mu);
    std::set<std::string>& noted = notes.absent[path];
    std::string list;
    size_t fresh = 0;
    for (const std::string& n : names) {
        if (!noted.insert(n).second) continue;
        if (++fresh <= 5) list += (fresh > 1 ? ", '" : "'") + n + "'";
    }
    if (fresh == 0) return;
    if (fresh > 5) list += " and " + std::to_string(fresh - 5) + " more";
    add_region_note(notes, path, "no contig " + list + " in the file");
}

std::vector<Region> resolve_windows(const std::vector<Region>& asked, const ContigRank& rank,
                                    const std::string& path) {
    std::vector<Region> out = asked;
    std::unordered_map<std::string, std::pair<std::string, bool>> known;    // asked name → the file's, found
    bool noted = false;
    for (Region& w : out) {
        auto [it, fresh] = known.try_emplace(w.chrom);
        if (fresh) {
            it->second.first  = resolve_chrom(w.chrom, [&](const std::string& n) { return rank(n) >= 0; }, path, noted);
            it->second.second = rank(it->second.first) >= 0;
        }
        if (!it->second.second && !w.whole.empty() && rank(w.whole) >= 0) {
            w.chrom = w.whole;
            w.start = INT64_MIN;
            w.end   = INT64_MAX;
        } else {
            w.chrom = it->second.first;
        }
        w.whole.clear();
    }
    return out;
}

void Spans::seal() {
    std::sort(v_.begin(), v_.end());
    size_t n = 0;
    for (const auto& w : v_) {
        if (n > 0 && w.first < v_[n - 1].second) v_[n - 1].second = std::max(v_[n - 1].second, w.second);
        else                                     v_[n++] = w;
    }
    v_.resize(n);
}

std::vector<FileWindow> file_windows(const std::vector<Region>& asked, const ContigRank& rank,
                                     const std::string& path) {
    struct Contig { std::string name; int64_t rank; Spans spans; };
    std::vector<Contig> contigs;
    std::unordered_map<std::string, size_t> at;         // name → its place in contigs; npos: absent
    std::vector<std::string> absent;
    for (const Region& w : resolve_windows(asked, rank, path)) {
        auto [it, fresh] = at.try_emplace(w.chrom, std::string::npos);
        if (fresh) {
            const int64_t r = rank(w.chrom);
            if (r < 0) { absent.push_back(w.chrom); continue; }
            it->second = contigs.size();
            contigs.push_back({w.chrom, r, {}});
        }
        if (it->second != std::string::npos) contigs[it->second].spans.add(w.start, w.end);
    }
    note_absent_contigs(absent, path);
    std::stable_sort(contigs.begin(), contigs.end(), [](const Contig& a, const Contig& b) { return a.rank < b.rank; });
    std::vector<FileWindow> out;
    for (Contig& c : contigs) {
        c.spans.seal();
        int64_t seen = INT64_MIN;
        for (const auto& [s, e] : c.spans.list()) {
            out.push_back({c.name, s, e, seen});
            seen = e;
        }
    }
    return out;
}

WindowScan::WindowScan(const std::vector<Region>& windows, std::string path) : path_(std::move(path)) {
    std::unordered_map<std::string, size_t> at;
    for (const Region& w : windows) {
        const auto [it, fresh] = at.try_emplace(w.chrom, asked_.size());
        if (fresh) asked_.push_back(w.chrom);
        auto add = [&](const std::string& name, int64_t start, int64_t end) {
            if (name.empty()) return;
            Contig& c = contigs_[name];
            c.spans.add(start, end);
            if (c.asked.empty() || c.asked.back() != it->second) c.asked.push_back(it->second);
        };
        add(w.chrom, w.start, w.end);
        add(chrom_alias(w.chrom), w.start, w.end);
        add(w.whole, INT64_MIN, INT64_MAX);
    }
    found_.assign(asked_.size(), 0);
    for (auto& [name, c] : contigs_) c.spans.seal();
}

bool WindowScan::overlaps(std::string_view chrom, int64_t beg, int64_t end) {
    if (chrom != last_name_) {
        last_name_ = std::string(chrom);
        const auto it = contigs_.find(chrom);
        last_ = it == contigs_.end() ? nullptr : &it->second;
        if (last_)
            for (size_t k : last_->asked) found_[k] = 1;
    }
    return last_ && last_->spans.overlaps(beg, end);
}

void WindowScan::finish() {
    std::vector<std::string> names;
    for (size_t k = 0; k < asked_.size(); ++k)
        if (!found_[k]) names.push_back(asked_[k]);
    note_absent_contigs(names, path_);
}

// True when htslib finds a tabix / CSI index for `path`. Loading it with
// htslib's logging off keeps its "[E::idx_find_and_load] Could not retrieve
// index file" line off stderr: a missing index is an expected case here.
bool tabix_index_exists(const std::string& path) {
    const int level = hts_get_log_level();
    hts_set_log_level(HTS_LOG_OFF);
    tbx_t* tbx = vv_tbx_index_load(path.c_str());
    hts_set_log_level((htsLogLevel)level);
    if (!tbx) return false;
    tbx_destroy(tbx);
    return true;
}

// -r over a text file that has no tabix index: read every data line and keep
// those overlapping a window, as a tabix query of the same file would. Each
// line's span follows tabix's presets, as 0-based half-open:
//   BED      chrom, start, end (col 1-3; a zero-length interval counts 1 bp)
//   GFF/GTF  seqid, start - 1, end (col 1, 4, 5; 1-based inclusive)
//   VCF      CHROM, POS - 1, POS - 1 + len(REF), or INFO END= when present
//   SAM      RNAME, POS - 1, plus the reference length of CIGAR ('*' = 1)
//   PAF      target name, start, end (col 6, 8, 9)
//   mpileup  chrom, pos - 1, pos
// A window's chromosome also matches its UCSC / Ensembl alias (chr1 / 1).
// A line whose coordinates do not parse is passed on, so the reader reports
// it as it would without -r; blank lines are passed on and skipped there.
