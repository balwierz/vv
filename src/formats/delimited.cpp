// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// TSV / CSV and the text genomics formats read as delimited text
// (BED, VCF, GFF / GTF, SAM, PAF, mpileup, MatrixMarket, PLINK, ...).

#include "internal.hpp"

#include <arrow/util/utf8.h>

#include <deque>
#include <future>

class TabixInputStream : public arrow::io::InputStream {
    htsFile*               fp_     = nullptr;
    tbx_t*                 tbx_    = nullptr;
    std::vector<hts_itr_t*> iters_;
    size_t                 cur_iter_ = 0;
    std::string            buf_;       // current line + '\n', drained byte-by-byte
    size_t                 pos_     = 0;
    bool                   eof_     = false;
    bool                   closed_  = false;
    // Reused across records: htslib's line reader (bgzf_getline) resets `l` and
    // reallocs `s` only when a line outgrows it, so keeping one buffer for the
    // whole scan avoids a malloc+free per record. Freed once in the destructor.
    kstring_t              ks_      = {0, 0, nullptr};
public:
    static std::string open(const std::string& path,
                            const std::vector<Region>& windows,
                            std::shared_ptr<TabixInputStream>* out)
    {
        auto self = std::shared_ptr<TabixInputStream>(new TabixInputStream());
        self->fp_  = hts_open(path.c_str(), "r");
        if (!self->fp_) return "Cannot open '" + path + "' for tabix";
        self->tbx_ = vv_tbx_index_load(path.c_str());
        if (!self->tbx_) {
            hts_close(self->fp_); self->fp_ = nullptr;
            return "No tabix index (.tbi) found for '" + path + "'. "
                   "Index it with: tabix -p <type> '" + path + "'";
        }
        int nseq = 0;
        const char** seqs = tbx_seqnames(self->tbx_, &nseq);
        std::unordered_map<std::string, int64_t> rank;
        for (int i = 0; seqs && i < nseq; ++i) rank.emplace(seqs[i], i);
        free(seqs);
        self->windows_ = file_windows(windows, [&](const std::string& n) {
            const auto it = rank.find(n);
            return it == rank.end() ? int64_t{-1} : it->second;
        }, path);
        for (const FileWindow& w : self->windows_) {
            hts_itr_t* it = tbx_itr_queryi(self->tbx_, tbx_name2id(self->tbx_, w.chrom.c_str()),
                                           w.start == INT64_MIN ? 0 : w.start,
                                           w.end == INT64_MAX ? HTS_POS_MAX : (hts_pos_t)w.end);
            if (!it) return "Cannot query region '" + region_to_htslib(w) + "' in '" + path + "'";
            self->iters_.push_back(it);
        }
        *out = std::move(self);
        return "";
    }

    ~TabixInputStream() override {
        for (auto* it : iters_) if (it) tbx_itr_destroy(it);
        if (tbx_) tbx_destroy(tbx_);
        if (fp_)  hts_close(fp_);
        if (ks_.s) free(ks_.s);
    }

    arrow::Status Close() override { closed_ = true; return arrow::Status::OK(); }
    bool closed() const override { return closed_; }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("TabixInputStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* out) override {
        uint8_t* p = static_cast<uint8_t*>(out);
        int64_t total = 0;
        while (n > 0 && !eof_) {
            if (pos_ >= buf_.size()) {
                if (!fetch_next_line()) break;
            }
            int64_t avail = (int64_t)(buf_.size() - pos_);
            int64_t take  = std::min(n, avail);
            std::memcpy(p, buf_.data() + pos_, (size_t)take);
            pos_ += (size_t)take;
            p += take; n -= take; total += take;
        }
        if (failed_ && total == 0)
            return arrow::Status::IOError("reading the windows through the index failed: "
                                          "the file or its index is damaged");
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
private:
    std::vector<FileWindow> windows_;     // one per iterator
    bool failed_ = false;
    bool fetch_next_line() {
        while (cur_iter_ < iters_.size()) {
            int r = tbx_itr_next(fp_, tbx_, iters_[cur_iter_], &ks_);
            if (r >= 0) {
                if (iters_[cur_iter_]->curr_beg < windows_[cur_iter_].seen_end) continue;
                buf_.assign(ks_.s, ks_.l);
                buf_ += '\n';
                pos_ = 0;
                return true;
            }
            if (r < -1) {                    // -1: this window is done
                failed_ = true;
                break;
            }
            ++cur_iter_;
        }
        eof_ = true;
        return false;
    }
};
class RegionScanStream : public arrow::io::InputStream {
public:
    enum class Kind { BED, GFF, VCF, SAM, PAF, Mpileup, IntervalList, Psl };
private:
    std::shared_ptr<arrow::io::InputStream> inner_;
    LineReader          lr_;
    Kind                kind_;
    char                delim_;
    WindowScan          windows_;
    std::string         out_buf_;
    size_t              out_pos_    = 0;
    bool                inner_done_ = false;

    static bool to_int(std::string_view v, int64_t* out) {
        if (v.empty()) return false;
        auto r = std::from_chars(v.data(), v.data() + v.size(), *out);
        return r.ec == std::errc() && r.ptr == v.data() + v.size();
    }
    static int64_t cigar_ref_len(std::string_view c) {
        if (c == "*") return 1;
        int64_t len = 0, n = 0;
        for (char ch : c) {
            if (ch >= '0' && ch <= '9') { n = n * 10 + (ch - '0'); continue; }
            if (ch == 'M' || ch == 'D' || ch == 'N' || ch == '=' || ch == 'X') len += n;
            n = 0;
        }
        return len > 0 ? len : 1;
    }
    // The longest SVLEN of the ALT alleles that cover reference bases after POS
    // (one value per allele); 0 without one.
    static int64_t sv_ref_len(std::string_view alt, std::string_view svlen) {
        int64_t longest = 0;
        while (!alt.empty() && !svlen.empty()) {
            const size_t a = std::min(alt.find(','), alt.size()), v = std::min(svlen.find(','), svlen.size());
            const std::string_view kind = alt.substr(0, std::min<size_t>(a, 4));
            int64_t n;
            if ((kind == "<DEL" || kind == "<DUP" || kind == "<INV" || kind == "<CNV") &&
                to_int(svlen.substr(0, v), &n) && n != INT64_MIN)
                longest = std::max(longest, std::min<int64_t>(std::abs(n), INT32_MAX));
            alt.remove_prefix(std::min(a + 1, alt.size()));
            svlen.remove_prefix(std::min(v + 1, svlen.size()));
        }
        return longest;
    }
    // 1 for a PSL line with a bin column in front (a UCSC table dump).
    static int psl_bin(std::string_view line) { return std::count(line.begin(), line.end(), '\t') == 21; }
    // The line's span; false when its coordinates do not parse.
    bool span(std::string_view line, std::string_view* chrom,
              int64_t* beg, int64_t* end) const {
        std::string_view f[18];
        int nf = 0;
        size_t start = 0;
        const int want = kind_ == Kind::VCF ? 8 : kind_ == Kind::PAF ? 9
                       : kind_ == Kind::GFF ? 5 : kind_ == Kind::SAM ? 6
                       : kind_ == Kind::BED || kind_ == Kind::IntervalList ? 3
                       : kind_ == Kind::Psl ? 17 + psl_bin(line) : 2;
        while (nf < want) {
            size_t d = line.find(delim_, start);
            f[nf++] = line.substr(start, d == std::string_view::npos ? d : d - start);
            if (d == std::string_view::npos) break;
            start = d + 1;
        }
        if (nf < want) return false;
        switch (kind_) {
            case Kind::BED:
                *chrom = f[0];
                if (!to_int(f[1], beg) || !to_int(f[2], end)) return false;
                if (*end <= *beg) *end = *beg + 1;
                return true;
            case Kind::GFF:
                *chrom = f[0];
                if (!to_int(f[3], beg) || !to_int(f[4], end)) return false;
                *beg -= 1;
                return true;
            case Kind::VCF: {
                // The furthest of REF, INFO END= (1-based inclusive; one
                // before POS is ignored) and the SVLEN of each <DEL>, <DUP>,
                // <INV> and <CNV> allele, as htslib computes it for an index.
                *chrom = f[0];
                if (!to_int(f[1], beg)) return false;
                *beg -= 1;
                *end = *beg + (int64_t)std::max<size_t>(f[3].size(), 1);
                std::string_view info = f[7];
                for (size_t p = 0; p < info.size();) {
                    size_t sc = info.find(';', p);
                    std::string_view kv = info.substr(p, sc == std::string_view::npos ? sc : sc - p);
                    int64_t e;
                    if (kv.size() > 4 && kv.substr(0, 4) == "END=" && to_int(kv.substr(4), &e))
                        *end = std::max(*end, e);
                    else if (kv.size() > 6 && kv.substr(0, 6) == "SVLEN=")
                        *end = std::max(*end, *beg + 1 + sv_ref_len(f[4], kv.substr(6)));
                    if (sc == std::string_view::npos) break;
                    p = sc + 1;
                }
                return true;
            }
            case Kind::SAM:
                *chrom = f[2];
                if (*chrom == "*" || !to_int(f[3], beg)) return false;
                *beg -= 1;
                *end = *beg + cigar_ref_len(f[5]);
                return true;
            case Kind::PAF:
                *chrom = f[5];
                return to_int(f[7], beg) && to_int(f[8], end);
            case Kind::IntervalList:
                *chrom = f[0];
                if (!to_int(f[1], beg) || !to_int(f[2], end)) return false;
                *beg -= 1;
                return true;
            case Kind::Psl: {                      // tName, tStart, tEnd
                const int b = want - 17;
                *chrom = f[13 + b];
                return to_int(f[15 + b], beg) && to_int(f[16 + b], end);
            }
            case Kind::Mpileup:
                *chrom = f[0];
                if (!to_int(f[1], beg)) return false;
                *end = *beg; *beg -= 1;
                return true;
        }
        return false;
    }
    bool keep(std::string_view line) {
        if (line.empty()) return true;
        std::string_view chrom;
        int64_t beg, end;
        if (!span(line, &chrom, &beg, &end)) {
            // An unmapped SAM read (RNAME '*') lies in no window.
            return !(kind_ == Kind::SAM && line.find(delim_) != std::string_view::npos &&
                     chrom == "*");
        }
        return windows_.overlaps(chrom, beg, end);
    }
    bool refill() {
        out_buf_.clear(); out_pos_ = 0;
        std::string line;
        while (out_buf_.empty()) {
            bool ok = lr_.read_line(&line);
            const bool any = ok || !line.empty();
            const bool kept = any && keep(line);
            if (!ok) { inner_done_ = true; windows_.finish(); }
            if (!any) return false;
            if (kept) { out_buf_ = line; out_buf_ += '\n'; }
            else if (inner_done_) return false;
        }
        return true;
    }

public:
    RegionScanStream(std::shared_ptr<arrow::io::InputStream> inner, Kind kind, char delim,
                     const std::vector<Region>& windows, std::string path)
        : inner_(inner), lr_(inner), kind_(kind), delim_(delim), windows_(windows, std::move(path)) {}

    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("RegionScanStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* buf) override {
        uint8_t* p = static_cast<uint8_t*>(buf);
        int64_t total = 0;
        while (n > 0) {
            if (out_pos_ >= out_buf_.size()) {
                if (inner_done_ || !refill()) break;
            }
            int64_t avail = (int64_t)(out_buf_.size() - out_pos_);
            int64_t take  = std::min(n, avail);
            std::memcpy(p, out_buf_.data() + out_pos_, (size_t)take);
            p += take; out_pos_ += (size_t)take; n -= take; total += take;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};
// Each line cut to its first `max_fields` tab-separated fields (SAM, GFF:
// optional trailing fields Arrow's fixed-width parser would reject). With
// `comment` set, lines starting with it are dropped wherever they are — GFF3
// puts `###` and `#` lines between records — and `##FASTA` ends the records
// (GFF3: sequences follow).
// A BGZF file (bgzip: what tabix indexes) decoded by htslib on `threads`
// threads; Arrow's gzip stream decodes on one. For full scans only: a
// preview would make the decoders read ahead for nothing.
class BgzfInputStream : public arrow::io::InputStream {
    BGZF*   fp_  = nullptr;
    int64_t pos_ = 0;
public:
    static arrow::Result<std::shared_ptr<BgzfInputStream>> Open(const std::string& path, int threads) {
        BGZF* fp = bgzf_open(path.c_str(), "r");
        if (!fp) return arrow::Status::IOError("cannot open '", path, "' as BGZF");
        if (threads > 1 && bgzf_mt(fp, threads, 256) < 0) {
            bgzf_close(fp);
            return arrow::Status::IOError("cannot start BGZF threads for '", path, "'");
        }
        auto s = std::make_shared<BgzfInputStream>();
        s->fp_ = fp;
        return s;
    }
    ~BgzfInputStream() override { if (fp_) bgzf_close(fp_); }
    arrow::Status Close() override {
        if (fp_) { bgzf_close(fp_); fp_ = nullptr; }
        return arrow::Status::OK();
    }
    bool closed() const override { return fp_ == nullptr; }
    arrow::Result<int64_t> Tell() const override { return pos_; }
    arrow::Result<int64_t> Read(int64_t nbytes, void* out) override {
        if (!fp_) return arrow::Status::Invalid("BGZF stream is closed");
        int64_t done = 0;
        while (done < nbytes) {
            const ssize_t n = bgzf_read(fp_, static_cast<char*>(out) + done,
                                        (size_t)std::min<int64_t>(nbytes - done, 1 << 30));
            if (n < 0) return arrow::Status::IOError("BGZF read error");
            if (n == 0) break;
            done += n;
        }
        pos_ += done;
        return done;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t nbytes) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(nbytes));
        ARROW_ASSIGN_OR_RAISE(int64_t n, Read(nbytes, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(n, /*shrink_to_fit=*/false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};

// True when the file starts with a BGZF block (gzip with the "BC" extra
// field), so htslib can decode it on several threads.
static bool file_is_bgzf(const std::string& path) {
    unsigned char m[18] = {0};
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    const size_t n = std::fread(m, 1, sizeof m, f);
    std::fclose(f);
    return n == sizeof m && m[0] == 0x1f && m[1] == 0x8b && (m[3] & 4) && m[12] == 'B' && m[13] == 'C';
}

// Each line of `in` cut to its first `n` tab-separated fields (the parse
// tasks' form of TruncateFieldsStream).
static std::string cut_fields(const std::string& in, int n) {
    std::string out;
    out.reserve(in.size() / 8);
    size_t b = 0;
    while (b < in.size()) {
        size_t e = in.find('\n', b);
        if (e == std::string::npos) e = in.size();
        size_t cut = b;
        int seen = 0;
        while (cut < e) {
            const void* t = std::memchr(in.data() + cut, '\t', e - cut);
            if (!t) { cut = e; break; }
            cut = (size_t)(static_cast<const char*>(t) - in.data());
            if (++seen == n) break;
            ++cut;
        }
        out.append(in, b, cut - b);
        out.push_back('\n');
        b = e + 1;
    }
    return out;
}

// A BED line that is no record: `#`, or the words `track` / `browser`.
// Concatenated files have them anywhere.
static bool is_bed_note(std::string_view line) {
    if (line.empty()) return false;
    if (line[0] == '#') return true;
    const std::string_view word = line[0] == 't' ? "track" : line[0] == 'b' ? "browser" : "";
    return !word.empty() && line.substr(0, word.size()) == word &&
           (line.size() == word.size() || line[word.size()] == ' ' || line[word.size()] == '\t' ||
            line[word.size()] == '\r');
}

// Take such lines out of `s`, which starts at a line's start. Its last line is
// judged only when it is whole: it ends in a newline, or `final`.
static void drop_bed_notes(std::string* s, bool final) {
    size_t out = 0, kept = 0;            // [0, out) is written; from `kept` on not looked at yet
    bool any = false;
    for (size_t b = 0; b < s->size();) {
        const void* nl = std::memchr(s->data() + b, '\n', s->size() - b);
        const size_t e = nl ? (size_t)(static_cast<const char*>(nl) - s->data()) + 1 : s->size();
        const char c = (*s)[b];
        if ((c == '#' || c == 't' || c == 'b') && (nl || final) &&
            is_bed_note(std::string_view(*s).substr(b, e - b - (nl ? 1 : 0)))) {
            if (any && b > kept) std::memmove(s->data() + out, s->data() + kept, b - kept);
            out += b - kept;
            kept = e;
            any = true;
        }
        b = e;
    }
    if (!any) return;
    std::memmove(s->data() + out, s->data() + kept, s->size() - kept);
    s->resize(out + s->size() - kept);
}

// drop_bed_notes on a stream, for the serial reader.
class BedNotesStream : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> inner_;
    std::string buf_, tail_;             // whole lines to hand out; the start of the next line
    size_t      pos_ = 0;
    bool        done_ = false;

    arrow::Status refill() {
        while (pos_ >= buf_.size() && !done_) {
            ARROW_ASSIGN_OR_RAISE(auto b, inner_->Read(1 << 20));
            done_ = b->size() == 0;
            tail_.append(reinterpret_cast<const char*>(b->data()), (size_t)b->size());
            const size_t nl = done_ ? tail_.size() : tail_.rfind('\n') + 1;   // npos + 1 = 0
            buf_.assign(tail_, 0, nl);
            tail_.erase(0, nl);
            pos_ = 0;
            drop_bed_notes(&buf_, done_);
        }
        return arrow::Status::OK();
    }

public:
    explicit BedNotesStream(std::shared_ptr<arrow::io::InputStream> inner) : inner_(std::move(inner)) {}
    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("BedNotesStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* out) override {
        int64_t total = 0;
        while (total < n) {
            ARROW_RETURN_NOT_OK(refill());
            const int64_t take = std::min<int64_t>(n - total, (int64_t)(buf_.size() - pos_));
            if (take == 0) break;
            std::memcpy(static_cast<uint8_t*>(out) + total, buf_.data() + pos_, (size_t)take);
            pos_ += (size_t)take;
            total += take;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};

// The records of a piece of delimited text that starts at a record's start.
// With `quoting`, a double quote at the start of a field opens a quoted field
// and `""` inside one is a literal quote (Arrow's parser has the same rules: a
// quote anywhere else is text), so a newline inside quotes ends no record.
struct RecordScan {
    size_t last_end = std::string_view::npos;   // the last newline that ends a record
    size_t longest = 0;                         // bytes of the longest complete record
    bool   quoted_newline = false;
    bool   open_quote = false;                  // the text ends inside a quoted field
};
static RecordScan scan_records(std::string_view s, char delim, bool quoting) {
    RecordScan r;
    size_t start = 0, pos = 0;
    while (pos <= s.size()) {
        size_t q = quoting ? s.find('"', pos) : std::string_view::npos;
        const size_t stop = q == std::string_view::npos ? s.size() : q;
        while (pos < stop) {
            const void* nl = std::memchr(s.data() + pos, '\n', stop - pos);
            if (!nl) break;
            r.last_end = (size_t)(static_cast<const char*>(nl) - s.data());
            r.longest = std::max(r.longest, r.last_end - start);
            start = pos = r.last_end + 1;
        }
        if (q == std::string_view::npos) break;
        if (q > 0 && s[q - 1] != delim && s[q - 1] != '\n') { pos = q + 1; continue; }
        size_t c = q + 1;
        for (;;) {
            c = s.find('"', c);
            if (c == std::string_view::npos || c + 1 >= s.size() || s[c + 1] != '"') break;
            c += 2;
        }
        const size_t end = c == std::string_view::npos ? s.size() : c;
        if (std::memchr(s.data() + q, '\n', end - q)) r.quoted_newline = true;
        if (c == std::string_view::npos) { r.open_quote = true; break; }
        pos = c + 1;
    }
    return r;
}
// How far a quoted field may run before its opening quote is taken for text.
constexpr size_t kMaxQuotedField = (size_t)64 << 20;

static size_t utf8_length(unsigned char c) {
    return c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
}

static bool is_utf8(const uint8_t* p, int64_t n) {
    // Most data is ASCII: OR all bytes (vectorised), then look closer.
    uint8_t high = 0;
    for (int64_t i = 0; i < n; ++i) high |= p[i];
    return high < 0x80 || arrow::util::ValidateUTF8(p, n);
}

static std::string windows1252_to_utf8(const std::string& s) {
    static const uint16_t k1252[32] = {
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,
        0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
        0x0153, 0x9D, 0x017E, 0x0178};
    std::string out;
    out.reserve(s.size() + s.size() / 8);
    const uint8_t* u = reinterpret_cast<const uint8_t*>(s.data());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = u[i];
        if (c < 0x80) { out += (char)c; ++i; continue; }
        const size_t len = utf8_length(c);
        if (len > 1 && i + len <= s.size() && arrow::util::ValidateUTF8(u + i, (int64_t)len)) {
            out.append(s, i, len);
            i += len;
            continue;
        }
        const uint32_t cp = c < 0xA0 ? k1252[c - 0x80] : c;
        if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
        } else {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
        }
        out += (char)(0x80 | (cp & 0x3F));
        ++i;
    }
    return out;
}

// Shared by a Utf8InputStream and the reader of its text.
struct Utf8State {
    std::atomic<bool> converted{false};   // some bytes were not UTF-8
    std::atomic<bool> as_read{false};     // pass the bytes on: the reader checks its blocks
};

// Text as UTF-8: bytes that are not valid UTF-8 are read as Windows-1252 (a
// superset of printable Latin-1), as spreadsheets on Windows and older tools
// write it; valid sequences pass as they are.
class Utf8InputStream final : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> in_;
    std::shared_ptr<Utf8State> state_;
    std::string carry_;                 // an incomplete sequence at the end of the last read
    std::string out_;                   // converted text not handed out yet
    size_t pos_ = 0;
    bool eof_ = false;

    // How many bytes at the end of `p` begin a sequence that goes on.
    static size_t open_tail(const uint8_t* p, size_t n) {
        for (size_t k = 1; k <= 3 && k <= n; ++k) {
            const unsigned char c = p[n - k];
            if ((c & 0xC0) == 0x80) continue;
            return utf8_length(c) > k ? k : 0;
        }
        return 0;
    }
    std::string checked(std::string s) {
        if (is_utf8(reinterpret_cast<const uint8_t*>(s.data()), (int64_t)s.size())) return s;
        if (state_) state_->converted = true;
        return windows1252_to_utf8(s);
    }

public:
    explicit Utf8InputStream(std::shared_ptr<arrow::io::InputStream> in,
                             std::shared_ptr<Utf8State> state = nullptr)
        : in_(std::move(in)), state_(std::move(state)) {
        arrow::util::InitializeUTF8();
    }
    arrow::Status Close() override { return in_->Close(); }
    bool closed() const override { return in_->closed(); }
    arrow::Result<int64_t> Tell() const override { return arrow::Status::NotImplemented("Utf8InputStream::Tell"); }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto b, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(const int64_t got, Read(n, b->mutable_data()));
        ARROW_RETURN_NOT_OK(b->Resize(got, false));
        return std::shared_ptr<arrow::Buffer>(std::move(b));
    }
    // Reads into the caller's memory and looks at the bytes there; only text
    // that has to be converted takes a copy.
    arrow::Result<int64_t> Read(int64_t n, void* p) override {
        uint8_t* to = static_cast<uint8_t*>(p);
        while (n > 0) {
            if (pos_ < out_.size()) {
                const int64_t take = std::min<int64_t>(n, (int64_t)(out_.size() - pos_));
                std::memcpy(to, out_.data() + pos_, (size_t)take);
                pos_ += (size_t)take;
                return take;
            }
            if (eof_) return 0;
            if (state_ && state_->as_read) {
                if (carry_.empty()) return in_->Read(n, p);
                out_ = std::move(carry_);
                carry_.clear();
                pos_ = 0;
                continue;
            }
            out_.clear();
            pos_ = 0;
            if (n < 16) {                            // no room for a carried sequence
                char few[64];
                ARROW_ASSIGN_OR_RAISE(const int64_t got, in_->Read((int64_t)sizeof few, few));
                eof_ = got == 0;
                std::string s = std::move(carry_);
                s.append(few, (size_t)got);
                const size_t tail = eof_ ? 0 : open_tail(reinterpret_cast<const uint8_t*>(s.data()), s.size());
                carry_ = s.substr(s.size() - tail);
                s.resize(s.size() - tail);
                out_ = checked(std::move(s));
                continue;
            }
            const size_t had = carry_.size();
            std::memcpy(to, carry_.data(), had);
            carry_.clear();
            ARROW_ASSIGN_OR_RAISE(const int64_t got, in_->Read(n - (int64_t)had, to + had));
            eof_ = got == 0;
            const size_t all = had + (size_t)got, tail = eof_ ? 0 : open_tail(to, all), whole = all - tail;
            carry_.assign(reinterpret_cast<const char*>(to) + whole, tail);
            if (is_utf8(to, (int64_t)whole)) {
                if (whole > 0) return (int64_t)whole;
            } else {
                out_ = checked(std::string(reinterpret_cast<const char*>(to), whole));
            }
        }
        return 0;
    }
};

// Parses delimited text on several threads. Arrow's StreamingReader parses
// its blocks one after another; this reader cuts the (decoded) stream into
// blocks at the last record end before `block` bytes — a record longer than
// that extends its block to its end — and parses up to `threads` of them at
// once, each by a single-threaded StreamingReader over the block's bytes
// with the column names and every column's type given (no inference), so
// each block reads exactly as the serial reader would read it. Batches come
// out in file order. Whether a newline ends a record or stands in a quoted
// field is found by reading every quote up to it; that is left to the parsing
// threads: a block is cut at its last newline, the thread that parses it
// checks that it does not end inside quotes, and the first one that does is
// cut again, with everything read after it, one record end at a time from
// there on (`exact_`; from the start when the sample has such a newline).
// `skip_first` drops the header row at the start of the first block.
class ParallelCsvReader : public arrow::RecordBatchReader {
public:
    using Batches = std::vector<std::shared_ptr<arrow::RecordBatch>>;
    ParallelCsvReader(std::shared_ptr<arrow::io::InputStream> input,
                      std::shared_ptr<arrow::Schema> schema,
                      arrow::csv::ReadOptions ropts, arrow::csv::ParseOptions popts,
                      arrow::csv::ConvertOptions copts, int64_t block, int threads,
                      bool skip_first, int cut = 0, bool exact = false, bool bed_notes = false,
                      std::shared_ptr<Utf8State> utf8 = nullptr)
        : input_(std::move(input)), schema_(std::move(schema)), ropts_(std::move(ropts)),
          popts_(std::move(popts)), copts_(std::move(copts)), block_(block),
          threads_(std::max(1, threads)), skip_first_(skip_first), cut_(cut), exact_(exact), bed_notes_(bed_notes),
          utf8_(std::move(utf8)) {
        if (utf8_) utf8_->as_read = true;       // checked per block, in parallel
        ropts_.column_names.clear();
        for (const auto& f : schema_->fields()) ropts_.column_names.push_back(f->name());
        ropts_.autogenerate_column_names = false;
        ropts_.use_threads = false;
        ropts_.skip_rows = 0;
        ropts_.skip_rows_after_names = 0;
        copts_.column_types.clear();
        for (const auto& f : schema_->fields()) copts_.column_types[f->name()] = f->type();
        // Converted columns only (include_columns): the blocks' batches hold
        // those, in that order.
        if (!copts_.include_columns.empty()) {
            arrow::FieldVector fv;
            for (const auto& n : copts_.include_columns) fv.push_back(schema_->GetFieldByName(n));
            schema_ = arrow::schema(std::move(fv));
        }
    }
    ~ParallelCsvReader() override {
        for (auto& b : inflight_) if (b.result.valid()) b.result.wait();
    }
    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }

    arrow::Status ReadNext(std::shared_ptr<arrow::RecordBatch>* out) override {
        *out = nullptr;
        if (!status_.ok()) return status_;
        while (ready_.empty()) {
            ARROW_RETURN_NOT_OK(fill());
            if (inflight_.empty()) return arrow::Status::OK();     // end of the stream
            const bool open_quote = inflight_.front().wait_open_quote();
            if (open_quote && !exact_) {
                // Not a record's end: this block and those after it again.
                std::string again;
                for (auto& b : inflight_) { b.result.wait(); again += *b.data; }
                skip_first_ = inflight_.front().first;
                inflight_.clear();
                carry_ = again + carry_;
                exact_ = true;
                continue;
            }
            arrow::Result<Batches> r = inflight_.front().result.get();
            auto spent = std::move(inflight_.front().data);
            inflight_.pop_front();
            if (spent && spent.use_count() == 1) spare_.push_back(std::move(*spent));
            if (!r.ok()) {
                // Arrow numbers rows within the block ("Row #26108: "), which
                // means nothing to the reader; the serial reader's message
                // has no row number, and this one matches it.
                std::string m = r.status().message();
                for (size_t p = m.find("Row #"); p != std::string::npos; p = m.find("Row #", p)) {
                    size_t e = p + 5;
                    while (e < m.size() && std::isdigit((unsigned char)m[e])) ++e;
                    if (e + 1 < m.size() && m[e] == ':' && m[e + 1] == ' ') m.erase(p, e + 2 - p);
                    else p = e;
                }
                status_ = arrow::Status(r.status().code(), m);
                return status_;
            }
            for (auto& b : *r) if (b && b->num_rows() > 0) ready_.push_back(std::move(b));
        }
        *out = std::move(ready_.front());
        ready_.pop_front();
        return fill();
    }

private:
    // Keep `threads_` blocks being parsed.
    arrow::Status fill() {
        while ((!eof_ || !carry_.empty()) && (int)inflight_.size() < threads_) {
            std::string chunk;
            if (!spare_.empty()) { chunk = std::move(spare_.back()); spare_.pop_back(); }
            chunk.assign(carry_);
            carry_.clear();
            for (size_t want = (size_t)block_;; want *= 2) {    // doubled for a longer record
                while (!eof_ && chunk.size() < want) {
                    ARROW_ASSIGN_OR_RAISE(auto b, input_->Read((int64_t)(want - chunk.size())));
                    if (b->size() == 0) eof_ = true;
                    else chunk.append(reinterpret_cast<const char*>(b->data()), (size_t)b->size());
                }
                if (eof_ && chunk.size() <= want) break;
                const std::string_view head(chunk.data(), std::min(want, chunk.size()));
                size_t nl = std::string_view::npos;
                if (exact_ && popts_.quoting)
                    nl = scan_records(head, popts_.delimiter, true).last_end;
                if (!exact_ || !popts_.quoting || (nl == std::string_view::npos && want > kMaxQuotedField))
                    nl = head.rfind('\n');
                if (nl == std::string_view::npos) continue;
                carry_.assign(chunk, nl + 1, std::string::npos);
                chunk.resize(nl + 1);
                break;
            }
            if (chunk.empty()) continue;
            arrow::csv::ReadOptions ro = ropts_;
            Block blk;
            blk.first = skip_first_;
            if (skip_first_) { ro.skip_rows = 1; skip_first_ = false; }
            ro.block_size = (int32_t)std::min<int64_t>((int64_t)chunk.size() + 1, INT32_MAX);
            auto data = std::make_shared<std::string>(std::move(chunk));
            const bool check = popts_.quoting && !exact_ && !(eof_ && carry_.empty());
            blk.data = data;
            blk.open_quote = std::make_shared<bool>(false);
            blk.result = std::async(std::launch::async,
                [data, ro, po = popts_, co = copts_, cut = cut_, notes = bed_notes_, check, utf8 = utf8_,
                 open_quote = blk.open_quote]() mutable -> arrow::Result<Batches> {
                    if (check && scan_records(*data, po.delimiter, true).open_quote) {
                        *open_quote = true;
                        return Batches{};
                    }
                    if (notes) {
                        drop_bed_notes(data.get(), true);
                        if (data->empty()) return Batches{};
                    }
                    if (cut > 0) *data = cut_fields(*data, cut);
                    if (utf8 && !is_utf8(reinterpret_cast<const uint8_t*>(data->data()), (int64_t)data->size())) {
                        *data = windows1252_to_utf8(*data);
                        utf8->converted = true;
                    }
                    ro.block_size = (int32_t)std::min<int64_t>((int64_t)data->size() + 1, INT32_MAX);
                    auto in = std::make_shared<arrow::io::BufferReader>(
                        std::make_shared<arrow::Buffer>(reinterpret_cast<const uint8_t*>(data->data()),
                                                        (int64_t)data->size()));
                    ARROW_ASSIGN_OR_RAISE(auto rd, arrow::csv::StreamingReader::Make(
                        arrow::io::default_io_context(), in, ro, po, co));
                    Batches out;
                    for (;;) {
                        std::shared_ptr<arrow::RecordBatch> b;
                        ARROW_RETURN_NOT_OK(rd->ReadNext(&b));
                        if (!b) break;
                        out.push_back(std::move(b));
                    }
                    return out;
                });
            inflight_.push_back(std::move(blk));
        }
        return arrow::Status::OK();
    }

    std::shared_ptr<arrow::io::InputStream> input_;
    std::shared_ptr<arrow::Schema>          schema_;
    arrow::csv::ReadOptions                 ropts_;
    arrow::csv::ParseOptions                popts_;
    arrow::csv::ConvertOptions              copts_;
    int64_t                                 block_;
    int                                     threads_;
    bool                                    skip_first_;
    int                                     cut_;      // > 0: lines cut to that many fields
    bool                                    eof_ = false;
    std::string                             carry_;
    bool                                    exact_;    // cut at record ends only
    bool                                    bed_notes_;   // drop_bed_notes on each block
    std::shared_ptr<Utf8State>              utf8_;
    struct Block {
        std::future<arrow::Result<Batches>> result;
        std::shared_ptr<std::string>        data;        // its text, to cut again
        std::shared_ptr<bool>               open_quote;  // it ended inside quotes
        bool                                first = false;
        bool wait_open_quote() const { result.wait(); return *open_quote; }
    };
    std::deque<Block>                       inflight_;
    std::vector<std::string>                spare_;    // buffers of parsed blocks
    std::deque<std::shared_ptr<arrow::RecordBatch>> ready_;
    arrow::Status                           status_;
};

// What --on-bad-row skip / null did: the rows with the wrong number of
// fields, the first one's line, and --bad-rows (one "line<TAB>text" per row).
// What --on-bad-row skip / null did: written by the stream (on the CSV
// reader's read-ahead thread), read by footer(). `muted`: the stream's reader
// was replaced (headerless retry), its lines are no longer the run's.
struct BadRowLog {
    std::mutex mu;
    int64_t count = 0;
    int64_t first_line = -1;
    std::FILE* out = nullptr;
    bool muted = false;
    void note(int64_t line, const std::string& text) {
        std::lock_guard<std::mutex> lk(mu);
        if (muted) return;
        ++count;
        if (first_line < 0) first_line = line;
        if (out) std::fprintf(out, "%lld\t%s\n", (long long)line, text.c_str());
    }
    void mute() {
        std::lock_guard<std::mutex> lk(mu);
        muted = true;
        if (out) { std::fclose(out); out = nullptr; }
    }
    std::pair<int64_t, int64_t> counts() {
        std::lock_guard<std::mutex> lk(mu);
        return {count, first_line};
    }
    ~BadRowLog() { if (out) std::fclose(out); }
};

// The position after each field of a delimited record (its delimiter, or the
// end), quotes as in scan_records: calls f(position) until it returns false.
template <class F>
static void each_field_end(std::string_view rec, char delim, bool quoted, F&& f) {
    size_t pos = 0;
    for (;;) {
        if (quoted && pos < rec.size() && rec[pos] == '"') {
            size_t c = pos + 1;
            for (;;) {
                c = rec.find('"', c);
                if (c == std::string_view::npos || c + 1 >= rec.size() || rec[c + 1] != '"') break;
                c += 2;
            }
            pos = c == std::string_view::npos ? rec.size() : c + 1;
        }
        const size_t d = rec.find(delim, pos);
        if (!f(d == std::string_view::npos ? rec.size() : d) || d == std::string_view::npos) return;
        pos = d + 1;
    }
}
static int count_fields(std::string_view rec, char delim, bool quoted) {
    int n = 0;
    each_field_end(rec, delim, quoted, [&](size_t) { ++n; return true; });
    return n;
}

// The record cut to its first `fields` fields.
static void cut_to_fields(std::string* rec, char delim, bool quoted, int fields) {
    int n = 0;
    size_t end = rec->size();
    each_field_end(*rec, delim, quoted, [&](size_t e) { end = e; return ++n < fields; });
    rec->resize(end);
}

// --on-bad-row skip / null: every data line's field count checked against
// the expected one (the header's, or the first line's when there is none:
// `expected` < 0). A line with another count is logged (BadRowLog), then
// dropped (skip) or padded with empty fields / cut (null). `short_only`:
// more fields are allowed (SAM / PAF optional fields). Blank lines and
// `comment` lines pass through untouched. `line` is the physical line
// number of the stream's first line in the file (0: not known).
class FieldCountStream : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> inner_;
    LineReader   lr_;
    char         delim_;
    bool         quoted_;
    int          expected_;
    bool         short_only_;
    char         comment_;
    bool         pad_;                 // null: pad / cut; skip: drop
    int64_t      line_;
    std::shared_ptr<BadRowLog> log_;
    bool         bed_;                 // `#`, track and browser lines are no records
    std::string  out_buf_;
    size_t       out_pos_    = 0;
    bool         inner_done_ = false;
    std::deque<std::string> ahead_;    // lines read past an unclosed quote

    // The next physical line; false at the end of the stream.
    bool next_line(std::string* line) {
        if (!ahead_.empty()) {
            *line = std::move(ahead_.front());
            ahead_.pop_front();
            return true;
        }
        if (inner_done_) return false;
        const bool ok = lr_.read_line(line);
        if (!ok) inner_done_ = true;
        return ok || !line->empty();
    }
    // out_buf_ ends inside a quoted field: append the lines it goes on over.
    // Only when that gives a record of the expected width; otherwise the quote
    // is a stray one, the line stands alone and the lines after it are kept.
    void join_quoted() {
        std::string rec = out_buf_, line;
        std::vector<std::string> used;
        for (bool open = true; open;) {
            if (rec.size() > kMaxQuotedField || !next_line(&line)) break;
            rec += '\n';
            rec += line;
            used.push_back(line);
            if (line.find('"') != std::string::npos) open = scan_records(rec, delim_, true).open_quote;
            if (open) continue;
            const int n = count_fields(rec, delim_, true);
            if (expected_ >= 0 && n != expected_ && !(short_only_ && n > expected_)) break;
            out_buf_ = std::move(rec);
            if (line_ > 0) line_ += (int64_t)used.size();
            return;
        }
        ahead_.insert(ahead_.begin(), std::make_move_iterator(used.begin()), std::make_move_iterator(used.end()));
    }

    bool refill() {
        out_pos_ = 0;
        for (;;) {
            out_buf_.clear();
            if (!next_line(&out_buf_)) return false;
            const int64_t this_line = line_ > 0 ? line_++ : 0;
            if (quoted_ && expected_ != 0 && out_buf_.find('"') != std::string::npos &&
                scan_records(out_buf_, delim_, true).open_quote)
                join_quoted();
            if (out_buf_.empty() || (comment_ && out_buf_[0] == comment_) ||
                (bed_ && is_bed_note(out_buf_))) {
                // GFF3's FASTA section: no more feature lines to check.
                if (comment_ == '#' && out_buf_.rfind("##FASTA", 0) == 0) expected_ = 0;
                break;
            }
            if (expected_ == 0) break;
            const int n = count_fields(out_buf_, delim_, quoted_);
            if (expected_ < 0) { expected_ = n; break; }
            if (n == expected_ || (short_only_ && n > expected_)) break;
            log_->note(this_line, out_buf_);
            if (!pad_) {                                    // skip
                continue;
            }
            if (n < expected_) out_buf_.append((size_t)(expected_ - n), delim_);
            else cut_to_fields(&out_buf_, delim_, quoted_, expected_);
            break;
        }
        out_buf_ += '\n';
        return true;
    }

public:
    FieldCountStream(std::shared_ptr<arrow::io::InputStream> inner, char delim, bool quoted, int expected,
                     bool short_only, char comment, bool pad, int64_t first_line,
                     std::shared_ptr<BadRowLog> log, bool bed)
        : inner_(inner), lr_(inner), delim_(delim), quoted_(quoted), expected_(expected),
          short_only_(short_only), comment_(comment), pad_(pad), line_(first_line), log_(std::move(log)),
          bed_(bed) {}

    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("FieldCountStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* buf) override {
        uint8_t* p = static_cast<uint8_t*>(buf);
        int64_t total = 0;
        while (n > 0) {
            if (out_pos_ >= out_buf_.size()) {
                if (!refill()) { out_buf_.clear(); break; }
            }
            const int64_t take = std::min(n, (int64_t)(out_buf_.size() - out_pos_));
            std::memcpy(p, out_buf_.data() + out_pos_, (size_t)take);
            p += take; out_pos_ += (size_t)take; n -= take; total += take;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};

class TruncateFieldsStream : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> inner_;
    LineReader   lr_;          // buffered reader — avoids one-byte-at-a-time reads
    int          max_fields_;
    char         comment_;
    std::string  out_buf_;
    size_t       out_pos_    = 0;
    bool         inner_done_ = false;

    bool refill() {
        out_pos_ = 0;
        for (;;) {
            bool ok = lr_.read_line(&out_buf_);
            if (!ok && out_buf_.empty()) { inner_done_ = true; return false; }
            if (!ok) inner_done_ = true;
            if (out_buf_.empty()) continue;
            if (comment_ && out_buf_[0] == comment_) {
                if (out_buf_.rfind("##FASTA", 0) == 0) { inner_done_ = true; out_buf_.clear(); return false; }
                if (inner_done_) { out_buf_.clear(); return false; }
                continue;
            }
            break;
        }
        // Truncate to at most max_fields tab-separated fields
        const char* b = out_buf_.data();
        const char* e = b + out_buf_.size();
        const char* p = b;
        for (int fields = 0; ; ) {
            const char* t = static_cast<const char*>(std::memchr(p, '\t', (size_t)(e - p)));
            if (!t) break;
            if (++fields == max_fields_) { out_buf_.resize((size_t)(t - b)); break; }
            p = t + 1;
        }
        out_buf_ += '\n';
        return true;
    }

public:
    TruncateFieldsStream(std::shared_ptr<arrow::io::InputStream> inner, int max_fields,
                         char comment = 0)
        : inner_(inner), lr_(inner), max_fields_(max_fields), comment_(comment) {}

    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("TruncateFieldsStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* buf) override {
        uint8_t* p = static_cast<uint8_t*>(buf);
        int64_t total = 0;
        while (n > 0) {
            if (out_pos_ >= out_buf_.size()) {
                if (inner_done_ || !refill()) break;
            }
            int64_t avail = (int64_t)(out_buf_.size() - out_pos_);
            int64_t take  = std::min(n, avail);
            std::memcpy(p, out_buf_.data() + out_pos_, (size_t)take);
            p += take; out_pos_ += (size_t)take; n -= take; total += take;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};
class PafTagsStream : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> inner_;
    LineReader               lr_;
    std::vector<std::string> tags_;
    std::string              out_buf_;
    size_t                   out_pos_    = 0;
    bool                     inner_done_ = false;

    bool refill() {
        out_buf_.clear(); out_pos_ = 0;
        std::string line;
        while (line.empty()) {
            bool ok = lr_.read_line(&line);
            if (!ok && line.empty()) { inner_done_ = true; return false; }
            if (!ok) inner_done_ = true;
        }
        std::vector<std::string_view> f;
        for (size_t a = 0;;) {
            size_t b = line.find('\t', a);
            f.emplace_back(std::string_view(line).substr(a, b == std::string::npos ? b : b - a));
            if (b == std::string::npos) break;
            a = b + 1;
        }
        for (size_t i = 0; i < 12; ++i) {
            if (i) out_buf_ += '\t';
            if (i < f.size()) out_buf_ += f[i];
        }
        for (const auto& t : tags_) {
            out_buf_ += '\t';
            for (size_t i = 12; i < f.size(); ++i)
                if (f[i].size() >= 5 && f[i].substr(0, 2) == t && f[i][2] == ':' && f[i][4] == ':') {
                    out_buf_ += f[i].substr(5);
                    break;
                }
        }
        out_buf_ += '\n';
        return true;
    }

public:
    PafTagsStream(std::shared_ptr<arrow::io::InputStream> inner, std::vector<std::string> tags)
        : inner_(inner), lr_(inner), tags_(std::move(tags)) {}
    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("PafTagsStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* buf) override {
        uint8_t* p = static_cast<uint8_t*>(buf);
        int64_t total = 0;
        while (n > 0) {
            if (out_pos_ >= out_buf_.size()) {
                if (inner_done_ || !refill()) break;
            }
            int64_t avail = (int64_t)(out_buf_.size() - out_pos_);
            int64_t take  = std::min(n, avail);
            std::memcpy(p, out_buf_.data() + out_pos_, (size_t)take);
            p += take; out_pos_ += (size_t)take; n -= take; total += take;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};
class CollapseWhitespaceStream : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> inner_;
    LineReader   lr_;
    std::string  out_buf_;
    size_t       out_pos_    = 0;
    bool         inner_done_ = false;

    bool refill() {
        out_buf_.clear(); out_pos_ = 0;
        std::string line;
        while (out_buf_.empty()) {
            bool ok = lr_.read_line(&line);
            if (!ok && line.empty()) { inner_done_ = true; return false; }
            if (!ok) inner_done_ = true;
            bool gap = false;
            for (char c : line) {
                if (c == ' ' || c == '\t') { gap = !out_buf_.empty(); continue; }
                if (gap) { out_buf_ += ' '; gap = false; }
                out_buf_ += c;
            }
            if (out_buf_.empty() && inner_done_) return false;
        }
        out_buf_ += '\n';
        return true;
    }

public:
    explicit CollapseWhitespaceStream(std::shared_ptr<arrow::io::InputStream> inner)
        : inner_(inner), lr_(inner) {}

    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("CollapseWhitespaceStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* buf) override {
        uint8_t* p = static_cast<uint8_t*>(buf);
        int64_t total = 0;
        while (n > 0) {
            if (out_pos_ >= out_buf_.size()) {
                if (inner_done_ || !refill()) break;
            }
            int64_t avail = (int64_t)(out_buf_.size() - out_pos_);
            int64_t take  = std::min(n, avail);
            std::memcpy(p, out_buf_.data() + out_pos_, (size_t)take);
            p += take; out_pos_ += (size_t)take; n -= take; total += take;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};
// ── Delimited source (CSV / TSV / BED / VCF / GFF3+GTF / SAM, plain or gzip) ──



// Wrap a single RecordBatch column slice as a single-chunk Table.
std::shared_ptr<arrow::Table> batch_slice_to_table(
    const arrow::RecordBatch& batch,
    const std::vector<int>& col_indices,
    const std::shared_ptr<arrow::Schema>& full_schema)
{
    std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
    arrow::FieldVector fields;
    for (int ci : col_indices) {
        cols.push_back(std::make_shared<arrow::ChunkedArray>(
            arrow::ArrayVector{batch.column(ci)}));
        fields.push_back(full_schema->field(ci));
    }
    return arrow::Table::Make(arrow::schema(fields), cols, batch.num_rows());
}



// Block size for Arrow's streaming CSV / JSON readers: 16 MiB, or
// VV_CSV_BLOCK_MB. A record longer than a block fails with "straddling object
// straddles two block boundaries"; opening retries with larger blocks
// (csv_block_override), and a failure later in the stream names the setting.
static thread_local int64_t csv_block_override = 0;
static std::atomic<int64_t> g_csv_parse_block{0};   // the small block in use, 0 = none
// VV_CSV_BLOCK_MB given, or the open retrying with larger blocks for a
// record longer than the default one (csv_block_override above 16 MiB).
static bool csv_block_set_by_user() {
    const char* e = std::getenv("VV_CSV_BLOCK_MB");
    return (e && std::atoll(e) > 0) || csv_block_override > ((int64_t)16 << 20);
}
int64_t csv_parse_block_bytes() {
    const int64_t b = g_csv_parse_block.load();
    return b > 0 ? b : csv_block_bytes();
}
int64_t csv_block_bytes() {
    if (csv_block_override > 0) return csv_block_override;
    static const int64_t env = [] {
        if (const char* e = std::getenv("VV_CSV_BLOCK_MB")) {
            long long mb = std::atoll(e);
            if (mb > 0) return (int64_t)mb << 20;
        }
        return (int64_t)16 << 20;
    }();
    return env;
}


// True for a leading-zero integer token like "007" / "00" / "012" — a code or
// ID where the zeros are meaningful. "0", "10", "0.5" and "" are NOT flagged, so
// ordinary numeric data is never forced to string. Used to keep such columns as
// utf8 instead of letting Arrow's CSV inference drop the zeros ("007" -> 7).
static bool is_leading_zero_int(const std::string& s) {
    if (s.size() < 2 || s[0] != '0') return false;
    for (unsigned char c : s) if (!std::isdigit(c)) return false;
    return true;
}

// True if `s` is a plain decimal / scientific number token (digits, sign, dot,
// e/E only) that strtod fully consumes — rejects the word-like / hex forms strtod
// also accepts (nan, inf, 0x…). Blanks around it do not count, as in Arrow's
// conversion (a Kraken report pads its percentages). Shared by the headerless-CSV heuristic and the
// leading-zero pre-scan so both agree on whether row 0 is a header.
static bool looks_like_plain_number(const std::string& padded) {
    const size_t b = padded.find_first_not_of(' ');
    if (b == std::string::npos) return false;
    const std::string s = padded.substr(b, padded.find_last_not_of(' ') + 1 - b);
    for (unsigned char c : s)
        if (!std::isdigit(c) && c != '+' && c != '-' &&
            c != '.' && c != 'e' && c != 'E')
            return false;
    char* ep; std::strtod(s.c_str(), &ep);
    return *ep == '\0';
}

// The boolean spellings Arrow's CSV type inference accepts. Used by header
// detection: a value like this in a column Arrow inferred as bool is a datum,
// not a column label.
static bool is_bool_token(const std::string& s) {
    return s == "true" || s == "false" || s == "TRUE" ||
           s == "FALSE" || s == "True" || s == "False";
}

// Split one delimited line into fields, honouring Arrow's default CSV quoting: a
// field that starts with '"' is quoted until the next unescaped '"', a doubled
// '""' inside is a literal quote, and the delimiter is literal inside quotes.
// So a quoted field containing the delimiter doesn't shift column positions.
void split_delimited_line(const std::string& line, char delim,
                          std::vector<std::string>* out) {
    out->clear();
    std::string field;
    size_t i = 0, n = line.size();
    while (i < n) {
        field.clear();
        if (line[i] == '"') {                 // quoted field
            ++i;
            while (i < n) {
                if (line[i] == '"') {
                    if (i + 1 < n && line[i + 1] == '"') { field += '"'; i += 2; }
                    else { ++i; break; }       // closing quote
                } else field += line[i++];
            }
            while (i < n && line[i] != delim) ++i;   // skip to delimiter
        } else {
            while (i < n && line[i] != delim) field += line[i++];
        }
        out->push_back(field);
        if (i < n && line[i] == delim) {
            ++i;
            if (i == n) out->push_back("");   // trailing delimiter → empty field
        }
    }
}

// Columns (bit per index) of `buf`'s lines, up to `end`, that hold an integer
// written with leading zeros ("007"), which is an identifier, not a number.
// `skip_first`: line 1 is the header.
static std::vector<char> leading_zero_fields(const std::string& buf, size_t end, char delim, bool quoting,
                                             bool skip_first, int columns) {
    std::vector<char> found((size_t)std::max(0, columns), 0);
    const char* p = buf.data();
    size_t begin = 0;
    if (skip_first) begin = std::min(end, buf.find('\n'));
    std::vector<std::string> fields;
    size_t line = 0;                              // start of the line last looked at
    auto starts_field = [&](char c) { return c == delim || c == '\n' || (quoting && c == '"'); };
    for (size_t block = begin; block < end; block += 4096) {
        const size_t stop = std::min(end, block + 4096);
        // "0" and a digit after a separator, anywhere in the block? (A plain
        // loop over bytes, which the compiler vectorises.)
        unsigned char hit = 0;
        for (size_t i = std::max<size_t>(block, 1); i + 1 < stop + (stop < end ? 1 : 0); ++i)
            hit |= (unsigned char)((p[i] == '0') & ((unsigned char)(p[i + 1] - '0') < 10) &
                                   ((p[i - 1] == delim) | (p[i - 1] == '\n') | (p[i - 1] == '"')));
        if (!hit && block != 0) continue;
        for (size_t i = block; i < stop; ++i) {
            if (p[i] != '0' || (i > 0 && !starts_field(p[i - 1])) || (i == 0 && skip_first)) continue;
            size_t e = i;
            while (e < end && p[e] >= '0' && p[e] <= '9') ++e;
            if (e - i < 2) continue;
            if (e < end && p[e] != delim && p[e] != '\n' && p[e] != '\r' && !(quoting && p[e] == '"')) continue;
            const size_t nl = i == 0 ? std::string::npos : buf.rfind('\n', i - 1);
            line = nl == std::string::npos ? 0 : nl + 1;
            size_t col = 0;
            if (quoting && std::memchr(p + line, '"', i - line)) {
                split_delimited_line(buf.substr(line, e - line), delim, &fields);
                col = fields.empty() ? 0 : fields.size() - 1;
            } else {
                col = (size_t)std::count(p + line, p + i, delim);
            }
            if (col < found.size()) found[col] = 1;
        }
    }
    return found;
}

// The type of a column of integers of which some do not fit int64 (Arrow
// reads those as doubles, losing digits): uint64 if all fit that, else text.
// Null when a value is not a plain integer.
static std::shared_ptr<arrow::DataType> wide_integer_type(const std::string& buf, size_t end, char delim,
                                                          bool skip_first, int column) {
    size_t at = skip_first ? std::min(end, buf.find('\n')) + 1 : 0;
    std::string line;
    std::vector<std::string> fields;
    bool wide = false, wider = false, negative = false;
    while (at < end) {
        const size_t nl = std::min(end, buf.find('\n', at));
        line.assign(buf, at, nl - at);
        at = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        split_delimited_line(line, delim, &fields);
        if ((size_t)column >= fields.size() || fields[(size_t)column].empty()) continue;
        const std::string& f = fields[(size_t)column];
        if (f == "NA" || f == "null" || f == "NULL" || f == "N/A" || f == "nan" || f == "NaN") continue;
        uint64_t v = 0;
        const bool minus = f[0] == '-';
        negative = negative || minus;
        const auto r = std::from_chars(f.data() + (minus ? 1 : 0), f.data() + f.size(), v);
        if (r.ptr != f.data() + f.size()) return nullptr;
        if (r.ec == std::errc::result_out_of_range) wider = true;
        else if (v > (uint64_t)INT64_MAX) wide = true;
    }
    if (wider || (wide && negative)) return arrow::utf8();
    return wide ? arrow::uint64() : nullptr;
}

// Whether a column of doubles holds a whole number past int64.
static bool past_int64(const arrow::Array& a) {
    if (a.type_id() != arrow::Type::DOUBLE) return false;
    const auto& d = static_cast<const arrow::DoubleArray&>(a);
    for (int64_t i = 0; i < d.length(); ++i)
        if (!d.IsNull(i) && d.Value(i) >= 9223372036854775807.0 && std::isfinite(d.Value(i))) return true;
    return false;
}

// The first bytes of the pipe being opened, for the looks at a file's first
// lines that happen before the read (open_stream): a pipe opens only once.
static thread_local const std::string* t_pipe_head = nullptr;

// From a sample of delimited data lines + column names, return the names of
// columns that contain a leading-zero integer value (so they should be read as
// utf8, not inferred numeric). Lines are tokenised quote-aware; a column is
// flagged if any sampled value is is_leading_zero_int().
std::vector<std::string>
leading_zero_columns(const std::vector<std::string>& sample_lines, char delim,
              const std::vector<std::string>& col_names) {
    std::vector<char> flagged(col_names.size(), 0);
    std::vector<std::string> fields;
    for (const auto& line : sample_lines) {
        split_delimited_line(line, delim, &fields);
        for (size_t c = 0; c < fields.size() && c < flagged.size(); ++c)
            if (!flagged[c] && is_leading_zero_int(fields[c])) flagged[c] = 1;
    }
    std::vector<std::string> out;
    for (size_t c = 0; c < col_names.size(); ++c)
        if (flagged[c]) out.push_back(col_names[c]);
    return out;
}

class DelimitedSource : public TabularSource {
    // Name given to R's unnamed leading index / row-names column (see
    // detect_rstyle_index_header).
    static constexpr const char* kRowIndexColName = "index";

    std::string                           path_;
    char                                  delimiter_;
    DelimKind                             kind_;
    TsvDialect                            dialect_ = TsvDialect::None;
    std::vector<std::string>              paf_tags_;     // --tags on a PAF
    std::vector<char>                     paf_tag_types_; // SAM type of each (i f A Z …)
    std::shared_ptr<arrow::Schema>        schema_;
    std::vector<std::string>              preamble_lines_;
    int                                   bed_level_ = 3; // detected BED standard cols (3..9)
    BedVariant                            bed_variant_ = BedVariant::None;
    int                                   mpileup_samples_ = 0; // samtools mpileup samples (>=1)
    // MatrixMarket (DelimKind::Mtx): banner field (integer / real / pattern) and
    // the size line. Entries are checked against these as they stream.
    std::string                           mtx_field_;
    int64_t                               mtx_rows_ = 0, mtx_cols_ = 0, mtx_nnz_ = 0;
    HeaderMode                            header_mode_ = HeaderMode::Auto; // -d/--header
    bool                                  auto_headerless_ = false; // Auto-detected: row 0 is data
    std::string                           format_note_;   // extra footer text (e.g. 10x sidecar)

    mutable BatchWindow                   batches_;
    mutable bool                          all_read_    = false;
    // True when the data stream was replaced by a tabix iterator for -r.
    bool                                  region_applied_ = false;
    bool vcf_sites_only_ = false;  // VCF lines cut after INFO (no sample column read)
    std::string on_bad_row_;       // --on-bad-row: "skip" / "null" (FieldCountStream), else stop
    std::shared_ptr<BadRowLog> bad_log_;   // what skip / null did
    std::string bad_rows_path_;            // --bad-rows
    int  parse_threads_  = 1;      // > 1: a full scan, parsed in parallel
    int64_t preview_rows_ = 0;     // > 0: the run shows that many rows from the top and exits
    int  cut_fields_     = 0;      // > 0: make_reader cuts lines to that many fields
    ColumnNeed need_;              // the columns the run uses (CSV / TSV; see make_reader)
    std::shared_ptr<arrow::Schema> full_schema_;   // every column, when only some are converted
    // Text that was not UTF-8 was read as Windows-1252.
    std::shared_ptr<Utf8State> utf8_ = std::make_shared<Utf8State>();
    bool reread_headerless_ = false;
    // Column types the format fixes, by the reader's names (PLINK tables).
    std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> pinned_;
    std::vector<std::string> late_double_;
    bool no_header_ = false;       // known before the read: the first line of a pipe is data
    mutable arrow::Status                 read_status_;   // sticky stream error
    // --types (plain CSV / TSV): the named columns' types, keyed by the
    // reader's names, and the type of every other column (`*`, else inferred).
    std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> user_types_;
    std::vector<std::string>              user_type_names_;   // as given, for checking
    std::shared_ptr<arrow::DataType>      user_default_;
    bool                                  took_types_ = false;

    std::string set_user_types(const std::vector<std::pair<std::string, std::string>>& spec,
                               DelimKind kind) {
        if (spec.empty()) return "";
        if ((kind != DelimKind::CSV && kind != DelimKind::TSV) || dialect_ != TsvDialect::None)
            return "--types applies to CSV / TSV input";
        for (const auto& [name, type] : spec) {
            auto t = type == "int" ? arrow::int64() : type == "float" ? arrow::float64()
                                                                      : arrow::utf8();
            if (name == "*") { user_default_ = t; continue; }
            user_types_.push_back({name, t});
            user_type_names_.push_back(name);
            // R write.csv()'s unnamed index column is shown as `index`.
            if (name == kRowIndexColName) user_types_.push_back({"", t});
        }
        took_types_ = true;
        return "";
    }
    // "" when every column --types names exists (by the names shown), once,
    // among `names` (the reader's, with R's unnamed index column as `index`).
    std::string check_user_types(const std::vector<std::string>& names) const {
        for (const auto& want : user_type_names_) {
            const auto n = std::count(names.begin(), names.end(), want);
            if (n == 1) continue;
            if (n > 1) return "--types: " + std::to_string(n) + " columns are named '" + want + "'";
            std::string list;
            for (size_t i = 0; i < names.size() && i < 12; ++i)
                list += (i ? ", " : "") + names[i];
            if (names.size() > 12) list += ", …";
            return "--types: no column '" + want + "' (columns: " + list + ")";
        }
        return "";
    }

    mutable std::shared_ptr<arrow::RecordBatchReader> reader_;
    std::shared_ptr<ReadGate>             gate_;   // stops reader_'s read-ahead on close

    arrow::Status advance() const {
        if (all_read_) return arrow::Status::OK();
        std::shared_ptr<arrow::RecordBatch> batch;
        arrow::Status st = reader_->ReadNext(&batch);
        if (!st.ok()) {
            // A malformed row (bad column count, encoding, …) anywhere past the
            // first block surfaces here. Record it stickily and stop: callers
            // that ignore advance()'s result (ensure()) must not spin forever,
            // and the CLI can report the truncation and exit non-zero instead
            // of silently emitting a partial result with status 0.
            read_status_ = with_line(st);
            all_read_ = true;
            return read_status_;
        }
        if (!batch) {
            all_read_ = true;
            if (kind_ == DelimKind::Mtx && batches_.rows() != mtx_nnz_) {
                read_status_ = arrow::Status::Invalid(
                    "MatrixMarket size line declares ", mtx_nnz_,
                    " entries, but the file holds ", batches_.rows());
                return read_status_;
            }
            return arrow::Status::OK();
        }
        if (kind_ == DelimKind::Mtx) {
            auto shifted = mtx_to_zero_based(batch);
            if (!shifted.ok()) {
                read_status_ = shifted.status();
                all_read_ = true;
                return read_status_;
            }
            batch = *shifted;
        }
        batches_.push(std::move(batch));
        return arrow::Status::OK();
    }

    // MatrixMarket indices are 1-based; present them 0-based (like scipy.io.mmread)
    // and reject any entry outside the declared shape rather than show it.
    arrow::Result<std::shared_ptr<arrow::RecordBatch>>
    mtx_to_zero_based(const std::shared_ptr<arrow::RecordBatch>& b) const {
        std::vector<std::shared_ptr<arrow::Array>> cols = b->columns();
        const int64_t limit[2] = {mtx_rows_, mtx_cols_};
        const char* axis[2] = {"row", "col"};
        for (int c = 0; c < 2; ++c) {
            if (cols[(size_t)c]->type_id() != arrow::Type::INT64)
                return arrow::Status::Invalid("MatrixMarket ", axis[c],
                                              " index is not an integer");
            const auto& in = static_cast<const arrow::Int64Array&>(*cols[(size_t)c]);
            arrow::Int64Builder bld;
            ARROW_RETURN_NOT_OK(bld.Reserve(in.length()));
            for (int64_t i = 0; i < in.length(); ++i) {
                int64_t v = in.IsNull(i) ? 0 : in.Value(i);
                if (v < 1 || v > limit[c])
                    return arrow::Status::Invalid(
                        "MatrixMarket entry ", batches_.rows() + i + 1, ": ", axis[c],
                        " index ", in.IsNull(i) ? std::string("missing") : std::to_string(v),
                        " is outside 1..", limit[c]);
                bld.UnsafeAppend(v - 1);
            }
            ARROW_RETURN_NOT_OK(bld.Finish(&cols[(size_t)c]));
        }
        return arrow::RecordBatch::Make(b->schema(), b->num_rows(), cols);
    }

    // Open the file as a (possibly decompressed) InputStream.
    static std::string open_stream(const std::string& path, bool is_gz,
                                    std::shared_ptr<arrow::io::RandomAccessFile>*  raw_out,
                                    std::shared_ptr<arrow::io::InputStream>*   input_out,
                                    std::shared_ptr<Utf8State> utf8 = nullptr) {
        if (t_pipe_head) {
            *input_out = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(*t_pipe_head));
            return "";
        }
        auto maybe_raw = open_input_file(path);
        if (!maybe_raw.ok())
            return "Cannot open '" + path + "': " + maybe_raw.status().ToString();
        auto raw = maybe_raw.ValueOrDie();
        std::shared_ptr<arrow::io::InputStream> input = raw;
        // The first bytes say whether and how it is compressed, not the name:
        // bgzip leaves a file called x.gff, a download drops the .gz.
        if (const StreamCodec codec = sniff_file_codec(raw); is_gz || codec != StreamCodec::None) {
            if (auto e = decode_stream(codec, raw, &input); !e.empty())
                return "'" + path + "': " + e;
        }
        if (auto e = decode_utf16(&input); !e.empty()) return "'" + path + "': " + e;
        *raw_out   = raw;
        *input_out = std::make_shared<Utf8InputStream>(std::move(input), std::move(utf8));
        return "";
    }

    // The columns `need` uses, by name in `typed`'s order (ConvertOptions::
    // include_columns); empty = every column: a name that is not exactly one
    // column, an unnamed or repeated column, a filter that does not parse
    // (its error is reported later, against the whole file), or all of them.
    static std::vector<std::string> project_columns(const ColumnNeed& need, const arrow::Schema& typed) {
        if (!need.active || typed.num_fields() == 0) return {};
        std::unordered_map<std::string, int> seen;
        for (const auto& f : typed.fields())
            if (f->name().empty() || ++seen[f->name()] > 1) return {};
        std::set<int> keep;
        for (const auto& n : need.names) {
            const int i = typed.GetFieldIndex(n);
            if (i < 0) return {};
            keep.insert(i);
        }
        if (!need.filter.empty()) {
            FilterExpr fx;
            std::string err;
            if (!parse_filter_expr(need.filter, typed, &fx, &err)) return {};
            for (int c : union_with_filter({}, fx)) keep.insert(c);
        }
        if (keep.empty() && need.any_one) keep.insert(0);
        if (keep.empty() || (int)keep.size() == typed.num_fields()) return {};
        std::vector<std::string> out;
        for (int i : keep) out.push_back(typed.field(i)->name());
        if (const char* d = std::getenv("VV_DEBUG_PROJECTION"); d && *d && *d != '0') {
            std::string list;
            for (const auto& n : out) list += (list.empty() ? "" : ",") + n;
            std::fprintf(stderr, "vv: converting %zu of %d columns: %s\n", out.size(), typed.num_fields(),
                         list.c_str());
        }
        return out;
    }

    // How make_reader reads a stream.
    struct ReaderOptions {
        char delim   = '\t';
        bool quoting = false;
        bool autogen_names = false;                    // f0, f1, …: no header, no names given
        std::vector<std::string> col_names;            // empty: the first line is the header
        std::vector<std::string> force_string;         // text whatever they look like (leading zeros)
        bool strings_nullable = false;                 // an unquoted NA / empty text cell is null
        std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> column_types;
        std::vector<std::string> extra_nulls;          // VCF's "."
        int  parse_threads = 1;                        // > 1: a full scan, parsed in parallel
        int  cut_to_fields = 0;                        // > 0: lines are cut to that many fields
        int64_t preview_rows = 0;                      // > 0: only that many rows are wanted
        const ColumnNeed* need = nullptr;              // convert only the columns it uses
        std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> user_types;  // --types
        std::shared_ptr<arrow::DataType> default_type;                                     // --types '*:T'
        bool bed_notes = false;                        // drop #, track and browser lines anywhere
        std::shared_ptr<Utf8State> utf8;               // of the stream, if it is a Utf8InputStream
        int exact_from = -1;                           // columns from this one on: 007 is text, not 7;
                                                       // integers past int64 are uint64 or text
        std::vector<std::string> late_double;          // reals by the format, whatever the sample holds
    };

    // Create a reader from an already-open stream. With `need`, only the
    // columns it uses are converted once the types are known (the reader's
    // schema is then those); `full_out` gets every column's name and type.
    static arrow::Result<std::shared_ptr<arrow::RecordBatchReader>>
    make_reader(std::shared_ptr<arrow::io::InputStream> input, const ReaderOptions& o,
                std::shared_ptr<ReadGate>* gate_out, std::shared_ptr<arrow::Schema>* full_out) {
        if (gate_out) {
            *gate_out = std::make_shared<ReadGate>();
            input = std::make_shared<GatedInputStream>(std::move(input), *gate_out);
        }
        auto ropts = arrow::csv::ReadOptions::Defaults();
        // Arrow infers column types from the first block and parses blocks one
        // after another (use_threads overlaps reading only). The first block is
        // csv_block_bytes() (16 MiB): types come from that much data. Every
        // later block of that size costs memory for no speed, so see below.
        ropts.block_size  = (int32_t)std::min<int64_t>(csv_block_bytes(), INT32_MAX);
        ropts.use_threads = true;
        if (!o.col_names.empty())
            ropts.column_names = o.col_names;
        else
            ropts.autogenerate_column_names = o.autogen_names;
        auto popts = arrow::csv::ParseOptions::Defaults();
        popts.delimiter = o.delim;
        popts.quoting = o.quoting;
        // Arrow cuts its blocks at any newline unless told that values may
        // hold one.
        popts.newlines_in_values = o.quoting;
        auto copts = arrow::csv::ConvertOptions::Defaults();
        // Missing values in string columns. Arrow only nulls a string cell when
        // strings_can_be_null is set; otherwise a bare NA / NULL / empty field
        // is kept as that literal text. R (and pandas) write a missing value as
        // an unquoted token and quote a genuine string, so honour that: an
        // *unquoted* null token (NA, NULL, NaN, empty, …) becomes null while a
        // *quoted* one ("NA") stays the literal string — a column whose real
        // value is "NA" (e.g. Namibia's country code) survives as long as it is
        // quoted. Only for user CSV/TSV; the fixed-schema genomics formats
        // (BED/VCF/GFF/SAM/PAF) keep their own missing conventions.
        if (o.strings_nullable) {
            copts.strings_can_be_null        = true;
            copts.quoted_strings_can_be_null = false;
        }
        // Force the detected leading-zero-ID columns to utf8 so inference can't
        // drop the zeros ("007" -> 7). Keyed by name (Arrow has no by-index
        // override); a no-op for a column Arrow would have made string anyway.
        for (const auto& ct : o.column_types) copts.column_types[ct.first] = ct.second;
        for (const auto& name : o.force_string)
            copts.column_types[name] = arrow::utf8();
        // --types wins over everything above.
        for (const auto& ut : o.user_types) copts.column_types[ut.first] = ut.second;
        // `--types '*:T'`: every column not typed above, once the names are
        // known (from the type probe below, else from a peek at the head).
        bool default_done = !o.default_type;
        auto type_the_rest = [&](const arrow::Schema& names) {
            for (const auto& f : names.fields())
                if (!copts.column_types.count(f->name())) copts.column_types[f->name()] = o.default_type;
            default_done = true;
        };
        // Extra missing-value tokens (VCF's "."). They null numeric columns
        // only, unless o.strings_nullable: a string column keeps the literal.
        for (const auto& n : o.extra_nulls) copts.null_values.push_back(n);

        // Types from 16 MiB, parsed in small blocks: the first csv_block_bytes()
        // of the stream are read into memory; a reader over them (cut at their
        // last newline) gives the types today's first block gives, and every
        // column is pinned to its type. The stream (that buffer first) is then
        // parsed in blocks of 16 x its longest line in the sample, at least
        // 2 MiB (more for a wide table) and at most the sample: a record longer than the block later
        // fails ("straddling object"), so the block keeps a margin over the
        // lines seen. A column whose type is already fixed (VCF) needs no such
        // parse. Only at the default size: VV_CSV_BLOCK_MB (and the retry for
        // a long first record) mean one block size throughout, and
        // VV_CSV_NO_SMALL_BLOCKS=1 keeps it.
        const int64_t sample = ropts.block_size;
        const char* nosmall = std::getenv("VV_CSV_NO_SMALL_BLOCKS");
        if (sample > (2 << 20) && !csv_block_set_by_user() &&
            !(nosmall && *nosmall && *nosmall != '0')) {
            bool pinned = !o.col_names.empty();       // every type is known: the sample only gives line lengths
            for (const auto& n : o.col_names) pinned = pinned && copts.column_types.count(n);
            std::string buf;
            bool enough = false;                      // a preview's rows are in, and no type depends on more
            const int64_t step = o.preview_rows > 0 && pinned ? 1 << 20 : 4 << 20;
            while ((int64_t)buf.size() < sample && !enough) {
                ARROW_ASSIGN_OR_RAISE(auto b, input->Read(std::min<int64_t>(step, sample - (int64_t)buf.size())));
                if (b->size() == 0) break;
                buf.append(reinterpret_cast<const char*>(b->data()), (size_t)b->size());
                enough = o.preview_rows > 0 && pinned && (int64_t)buf.size() >= (2 << 20) &&
                         std::count(buf.begin(), buf.end(), '\n') > o.preview_rows;
            }
            const bool eof = !enough && (int64_t)buf.size() < sample;
            if (o.bed_notes) drop_bed_notes(&buf, eof);
            RecordScan rs = scan_records(buf, o.delim, o.quoting);
            if (rs.last_end == std::string::npos) rs.last_end = buf.rfind('\n');
            const size_t cut = eof ? buf.size() : rs.last_end;
            if (cut != std::string::npos && cut > 0) {
                const size_t longest = rs.longest;
                // A block of a wide table holds few rows, and a batch of 2,500
                // columns costs as much for 200 rows as for 500. The viewers wait
                // for the first block before they show anything: no larger ones.
                const size_t line_end = std::min(buf.find('\n'), buf.size());
                const int64_t columns = 1 + std::count(buf.begin(), buf.begin() + (ptrdiff_t)line_end, o.delim);
                const int64_t wide = o.parse_threads > 1 || stream_is_forward_only() ? 2048 * columns : 0;
                int64_t small = std::clamp<int64_t>(std::max<int64_t>(16 * (int64_t)longest, wide) + 1,
                                                    2 << 20, sample);
                // A preview parses one block, whatever its rows take of it: make
                // it hold those rows and few more. A file that ended within the
                // sample keeps its blocks, and with them the row count shown.
                if (o.preview_rows > 0 && !eof && o.preview_rows < sample / (int64_t)(longest + 1))
                    small = std::min(small, std::max<int64_t>(std::max<int64_t>(16, o.preview_rows + 2) *
                                                                  (int64_t)(longest + 1), 256 << 10));
                std::shared_ptr<arrow::Schema> typed;     // every column's name and type
                if (small < sample && !pinned) {
                    auto probe_in = std::make_shared<arrow::io::BufferReader>(
                        arrow::Buffer::FromString(buf.substr(0, eof ? buf.size() : cut + 1)));
                    auto probe = arrow::csv::StreamingReader::Make(arrow::io::default_io_context(),
                                                                   probe_in, ropts, popts, copts);
                    // Types are pinned by name: a header naming two columns
                    // alike would give both the type of one of them. Such a
                    // file is read in one-size blocks, as before.
                    bool repeated = false;
                    if (probe.ok()) {
                        std::set<std::string> names;
                        for (const auto& f : (*probe)->schema()->fields())
                            repeated = repeated || !names.insert(f->name()).second;
                    }
                    if (probe.ok() && o.default_type) type_the_rest(*(*probe)->schema());
                    if (probe.ok() && !repeated) {
                        auto fields = (*probe)->schema()->fields();
                        const bool header = o.col_names.empty() && !o.autogen_names;
                        const size_t end = eof ? buf.size() : cut + 1;
                        std::vector<char> zeros;
                        std::shared_ptr<arrow::RecordBatch> first;
                        if (o.exact_from >= 0) {
                            zeros = leading_zero_fields(buf, end, o.delim, o.quoting, header, (int)fields.size());
                            if (!(*probe)->ReadNext(&first).ok()) first.reset();
                        }
                        for (size_t c = 0; c < fields.size(); ++c) {
                            auto& f = fields[c];
                            if (copts.column_types.count(f->name())) continue;
                            const auto id = f->type()->id();
                            const bool exact = o.exact_from >= 0 && (int)c >= o.exact_from;
                            if (exact && zeros[c] && (id == arrow::Type::INT64 || id == arrow::Type::DOUBLE)) {
                                f = f->WithType(arrow::utf8());
                            } else if (exact && id == arrow::Type::DOUBLE && first &&
                                       past_int64(*first->column((int)c))) {
                                if (auto t = wide_integer_type(buf, end, o.delim, header, (int)c))
                                    f = f->WithType(t);
                            } else if (!eof && (id == arrow::Type::INT64 || id == arrow::Type::DOUBLE) &&
                                       std::count(o.late_double.begin(), o.late_double.end(), f->name())) {
                                f = f->WithType(arrow::float64());
                                if (!std::count(copts.null_values.begin(), copts.null_values.end(), "."))
                                    copts.null_values.push_back(".");
                            }
                            copts.column_types[f->name()] = f->type();
                        }
                        ropts.block_size = (int32_t)small;
                        g_csv_parse_block = small;
                        typed = arrow::schema(std::move(fields));
                    }
                } else if (small < sample) {
                    ropts.block_size = (int32_t)small;
                    g_csv_parse_block = small;
                    if (pinned) {
                        arrow::FieldVector fv;
                        for (const auto& n : o.col_names) fv.push_back(arrow::field(n, copts.column_types[n]));
                        typed = arrow::schema(fv);
                    }
                }
                if (typed) {
                    if (full_out) *full_out = typed;
                    if (o.need) copts.include_columns = project_columns(*o.need, *typed);
                }
                // A full scan with several threads: parse blocks in parallel,
                // every type known. The header row (CSV / TSV: names not given
                // nor generated) is in the first block.
                if (typed && o.parse_threads > 1 && !eof) {
                    input = std::make_shared<PrependInputStream>(std::move(buf), std::move(input));
                    const bool header = o.col_names.empty() && !o.autogen_names;
                    // The parse types: `typed` holds the probe's inferred ones,
                    // copts every pinned one (--types '*' included).
                    arrow::FieldVector pinned_fields;
                    for (const auto& f : typed->fields()) {
                        auto it = copts.column_types.find(f->name());
                        pinned_fields.push_back(it == copts.column_types.end() ? f : f->WithType(it->second));
                    }
                    return std::shared_ptr<arrow::RecordBatchReader>(std::make_shared<ParallelCsvReader>(
                        std::move(input), arrow::schema(std::move(pinned_fields)), ropts, popts, copts,
                        small, o.parse_threads, header, o.cut_to_fields, rs.quoted_newline, o.bed_notes, o.utf8));
                }
            }
            input = std::make_shared<PrependInputStream>(std::move(buf), std::move(input));
        }
        if (!default_done) {
            // No probe ran (one block size throughout): the names come from a
            // reader over the head of the stream, which is then put back.
            std::string head;
            while (head.size() < ((size_t)1 << 20)) {
                ARROW_ASSIGN_OR_RAISE(auto b, input->Read(1 << 20));
                if (b->size() == 0) break;
                head.append(reinterpret_cast<const char*>(b->data()), (size_t)b->size());
            }
            const size_t nl = head.rfind('\n');
            auto peek_in = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(
                head.substr(0, nl == std::string::npos ? head.size() : nl + 1)));
            auto peek = arrow::csv::StreamingReader::Make(arrow::io::default_io_context(),
                                                          peek_in, ropts, popts, copts);
            if (peek.ok()) type_the_rest(*(*peek)->schema());
            input = std::make_shared<PrependInputStream>(std::move(head), std::move(input));
        }
        if (o.bed_notes) input = std::make_shared<BedNotesStream>(std::move(input));
        // Lines to cut and no parallel parse to do it: cut them in the stream.
        if (o.cut_to_fields > 0)
            input = std::make_shared<TruncateFieldsStream>(std::move(input), o.cut_to_fields);
        ARROW_ASSIGN_OR_RAISE(auto rd, arrow::csv::StreamingReader::Make(
            arrow::io::default_io_context(), input, ropts, popts, copts));
        return std::shared_ptr<arrow::RecordBatchReader>(std::move(rd));
    }

    // Re-read a small sample of the file and return the names of columns that
    // hold a leading-zero integer (so they can be forced to utf8 — Arrow's CSV
    // inference would otherwise turn "007" into 7). Mirrors the primary reader's
    // naming so the forced-string names line up: a `#`-header supplies the names
    // (header_names), otherwise the first non-comment line is the header. The
    // leading-zero scan reads the data lines after it. Best-effort: {} on any
    // I/O / open problem; column_types entries that don't match are simply
    // ignored by Arrow, never an error.
    static std::vector<std::string>
    detect_leading_zero_columns(const std::string& path, bool is_gz, char delim,
                                const std::vector<std::string>& header_names,
                                bool headerless = false) {
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream>  input;
        if (!open_stream(path, is_gz, &raw, &input).empty()) return {};
        LineReader lr(input);
        std::vector<std::string> names = header_names;   // from a `#`-header, if any
        // Headerless mode: every data line (including the first) is data, and
        // columns are named f0, f1, … to match Arrow's autogenerate_column_names
        // so the forced-string set lines up with the retried reader's schema.
        bool have_names = !names.empty() || headerless;
        std::vector<std::string> sample;
        std::string line;
        const int kMaxData = 200;
        for (;;) {
            bool ok = lr.read_line(&line);
            if (!ok && line.empty()) break;              // true EOF
            if (!line.empty() && line[0] != '#') {       // skip blank + comment
                if (!have_names) {                       // first data line = header
                    split_delimited_line(line, delim, &names);
                    have_names = true;
                } else {
                    sample.push_back(line);
                    if ((int)sample.size() >= kMaxData) break;
                }
            }
            if (!ok) break;
        }
        if (headerless) {
            size_t ncols = 0;
            std::vector<std::string> f;
            for (const auto& s : sample) {
                split_delimited_line(s, delim, &f);
                ncols = std::max(ncols, f.size());
            }
            names.clear();
            for (size_t i = 0; i < ncols; ++i)
                names.push_back("f" + std::to_string(i));
        }
        if (names.empty()) return {};
        return leading_zero_columns(sample, delim, names);
    }

    // R's write.table(sep="\t") / write.csv() emit an index (row-names) column
    // with no matching header field, so the header row has exactly one fewer
    // field than every data row ("x\ty\tz" over "row1\t1\t2\t3"). Arrow's CSV
    // reader takes the short row as the column list and then rejects the wider
    // data rows ("Expected N columns, got N+1"), making the file unreadable.
    // Detect that shape by reading the header and the first data line: return
    // true when the header has one fewer field than the data (and at least one
    // field), so the caller can inject a name for the leading index column.
    // Best-effort: false on any I/O problem, EOF before two lines, or a header
    // that already matches the data width. (This only runs when no explicit
    // header was found, so a '#'-header or an already-empty leading name — R's
    // write.csv writes `""` there, which Arrow reads fine — never reaches here.)
    static bool detect_rstyle_index_header(const std::string& path, bool is_gz,
                                           char delim) {
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream>  input;
        if (!open_stream(path, is_gz, &raw, &input).empty()) return false;
        LineReader lr(input);
        std::string line;
        auto next_content_line = [&](std::string* dst) -> bool {
            for (;;) {
                bool ok = lr.read_line(&line);
                if (!ok && line.empty()) return false;   // true EOF
                if (!line.empty() && line[0] != '#') { *dst = line; return true; }
                if (!ok) return false;                   // EOF after only comments
            }
        };
        std::string header, data;
        if (!next_content_line(&header)) return false;
        if (!next_content_line(&data))   return false;
        std::vector<std::string> hf, df;
        split_delimited_line(header, delim, &hf);
        split_delimited_line(data,   delim, &df);
        return hf.size() >= 1 && df.size() == hf.size() + 1;
    }

public:
    static std::string open(const std::string& path, DelimKind kind,
                             std::unique_ptr<DelimitedSource>* out) {
        return open(path, kind, /*region=*/{}, out);
    }
    // The first line of `path` that does not start with "##" (decompressed
    // for .gz / .zst); "" when there is none or the file cannot be read.
    static std::string first_line_after_meta(const std::string& path) {
        const bool is_gz = has_compression_suffix(path);
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream>  input;
        if (!open_stream(path, is_gz, &raw, &input).empty()) return "";
        LineReader lr(input);
        std::string line;
        for (;;) {
            bool ok = lr.read_line(&line);
            if (line.rfind("##", 0) != 0) return line;
            if (!ok) return "";
        }
    }
    // The SAM type character of each tag in `tags`, from the first 1000 lines of
    // a PAF: 'f' where some hold i and some f, 'Z' for any other mix or none.
    static std::vector<char> paf_tag_types(const std::string& path,
                                           const std::vector<std::string>& tags) {
        std::vector<char> types(tags.size(), 0);
        const bool is_gz = has_compression_suffix(path);
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream>  input;
        if (open_stream(path, is_gz, &raw, &input).empty()) {
            LineReader lr(input);
            std::string line;
            for (int n = 0; n < 1000 && (lr.read_line(&line) || !line.empty()); ++n) {
                for (size_t a = 0, k = 0;; ++k) {
                    size_t b = line.find('\t', a);
                    if (k >= 12) {
                        std::string_view f = std::string_view(line).substr(a, b == std::string::npos ? b : b - a);
                        for (size_t t = 0; t < tags.size(); ++t)
                            if (f.size() >= 5 && f.substr(0, 2) == tags[t] && f[2] == ':' && f[4] == ':' &&
                                types[t] != f[3]) {
                                const bool numbers = (types[t] == 'i' || types[t] == 'f') &&
                                                     (f[3] == 'i' || f[3] == 'f');
                                types[t] = !types[t] ? f[3] : numbers ? 'f' : 'Z';
                            }
                    }
                    if (b == std::string::npos) break;
                    a = b + 1;
                }
                line.clear();
            }
        }
        for (auto& t : types) if (!t) t = 'Z';
        return types;
    }
    // The first line of `path` (decompressed for .gz / .zst); "" if unreadable.
    static std::string first_line_after_meta_raw(const std::string& path) {
        const bool is_gz = has_compression_suffix(path);
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream>  input;
        if (!open_stream(path, is_gz, &raw, &input).empty()) return "";
        LineReader lr(input);
        std::string line;
        lr.read_line(&line);
        return line;
    }
    // Give the leading columns of a file read headerless their names (the
    // rest keep f<i>) and note in the footer what the file is.
    bool took_types() const { return took_types_; }
    void apply_column_names(const std::vector<std::string>& names, std::string note) {
        arrow::FieldVector fields = schema_->fields();
        for (size_t i = 0; i < fields.size() && i < names.size(); ++i)
            fields[i] = fields[i]->WithName(names[i]);
        schema_ = arrow::schema(fields);
        format_note_ = std::move(note);
    }
    // Open a delimited source from an already-built InputStream.
    // `path_label` is used for error messages and as the displayed file name
    // (typically "-" for stdin). `is_gz` controls whether the gzip-decompression
    // wrapper has *already* been applied — set to true so the seekability
    // checks behave like for `.gz` files.
    static std::string open_from_stream(
        std::shared_ptr<arrow::io::InputStream> input,
        const std::string& path_label, DelimKind kind, bool is_gz,
        const std::vector<Region>& region,
        std::unique_ptr<DelimitedSource>* out, char delim_override = 0,
        HeaderMode header_mode = HeaderMode::Auto, DelimitedHints hints = {}) {
        auto self = std::make_unique<DelimitedSource>();
        self->path_      = path_label;
        self->kind_      = kind;
        self->header_mode_ = header_mode;
        if (auto e = self->set_user_types(hints.col_types, kind); !e.empty()) return e;
        self->delimiter_ = delim_override ? delim_override
                                          : (kind == DelimKind::CSV ? ',' : kind == DelimKind::Mtx ? ' ' : '\t');
        if ((hints.on_bad_row == "skip" || hints.on_bad_row == "null") && kind != DelimKind::Mtx) {
            self->on_bad_row_ = hints.on_bad_row;
            self->bad_rows_path_ = hints.bad_rows_path;
            if (auto e = self->new_bad_log(); !e.empty()) return e;
        }
        input = std::make_shared<Utf8InputStream>(std::move(input), self->utf8_);
        // What a file's first lines are read for more than once (is line 1 a
        // header, R's row names) is answered from the first 1 MiB of a pipe.
        std::string head;
        bool eof = false;
        while (!eof && head.size() < ((size_t)1 << 20)) {
            auto b = input->Read((1 << 20) - (int64_t)head.size());
            if (!b.ok()) return b.status().ToString();
            eof = (*b)->size() == 0;
            head.append(reinterpret_cast<const char*>((*b)->data()), (size_t)(*b)->size());
        }
        const size_t nl = eof ? std::string::npos : head.rfind('\n');
        const std::string lines = nl == std::string::npos ? head : head.substr(0, nl + 1);
        struct Head {
            explicit Head(const std::string* h) { t_pipe_head = h; }
            ~Head() { t_pipe_head = nullptr; }
        } scope(&lines);
        if ((kind == DelimKind::CSV || kind == DelimKind::TSV) && header_mode != HeaderMode::On) {
            auto probe = std::make_unique<DelimitedSource>();
            probe->path_ = path_label;
            probe->kind_ = kind;
            probe->header_mode_ = header_mode;
            probe->delimiter_ = self->delimiter_;
            probe->user_types_ = self->user_types_;
            std::unique_ptr<DelimitedSource> seen;
            if (continue_open(std::move(probe), std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(lines)),
                              nullptr, is_gz, kind, {}, &seen).empty())
                self->no_header_ = seen->reread_headerless_;
        }
        input = std::make_shared<PrependInputStream>(std::move(head), std::move(input));
        return continue_open(std::move(self), std::move(input),
                             /*raw=*/nullptr, is_gz, kind, region, out);
    }
    // `delim_override` (non-zero) forces the input field separator, overriding
    // the kind's default (used by -d/--in-delimiter); pass kind CSV or TSV so
    // the CSV/TSV code paths — header auto-detect, leading-zero guard — apply.
    // `header_mode` overrides CSV/TSV header detection (On/Off) or leaves it Auto.
    // Open, retrying with 4x larger read blocks (up to 1 GiB) while the first
    // block cannot hold a whole record — a line longer than the block.
    static std::string open(const std::string& path, DelimKind kind,
                             const std::vector<Region>& region,
                             std::unique_ptr<DelimitedSource>* out,
                             char delim_override = 0,
                             HeaderMode header_mode = HeaderMode::Auto,
                             TsvDialect dialect = TsvDialect::None,
                             const std::vector<std::string>& paf_tags = {},
                             DelimitedHints hints = {}) {
        std::string err;
        for (int64_t block = csv_block_bytes();; block *= 4) {
            const int64_t saved = csv_block_override;
            csv_block_override = block;
            err = open_once(path, kind, region, out, delim_override, header_mode, dialect,
                            paf_tags, hints);
            csv_block_override = saved;
            if (err.find("straddling object") == std::string::npos || block >= ((int64_t)1 << 30))
                break;
            out->reset();
        }
        return err;
    }
    static std::string open_once(const std::string& path, DelimKind kind,
                             const std::vector<Region>& region,
                             std::unique_ptr<DelimitedSource>* out,
                             char delim_override, HeaderMode header_mode,
                             TsvDialect dialect,
                             const std::vector<std::string>& paf_tags,
                             DelimitedHints hints = {}) {
        auto self = std::make_unique<DelimitedSource>();
        self->path_      = path;
        self->kind_      = kind;
        self->vcf_sites_only_ = hints.vcf_sites_only && kind == DelimKind::VCF;
        self->parse_threads_  = std::max(1, hints.parse_threads);
        self->preview_rows_   = hints.preview_rows;
        if (kind == DelimKind::CSV || kind == DelimKind::TSV) self->need_ = hints.columns;
        if ((hints.on_bad_row == "skip" || hints.on_bad_row == "null") && kind != DelimKind::Mtx) {
            self->on_bad_row_ = hints.on_bad_row;
            self->bad_rows_path_ = hints.bad_rows_path;
            std::string err = self->new_bad_log();
            if (!err.empty()) return err;
        }
        self->dialect_   = dialect;
        self->pinned_ = std::move(hints.pinned);
        self->late_double_ = std::move(hints.late_double);
        if (auto e = self->set_user_types(hints.col_types, kind); !e.empty()) return e;
        self->paf_tags_  = paf_tags;
        if (!paf_tags.empty()) self->paf_tag_types_ = paf_tag_types(path, paf_tags);
        self->header_mode_ = header_mode;
        self->delimiter_ = delim_override ? delim_override
                                          : (kind == DelimKind::CSV ? ',' : kind == DelimKind::Mtx ? ' ' : '\t');

        // "is_gz" means the byte stream is compressed (non-seekable). Both a
        // gzip (.gz) and a zstandard (.zst / .zstd) wrapper qualify; open_stream
        // selects the matching codec.
        bool is_gz = has_compression_suffix(path);

        std::shared_ptr<arrow::io::RandomAccessFile>  raw;
        std::shared_ptr<arrow::io::InputStream>   input;
        {
            std::string err = open_stream(path, is_gz, &raw, &input, self->utf8_);
            if (!err.empty()) return err;
        }
        // A full scan of a bgzip file: decode it on the parse threads too.
        if (self->parse_threads_ > 1 && !is_remote_url(path) && file_is_bgzf(path)) {
            auto bg = BgzfInputStream::Open(path, self->parse_threads_);
            if (bg.ok()) input = std::make_shared<Utf8InputStream>(*bg, self->utf8_);
        }
        return continue_open(std::move(self), std::move(input),
                             std::move(raw), is_gz, kind, region, out);
    }

    // The file line an Arrow CSV error names by content: "Expected N columns,
    // got M: <row>" by the row's text, "In CSV column #K: … invalid value 'V'"
    // by the first line whose field K is V. 0 when not found (or a region
    // query, whose records are not file lines).
    int64_t error_line(const arrow::Status& st) const {
        if (region_applied_) return 0;
        const std::string& m = st.message();
        std::string row, value;
        int col = -1;
        if (size_t k = m.find(" columns, got "); k != std::string::npos) {
            const size_t c = m.find(": ", k);
            if (c == std::string::npos) return 0;
            row = m.substr(c + 2);
        } else if (size_t k = m.find("In CSV column #"); k != std::string::npos) {
            col = std::atoi(m.c_str() + k + 15);
            const size_t v = m.find("invalid value '");
            if (v == std::string::npos || m.back() != '\'') return 0;
            value = m.substr(v + 15, m.size() - v - 16);
        } else {
            return 0;
        }
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream> in;
        if (!open_stream(path_, has_compression_suffix(path_), &raw, &in).empty()) return 0;
        const bool quoted = quoted_fields();
        const bool comments = kind_ != DelimKind::CSV && kind_ != DelimKind::TSV;
        LineReader lr(in);
        std::string line;
        for (int64_t n = 1;; ++n) {
            const bool ok = lr.read_line(&line);
            if (!ok && line.empty()) return 0;
            if (!row.empty()) {
                if (line == row || (row.size() >= 64 && line.rfind(row, 0) == 0)) return n;
            } else if (n > 1 && !(comments && !line.empty() && line[0] == '#')) {
                std::string_view field;             // field `col`
                size_t start = 0;
                int seen = 0;
                each_field_end(line, delimiter_, quoted, [&](size_t end) {
                    if (seen++ == col) { field = std::string_view(line).substr(start, end - start); return false; }
                    start = end + 1;
                    return true;
                });
                if (seen > col) {
                    if (quoted && field.size() >= 2 && field.front() == '"' && field.back() == '"')
                        field = field.substr(1, field.size() - 2);
                    if (field == value) return n;
                }
            }
            if (!ok) return 0;
        }
    }
    // A read error with the file line it happened at, and a value its column's
    // type cannot hold named by column: Arrow says "In CSV column #K: CSV
    // conversion error to int64: invalid value 'X'"; this says "column 'CHR'
    // holds 'X', which is not int64", and, for a plain CSV / TSV column whose
    // type was inferred, the --types that reads it (parse_widen_hint).
    arrow::Status with_line(const arrow::Status& st) const {
        if (st.ok()) return st;
        const int64_t n = error_line(st);
        std::string msg = conversion_message(st.message());
        if (msg.empty()) msg = st.message();
        return n > 0 ? st.WithMessage("line ", n, ": ", msg) : st.WithMessage(msg);
    }

    std::string conversion_message(const std::string& m) const {
        const size_t k = m.find("In CSV column #");
        const size_t t = m.find(": CSV conversion error to ");
        const size_t v = m.find(": invalid value '");
        if (k == std::string::npos || t == std::string::npos || v == std::string::npos || v < t ||
            m.back() != '\'')
            return "";
        const int col = std::atoi(m.c_str() + k + 15);
        const std::string type = m.substr(t + 26, v - t - 26);
        const std::string value = m.substr(v + 17, m.size() - v - 18);
        // Arrow's K is the column's index in the file: the shown schema holds
        // every column unless only some are converted (full_schema_ has them).
        std::string name;
        bool known = false;
        if (need_.active) {
            if (full_schema_ && col >= 0 && col < full_schema_->num_fields()) {
                name = full_schema_->field(col)->name();
                known = true;
                if (name.empty() && col == 0) name = kRowIndexColName;   // as shown
            }
        } else if (schema_ && col >= 0 && col < schema_->num_fields()) {
            name = schema_->field(col)->name();
            known = true;
        }
        if (!known) return "";
        std::string out = "column '" + name + "' holds '" + value + "', which is not " + type;
        const bool given = user_default_ ||
            std::find(user_type_names_.begin(), user_type_names_.end(), name) != user_type_names_.end();
        if (given) return out + " (the type --types gives it)";
        if ((kind_ == DelimKind::CSV || kind_ == DelimKind::TSV) && dialect_ == TsvDialect::None) {
            // int -> float when the value is a number, anything else -> text.
            const bool integral = type.rfind("int", 0) == 0 || type.rfind("uint", 0) == 0;
            char* end = nullptr;
            const double d = value.empty() ? 0 : std::strtod(value.c_str(), &end);
            (void)d;
            const bool number = !value.empty() && end == value.c_str() + value.size();
            const char* widened = (integral || type == "null") && number ? "float" : "string";
            out += "; the column types come from the first " +
                   std::to_string(std::max<int64_t>(1, csv_block_bytes() >> 20)) +
                   " MiB, and --types " + name + ":" + widened + " reads it";
        }
        return out;
    }

    std::string new_bad_log() {
        bad_log_ = std::make_shared<BadRowLog>();
        if (bad_rows_path_.empty()) return "";
        bad_log_->out = std::fopen(bad_rows_path_.c_str(), "wb");   // LF lines on Windows too
        if (!bad_log_->out) return "--bad-rows: cannot write '" + bad_rows_path_ + "': " + std::strerror(errno);
        return "";
    }

    // The line number (1-based) of the first line of `path` equal to `text`,
    // or starting with it when `cut` (a stripper's buffer ends within a long
    // record), reading the decoded file from its start; 0 when not found in
    // its first million lines. Where a preamble stripper's first data line sits.
    static int64_t physical_line_of(const std::string& path, bool is_gz, std::string text, bool cut) {
        std::shared_ptr<arrow::io::RandomAccessFile> raw;
        std::shared_ptr<arrow::io::InputStream> in;
        if (!open_stream(path, is_gz, &raw, &in).empty()) return 0;
        std::erase(text, '\r');                 // as LineReader gives the lines
        LineReader lr(in);
        std::string line;
        for (int64_t n = 1; n <= 1000000; ++n) {
            const bool ok = lr.read_line(&line);
            if (!ok && line.empty()) return 0;
            if (cut ? line.starts_with(text) : line == text) return n;
            if (!ok) return 0;
        }
        return 0;
    }
    // Whether double quotes enclose fields: in CSV and plain TSV, and in the
    // tables spreadsheets and R write (GCT, mutation MAF). In SAM, VCF, GFF,
    // BED, PAF, pileup, pairs, BEDPE and BLAST a quote is an ordinary
    // character (a base quality of 1, a GFF attribute): taken for the start of
    // a quoted field, it joined the record with the ones after it.
    bool quoted_fields() const {
        return (kind_ == DelimKind::CSV || kind_ == DelimKind::TSV) &&
               (dialect_ == TsvDialect::None || dialect_ == TsvDialect::Gct || dialect_ == TsvDialect::Maf);
    }
    // --on-bad-row skip / null: check each line's field count (see
    // FieldCountStream); `first` is the stream's first line, with its newline
    // unless it was cut (first_line_nl), to number the file's lines from. A
    // region query reads records, not file lines: none.
    std::shared_ptr<arrow::io::InputStream> guard_fields(std::shared_ptr<arrow::io::InputStream> in,
                                                         bool is_gz, int expected, bool short_only,
                                                         char comment, const std::string& first) {
        if (!bad_log_ || region_applied_) return in;
        const bool cut = !first.ends_with('\n');
        const int64_t line = first.empty() ? 1
                             : physical_line_of(path_, is_gz, cut ? first : first.substr(0, first.size() - 1), cut);
        return std::make_shared<FieldCountStream>(std::move(in), delimiter_, quoted_fields(), expected,
                                                  short_only, comment, on_bad_row_ == "null", line, bad_log_,
                                                  kind_ == DelimKind::BED);
    }
    static std::string first_line_of(const std::string& put_back) {
        return put_back.substr(0, put_back.find('\n'));
    }
    // The same with its newline, which is missing when put_back holds only the
    // start of the line (guard_fields).
    static std::string first_line_nl(const std::string& put_back) {
        const size_t nl = put_back.find('\n');
        return nl == std::string::npos ? put_back : put_back.substr(0, nl + 1);
    }

    // Stop and drain the reader's read-ahead (see ReadGate).
    ~DelimitedSource() override { close_stream_reader(reader_, gate_); }

    // Apply ENCODE peak-family naming on top of the vanilla BED schema.
    // The MatrixMarket size line (rows, cols); false for any other kind.
    bool mtx_shape(int64_t* rows, int64_t* cols) const {
        if (kind_ != DelimKind::Mtx) return false;
        *rows = mtx_rows_; *cols = mtx_cols_;
        return true;
    }

    // Name the columns of a 10x Genomics sidecar file read headerless (see
    // tenx_sidecar_kind): f0, f1, … become barcode / id, name, feature_type,
    // … ; any extra columns keep their f<i> names. Rewrites schema_ in place.
    void apply_tenx_sidecar(int kind) {
        static const char* const kBarcode[]  = {"barcode"};
        static const char* const kFeatures[] = {"id", "name", "feature_type",
                                                "chrom", "start", "end"};
        const char* const* names = (kind == 1) ? kBarcode : kFeatures;
        const int n_names = (kind == 1) ? 1 : (kind == 3 ? 2 : 6);
        arrow::FieldVector fields = schema_->fields();
        for (int i = 0; i < (int)fields.size() && i < n_names; ++i)
            fields[(size_t)i] = fields[(size_t)i]->WithName(names[i]);
        schema_ = arrow::schema(fields);
        format_note_ = std::string("10x Genomics ") +
                       (kind == 1 ? "barcodes" : kind == 2 ? "features" : "genes") +
                       " file (no header row)";
    }

    // Called by open_source's BED dispatch when the file extension picks
    // a specific variant (narrowPeak / broadPeak / gappedPeak / bedGraph
    // / tagAlign). Rewrites schema_ in place; safe to call after open().
    void apply_bed_variant(BedVariant v) {
        bed_variant_ = v;
        if (v == BedVariant::None) return;
        const int nf = schema_->num_fields();
        std::vector<std::string> names;
        switch (v) {
            case BedVariant::NarrowPeak:
                names = {"Chr","[Beg","End)","Name","Score","Str",
                         "signalValue","pValue","qValue","peak"};
                break;
            case BedVariant::BroadPeak:
                names = {"Chr","[Beg","End)","Name","Score","Str",
                         "signalValue","pValue","qValue"};
                break;
            case BedVariant::GappedPeak:
                names = {"Chr","[Beg","End)","Name","Score","Str",
                         "ThBeg","ThEnd","RGB","NBlk","BlkSz","BlkSt",
                         "signalValue","pValue","qValue"};
                break;
            case BedVariant::BedGraph:
                names = {"Chr","[Beg","End)","value"};
                break;
            case BedVariant::TagAlign:
                names = {"Chr","[Beg","End)","sequence","Score","Str"};
                break;
            case BedVariant::None: return;
        }
        arrow::FieldVector fields;
        fields.reserve(nf);
        for (int i = 0; i < nf; ++i) {
            auto f = schema_->field(i);
            std::string nm = (i < (int)names.size())
                ? names[i]
                : ("+" + std::to_string(i - (int)names.size() + 1));
            fields.push_back(arrow::field(nm, f->type(), f->nullable()));
        }
        schema_ = arrow::schema(fields);
        // bed_level_ drives footer formatting; track the "standard cols" count.
        bed_level_ = (int)names.size();
    }
private:
    // Validate a MatrixMarket banner (preamble_lines_[0]) and consume the size
    // line from the front of *put_back. Only the layout vv presents faithfully is
    // accepted: `matrix coordinate`, field integer / real / pattern, symmetry
    // general. Symmetric files store one triangle, so a coordinate listing of
    // them would silently show half the entries.
    static std::string parse_mtx_header(DelimitedSource* self, std::string* put_back) {
        if (self->preamble_lines_.empty())
            return "not a MatrixMarket file (no %%MatrixMarket banner)";
        std::istringstream bs(self->preamble_lines_.front());
        std::string tag, object, format, field, symmetry;
        bs >> tag >> object >> format >> field >> symmetry;
        auto lc = [](std::string v) {
            for (char& c : v) c = (char)std::tolower((unsigned char)c);
            return v;
        };
        object = lc(object); format = lc(format); field = lc(field); symmetry = lc(symmetry);
        if (tag != "%%MatrixMarket" || object != "matrix")
            return "not a MatrixMarket matrix (banner: '" + self->preamble_lines_.front() + "')";
        if (format != "coordinate")
            return "MatrixMarket '" + format + "' (dense) format is not supported; "
                   "only 'coordinate' (sparse) files are read";
        if (field != "integer" && field != "real" && field != "pattern")
            return "MatrixMarket field '" + field + "' is not supported "
                   "(integer, real and pattern are)";
        if (symmetry != "general")
            return "MatrixMarket symmetry '" + symmetry + "' is not supported: the file "
                   "stores one triangle, so listing its entries would show half the "
                   "matrix; only 'general' is read";
        self->mtx_field_ = field;
        // The size line: the first non-blank line after the banner and comments.
        std::string& pb = *put_back;
        for (;;) {
            size_t nl = pb.find('\n');
            std::string line = pb.substr(0, nl);
            pb.erase(0, nl == std::string::npos ? pb.size() : nl + 1);
            if (line.find_first_not_of(" \t\r") == std::string::npos) {
                if (pb.empty()) return "MatrixMarket file has no size line";
                continue;
            }
            std::istringstream ls(line);
            std::string extra;
            if (!(ls >> self->mtx_rows_ >> self->mtx_cols_ >> self->mtx_nnz_) || (ls >> extra) ||
                self->mtx_rows_ < 0 || self->mtx_cols_ < 0 || self->mtx_nnz_ < 0)
                return "malformed MatrixMarket size line '" + line +
                       "' (expected: rows cols entries)";
            return "";
        }
    }

    // chrom, start, end, strand and name: a line of an interval list (a SAM
    // record has eleven fields or more).
    static bool is_interval_line(const std::string& line) {
        std::vector<std::string> f;
        split_delimited_line(line, '\t', &f);
        auto digits = [](const std::string& s) {
            return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
        };
        return f.size() == 5 && digits(f[1]) && digits(f[2]) && (f[3] == "+" || f[3] == "-");
    }

    // A record of this format (`names` columns for a VCF), or "" for one whose
    // columns only its records or header give.
    std::string sample_record(size_t names) const {
        switch (kind_) {
            case DelimKind::BED: return "chr1\t0\t1\n";
            case DelimKind::GFF: return ".\t.\t.\t1\t1\t.\t.\t.\t.\n";
            case DelimKind::SAM: return "r\t0\t*\t0\t0\t*\t*\t0\t0\t*\t*\n";
            case DelimKind::IntervalList: return ".\t1\t1\t+\t.\n";
            case DelimKind::Psl: return "0\t0\t0\t0\t0\t0\t0\t0\t+\tq\t1\t0\t0\tt\t1\t0\t0\t0\t,\t,\t,\n";
            case DelimKind::PAF: {
                std::string s = "q\t1\t0\t1\t+\tt\t1\t0\t1\t1\t1\t0";
                for (size_t t = 0; t < paf_tags_.size(); ++t) s += '\t';
                return s + "\n";
            }
            case DelimKind::Mpileup: return "chr1\t1\tN\t0\t*\t*\n";
            case DelimKind::Mtx:
                return mtx_nnz_ ? "" : mtx_field_ == "pattern" ? "1 1\n" : "1 1 1\n";
            case DelimKind::VCF: {
                if (names < 8) return "";
                std::string s = "1\t1";
                for (size_t c = 2; c < names; ++c) s += "\t.";
                return s + "\n";
            }
            default: return "";
        }
    }

    // Shared body of open() / open_from_stream(). Strips per-format preamble,
    // optionally swaps the data stream for a tabix iterator, builds the
    // streaming CSV reader, and finalises the schema.
    static std::string continue_open(
        std::unique_ptr<DelimitedSource> self,
        std::shared_ptr<arrow::io::InputStream> input,
        std::shared_ptr<arrow::io::RandomAccessFile> /*raw*/,
        bool is_gz, DelimKind kind, const std::vector<Region>& region,
        std::unique_ptr<DelimitedSource>* out) {
        const std::string& path = self->path_;
        // Format-specific preamble stripping and column-name determination.
        // GFF and SAM wrap the stream in TruncateFieldsStream to handle variable columns.
        std::vector<std::string> col_names;
        std::string put_back;
        bool fields_checked = false;   // --on-bad-row stream in place (guard_fields)

        switch (kind) {
            case DelimKind::BED:
                self->preamble_lines_ = strip_bed_preamble(input, &put_back);
                break;
            case DelimKind::VCF:
                self->preamble_lines_ = strip_vcf_preamble(input, &col_names, &put_back);
                // No FORMAT / sample column is read: cut each line after INFO,
                // so Arrow never tokenises the samples (on a 2,504-sample VCF
                // they are all but a few bytes of every line).
                if (self->vcf_sites_only_ && col_names.size() > 8 && region.empty() &&
                    self->parse_threads_ > 1) {
                    // A full scan: make_reader cuts them, in the parse tasks.
                    col_names.resize(8);
                    self->cut_fields_ = 8;
                } else if (self->vcf_sites_only_ && col_names.size() > 8) {
                    col_names.resize(8);
                    const std::string first = first_line_nl(put_back);
                    std::shared_ptr<arrow::io::InputStream> base =
                        put_back.empty() ? input
                        : std::shared_ptr<arrow::io::InputStream>(
                            std::make_shared<PrependInputStream>(std::move(put_back), input));
                    base = self->guard_fields(std::move(base), is_gz, 8, true, 0, first);
                    fields_checked = true;
                    input = std::make_shared<TruncateFieldsStream>(base, 8);
                    put_back.clear();
                }
                break;
            case DelimKind::GFF: {
                self->preamble_lines_ = strip_prefix_preamble(input, '#', &put_back);
                col_names = {"seqname","source","feature","start","end",
                             "score","strand","frame","attributes"};
                const std::string first = first_line_nl(put_back);
                // Rebuild input with put_back then truncate to 9 fields
                std::shared_ptr<arrow::io::InputStream> base =
                    put_back.empty() ? input
                    : std::shared_ptr<arrow::io::InputStream>(
                        std::make_shared<PrependInputStream>(std::move(put_back), input));
                base = self->guard_fields(std::move(base), is_gz, 9, true, '#', first);
                input = std::make_shared<TruncateFieldsStream>(base, 9, '#');
                put_back.clear();
                break;
            }
            case DelimKind::IntervalList:
            case DelimKind::SAM: {
                self->preamble_lines_ = strip_prefix_preamble(input, '@', &put_back);
                // An interval list has a SAM header too, and five columns.
                if (kind == DelimKind::SAM && is_interval_line(first_line_of(put_back)))
                    self->kind_ = kind = DelimKind::IntervalList;
                if (kind == DelimKind::IntervalList) {
                    col_names = {"chrom", "start", "end", "strand", "name"};
                    break;
                }
                col_names = {"QNAME","FLAG","RNAME","POS","MAPQ",
                             "CIGAR","RNEXT","PNEXT","TLEN","SEQ","QUAL"};
                const std::string first = first_line_nl(put_back);
                std::shared_ptr<arrow::io::InputStream> base =
                    put_back.empty() ? input
                    : std::shared_ptr<arrow::io::InputStream>(
                        std::make_shared<PrependInputStream>(std::move(put_back), input));
                base = self->guard_fields(std::move(base), is_gz, 11, true, 0, first);
                input = std::make_shared<TruncateFieldsStream>(base, 11);
                put_back.clear();
                break;
            }
            case DelimKind::Mtx: {
                // MatrixMarket: `%%MatrixMarket matrix coordinate <field>
                // <symmetry>`, `%` comment lines, a `rows cols nnz` size line,
                // then one whitespace-separated `i j [value]` entry per line.
                self->preamble_lines_ = strip_prefix_preamble(input, '%', &put_back);
                std::string err = parse_mtx_header(self.get(), &put_back);
                if (!err.empty()) return err;
                col_names = {"row", "col"};
                if (self->mtx_field_ != "pattern") col_names.push_back("value");
                std::shared_ptr<arrow::io::InputStream> base =
                    put_back.empty() ? input
                    : std::shared_ptr<arrow::io::InputStream>(
                        std::make_shared<PrependInputStream>(std::move(put_back), input));
                input = std::make_shared<CollapseWhitespaceStream>(base);
                put_back.clear();
                break;
            }
            case DelimKind::Psl: {
                self->preamble_lines_ = strip_psl_preamble(input, &put_back);
                col_names = {"matches", "misMatches", "repMatches", "nCount", "qNumInsert", "qBaseInsert",
                             "tNumInsert", "tBaseInsert", "strand", "qName", "qSize", "qStart", "qEnd",
                             "tName", "tSize", "tStart", "tEnd", "blockCount", "blockSizes", "qStarts", "tStarts"};
                // A pslx has the sequences of the blocks, a UCSC table dump a
                // bin in front.
                const std::string first = first_line_of(put_back);
                const auto tabs = std::count(first.begin(), first.end(), '\t');
                if (tabs == 21) col_names.insert(col_names.begin(), "bin");
                if (tabs == 22) { col_names.push_back("qSeq"); col_names.push_back("tSeq"); }
                break;
            }
            case DelimKind::PAF: {
                // PAF (minimap2): 12 mandatory tab-separated columns followed
                // by zero or more optional `tag:type:value` tokens. No header.
                col_names = {"qname","qlen","qstart","qend","strand",
                             "tname","tlen","tstart","tend",
                             "nmatch","alen","mapq"};
                input = self->guard_fields(std::move(input), is_gz, 12, true, 0, "");
                if (self->paf_tags_.empty()) {
                    input = std::make_shared<TruncateFieldsStream>(input, 12);
                } else {
                    input = std::make_shared<PafTagsStream>(input, self->paf_tags_);
                    for (const auto& t : self->paf_tags_) col_names.push_back(t);
                }
                put_back.clear();
                break;
            }
            case DelimKind::CSV:
            case DelimKind::TSV:
                if (self->dialect_ == TsvDialect::Gct) {
                    self->preamble_lines_ = strip_gct_preamble(input, &put_back, &col_names);
                    self->format_note_ = "GenePattern GCT" +
                        (self->preamble_lines_.empty() ? std::string()
                                                       : " " + self->preamble_lines_[0].substr(1));
                } else if (self->dialect_ == TsvDialect::Pairs) {
                    self->preamble_lines_ = strip_pairs_preamble(input, &put_back, &col_names);
                    self->format_note_ = "4DN pairs";
                } else {
                    if (self->dialect_ == TsvDialect::Maf) self->format_note_ = "mutation annotation format (MAF)";
                    self->preamble_lines_ = strip_tsv_csv_preamble(
                        input, self->delimiter_, &put_back, &col_names);
                }
                break;
            default:
                break;
        }

        // BED non-gz: put_back still handled here; GFF/SAM already cleared it above.
        const std::string first_data = first_line_nl(put_back);
        if (!put_back.empty())
            input = std::make_shared<PrependInputStream>(std::move(put_back), input);
        if (kind == DelimKind::BED || kind == DelimKind::Mpileup)
            input = self->guard_fields(std::move(input), is_gz, -1, false, '#', first_data);
        else if (kind == DelimKind::IntervalList || kind == DelimKind::Psl)
            input = self->guard_fields(std::move(input), is_gz, (int)col_names.size(), false, 0, first_data);
        else if (kind == DelimKind::VCF && !fields_checked)
            input = self->guard_fields(std::move(input), is_gz, (int)col_names.size(),
                                       self->cut_fields_ > 0, 0, first_data);

        // Tabix range query: drop the file-driven data stream and replace it
        // with a tabix iterator that yields only records overlapping `region`.
        // Preamble + column names already came from the original file above.
        if (!region.empty() && !tabix_index_exists(path)) {
            // No index: scan the whole file and keep the lines a tabix query
            // would return. CSV / TSV name their coordinate columns only in
            // the header Arrow reads later, so they still need an index.
            std::optional<RegionScanStream::Kind> scan;
            switch (kind) {
                case DelimKind::BED:     scan = RegionScanStream::Kind::BED; break;
                case DelimKind::GFF:     scan = RegionScanStream::Kind::GFF; break;
                case DelimKind::VCF:     scan = RegionScanStream::Kind::VCF; break;
                case DelimKind::SAM:     scan = RegionScanStream::Kind::SAM; break;
                case DelimKind::PAF:     scan = RegionScanStream::Kind::PAF; break;
                case DelimKind::Mpileup: scan = RegionScanStream::Kind::Mpileup; break;
                case DelimKind::IntervalList: scan = RegionScanStream::Kind::IntervalList; break;
                case DelimKind::Psl:     scan = RegionScanStream::Kind::Psl; break;
                default: break;
            }
            if (!scan)
                return "No tabix index (.tbi / .csi) found for '" + path + "'; -r on a "
                       "CSV / TSV file needs one (bgzip it, then tabix -s <col> -b <col> "
                       "-e <col>), or select rows with --filter";
            std::fprintf(stderr, "vv: %s: no tabix index; -r reads the whole file\n",
                         path.c_str());
            input = std::make_shared<RegionScanStream>(
                input, *scan, self->delimiter_, region, path);
            self->region_applied_ = true;
        } else if (!region.empty()) {
            std::shared_ptr<TabixInputStream> tabix;
            std::string err =
                TabixInputStream::open(path, region, &tabix);
            if (!err.empty()) return err;
            std::shared_ptr<arrow::io::InputStream> ti = tabix;
            if (kind == DelimKind::GFF) ti = std::make_shared<TruncateFieldsStream>(ti, 9, '#');
            if (kind == DelimKind::SAM) ti = std::make_shared<TruncateFieldsStream>(ti, 11);
            if (kind == DelimKind::VCF && self->vcf_sites_only_ && col_names.size() == 8)
                ti = std::make_shared<TruncateFieldsStream>(ti, 8);
            input = std::make_shared<Utf8InputStream>(ti, self->utf8_);
            self->region_applied_ = true;
        }

        // A tabix query yields records, never the file's first line: whether
        // that line is a header, and the names, come from the file's start.
        bool head_headerless = false;
        if ((kind == DelimKind::CSV || kind == DelimKind::TSV) && !region.empty() && col_names.empty()) {
            DelimitedHints h;
            h.on_bad_row = self->on_bad_row_;
            h.pinned = self->pinned_;
            std::unique_ptr<DelimitedSource> head;
            if (auto e = open(path, kind, {}, &head, self->delimiter_, self->header_mode_, self->dialect_, {}, h);
                !e.empty())
                return e;
            for (const auto& f : head->schema_->fields()) col_names.push_back(f->name());
            head_headerless = head->reread_headerless_;
            self->auto_headerless_ = head->auto_headerless_;
        }

        // R row-names / index convention: header shorter than the data by one
        // field (the leading index column is unnamed). Inject a name for that
        // column so Arrow's header row matches the data width, instead of
        // failing with "Expected N columns, got N+1". Only for a plain CSV/TSV
        // whose header Arrow auto-detects (col_names still empty) and not under
        // a tabix region query. The injected `<name><delim>` sits at the front
        // of the stream, so the first (header) line gains the extra field.
        if ((kind == DelimKind::CSV || kind == DelimKind::TSV) &&
            col_names.empty() && region.empty() && !self->no_header_ &&
            detect_rstyle_index_header(path, is_gz, self->delimiter_)) {
            std::string inject = std::string(kRowIndexColName) + self->delimiter_;
            input = std::make_shared<PrependInputStream>(std::move(inject), input);
        }
        if (kind == DelimKind::CSV || kind == DelimKind::TSV)
            input = self->guard_fields(std::move(input), is_gz, col_names.empty() ? -1 : (int)col_names.size(),
                                       false, 0, first_data);

        bool autogen = (kind == DelimKind::BED) ||
                       (kind == DelimKind::Mpileup);
        // Leading-zero IDs: a CSV/TSV column like "007" would otherwise be
        // inferred as int and lose the zeros. Pre-scan a sample (keyed by the
        // same column names the reader uses) and force those columns to utf8.
        // Other formats have fixed schemas where this can't arise.
        std::vector<std::string> force_string;
        if (kind == DelimKind::CSV || kind == DelimKind::TSV)
            force_string = detect_leading_zero_columns(path, is_gz,
                                                       self->delimiter_, col_names,
                                                       self->no_header_ || head_headerless);
        if (self->no_header_) autogen = true;
        bool strings_nullable = (kind == DelimKind::CSV || kind == DelimKind::TSV) ||
                                !self->paf_tags_.empty();    // a PAF record without the tag
        std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> col_types;
        // PAF tag columns take the tag's SAM type: i -> int64, f -> double, else text.
        for (size_t t = 0; t < self->paf_tags_.size(); ++t) {
            const char ty = t < self->paf_tag_types_.size() ? self->paf_tag_types_[t] : 'Z';
            col_types.push_back({self->paf_tags_[t], ty == 'i' ? arrow::int64()
                                                    : ty == 'f' ? arrow::float64() : arrow::utf8()});
        }
        // Chromosome names are text even when the first block holds only
        // numeric ones (Ensembl: 1 … 22, then X, GL000008.2), and a GFF phase
        // is 0 / 1 / 2 or "." (a block of CDS rows alone would make it int64).
        // VCF: every column has a fixed type, so none depends on what the first
        // block holds. QUAL is a number whose missing value is "." (it was
        // inferred int64 from whole-number QUALs, and a later "." or "30.5"
        // failed the read; a "." in the first block made it text, compared and
        // sorted as text). FORMAT and the sample columns are text: a haploid
        // GT 0/1 column was inferred int64 and failed at "./.". "." nulls only
        // the numeric POS / QUAL: VCF strings are not nullable, so ID, FILTER,
        // INFO and the samples keep it.
        std::vector<std::string> extra_nulls;
        if (kind == DelimKind::VCF) {
            for (size_t c = 0; c < col_names.size(); ++c) {
                const std::string& n = col_names[c];
                col_types.push_back({n, c == 1 ? arrow::int64()
                                        : c == 5 ? arrow::float64() : arrow::utf8()});
            }
            if (col_names.empty()) col_types.push_back({"CHROM", arrow::utf8()});
            extra_nulls.push_back(".");
        }
        if (kind == DelimKind::GFF) {
            col_types.push_back({"seqname", arrow::utf8()});
            col_types.push_back({"frame", arrow::utf8()});
        }
        // BLAST tabular (standard 12 columns, read headerless as f0..): percent
        // identity, e-value and bit score are reals even when the first block
        // happens to hold only whole numbers ("259" before "45.8").
        if (self->dialect_ == TsvDialect::Blast)
            for (const char* f : {"f2", "f10", "f11"}) col_types.push_back({f, arrow::float64()});
        for (const auto& p : self->pinned_) col_types.push_back(p);
        // The other formats' names and sequences are text too, as CHROM and
        // seqname above: typed from the first 16 MiB, a file whose chromosomes
        // there are 1 ... 22 failed at the first X (and --types does not
        // reach these formats, whose columns are named by position). Read
        // names, CIGAR and quality strings can be all digits as well. BED's
        // later columns stay inferred: its level detection reads their types.
        auto pin_text = [&](std::initializer_list<const char*> names) {
            for (const char* n : names) col_types.push_back({n, arrow::utf8()});
        };
        if (kind == DelimKind::BED) pin_text({"f0"});                    // chrom
        if (kind == DelimKind::SAM) pin_text({"QNAME", "RNAME", "CIGAR", "RNEXT", "SEQ", "QUAL"});
        if (kind == DelimKind::PAF) pin_text({"qname", "strand", "tname"});
        if (kind == DelimKind::IntervalList) pin_text({"chrom", "strand", "name"});
        if (kind == DelimKind::Psl)
            pin_text({"strand", "qName", "tName", "blockSizes", "qStarts", "tStarts", "qSeq", "tSeq"});
        if (kind == DelimKind::Mpileup) {
            // chrom, ref, then bases / quals of each sample: f4 f5, f7 f8, ...
            pin_text({"f0", "f2"});
            for (int s = 0; s < 256; ++s) {
                col_types.push_back({"f" + std::to_string(4 + 3 * s), arrow::utf8()});
                col_types.push_back({"f" + std::to_string(5 + 3 * s), arrow::utf8()});
            }
        }
        if (self->dialect_ == TsvDialect::Bedpe) pin_text({"f0", "f3", "chrom1", "chrom2", "#chrom1"});
        if (self->dialect_ == TsvDialect::Pairs) pin_text({"readID", "chr1", "chr2"});
        if (self->dialect_ == TsvDialect::Maf)   pin_text({"Chromosome", "Hugo_Symbol", "Tumor_Sample_Barcode"});
        if (self->dialect_ == TsvDialect::Blast) pin_text({"f0", "f1"});   // qseqid, sseqid
        if (kind == DelimKind::Mtx) {
            col_types = {{"row", arrow::int64()}, {"col", arrow::int64()}};
            if (self->mtx_field_ == "integer") col_types.push_back({"value", arrow::int64()});
            if (self->mtx_field_ == "real")    col_types.push_back({"value", arrow::float64()});
        }
        ReaderOptions ro;
        ro.delim            = self->delimiter_;
        ro.quoting          = self->quoted_fields();
        ro.autogen_names    = autogen;
        ro.col_names        = col_names;
        ro.force_string     = std::move(force_string);
        ro.strings_nullable = strings_nullable;
        ro.column_types     = std::move(col_types);
        ro.extra_nulls      = std::move(extra_nulls);
        ro.parse_threads    = self->parse_threads_;
        ro.cut_to_fields    = self->cut_fields_;
        ro.preview_rows     = self->preview_rows_;
        // A VCF that declares no keys takes them from its first chunk.
        if (kind == DelimKind::VCF)
            for (const char* decl : {"##INFO=", "##FORMAT="})
                if (std::none_of(self->preamble_lines_.begin(), self->preamble_lines_.end(),
                                 [&](const std::string& l) { return l.rfind(decl, 0) == 0; }))
                    ro.preview_rows = 0;
        ro.need             = self->need_.active ? &self->need_ : nullptr;
        ro.user_types       = self->user_types_;
        ro.default_type     = self->user_default_;
        ro.bed_notes        = kind == DelimKind::BED;
        ro.utf8             = self->utf8_;
        if (kind == DelimKind::CSV || kind == DelimKind::TSV) ro.exact_from = 0;
        if (kind == DelimKind::BED) ro.exact_from = 3;      // from the name on
        // Reals by their format's definition: whole numbers for the first
        // 16 MiB say nothing about the rest ("." is a missing one).
        if (kind == DelimKind::GFF) ro.late_double = {"score"};
        if (!self->late_double_.empty()) ro.late_double = self->late_double_;
        if (kind == DelimKind::BED) {
            const std::string plain = strip_compression_suffix(path);
            if (fends_ci(plain, ".narrowPeak") || fends_ci(plain, ".broadPeak"))
                ro.late_double = {"f4", "f6", "f7", "f8"};
            else if (fends_ci(plain, ".bedGraph") || fends_ci(plain, ".bg") || fends_ci(plain, ".wig"))
                ro.late_double = {"f3"};
            else if (fends_ci(plain, ".gappedPeak"))
                ro.late_double = {"f4", "f12", "f13", "f14"};
            else
                ro.late_double = {"f4"};
        }
        auto r = make_reader(input, ro, &self->gate_, &self->full_schema_);
        if (!r.ok()) {
            // A region query whose window overlaps no records leaves the tabix
            // stream empty, and Arrow's CSV reader rejects empty input with
            // "Empty CSV file". The Parquet/BCF/BAM paths return a valid empty
            // result (exit 0) in this situation, so match them: recover the
            // column layout from the full file (region-free) and present zero
            // rows. Reading the whole file region-free is unnecessary — the
            // probe only needs the first block to settle names/types (and, for
            // BED, the column level). Falls through to the original error if
            // the file itself cannot be opened.
            if (!region.empty() &&
                r.status().ToString().find("Empty CSV") != std::string::npos) {
                std::unique_ptr<DelimitedSource> probe;
                if (open(path, kind, /*region=*/{}, &probe).empty()) {
                    self->schema_          = probe->schema_;
                    self->bed_level_       = probe->bed_level_;
                    self->bed_variant_     = probe->bed_variant_;
                    self->mpileup_samples_ = probe->mpileup_samples_;
                    self->all_read_        = true;   // zero matching rows
                    *out = std::move(self);
                    return "";
                }
            }
            // No records at all: an empty table of the format's columns, typed
            // from a sample record.
            const std::string record = r.status().ToString().find("Empty CSV") != std::string::npos
                                           ? self->sample_record(col_names.size()) : "";
            if (!record.empty()) {
                const auto err = r.status();
                ReaderOptions one = ro;
                one.quoting = one.bed_notes = false;
                one.parse_threads = 1;
                one.cut_to_fields = 0;
                r = make_reader(std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(record)),
                                one, &self->gate_, &self->full_schema_);
                if (!r.ok()) return "Cannot open '" + path + "': " + err.ToString();
                self->all_read_ = true;          // the sample is not read
            } else {
                return "Cannot open '" + path + "': " + self->with_line(r.status()).ToString();
            }
        }
        self->reader_ = r.ValueOrDie();
        self->schema_ = self->reader_->schema();

        // Header detection for CSV/TSV without an explicit header (no `#`-line;
        // Arrow took row 0 as the column names, so schema_ now has row 0's
        // values as names and the *body* types (rows 1..N) as the column types).
        //
        // Decide whether row 0 is actually a header or just the first data row
        // by testing row 0 against those body types: a column Arrow inferred as
        // numeric or boolean is "informative"; row 0 *breaks* it when its value
        // there is not a valid token of that type (a word over a number column
        // is a label, i.e. a header). Treat the file as headerless only when at
        // least one informative column exists and row 0 breaks none of them —
        // then re-read auto-naming the columns f0, f1, …. A row-0 word over a
        // numeric column (`gene count value`) keeps the header; a clean data row
        // (`chr1 100 200`) drops it. All-string data gives no signal, so the
        // header is kept (the safe default). --header on/off forces the choice.
        // The all-numeric case (every column numeric, row 0 all numbers) falls
        // out of this as one instance and stays headerless as before.
        if (self->no_header_) {
            self->auto_headerless_ = self->header_mode_ == HeaderMode::Auto;
        } else if ((kind == DelimKind::CSV || kind == DelimKind::TSV) &&
            col_names.empty() && self->header_mode_ != HeaderMode::On) {
            bool headerless;
            if (self->header_mode_ == HeaderMode::Off) {
                headerless = true;                       // user forced --header off
            } else {                                     // HeaderMode::Auto
                // Every column, also those the run does not convert.
                const auto& all = self->full_schema_ ? self->full_schema_ : self->schema_;
                int informative = 0, broken = 0;
                for (int i = 0; i < all->num_fields(); ++i) {
                    auto id = all->field(i)->type()->id();
                    const std::string& nm = all->field(i)->name();
                    // A type given by --types says nothing about row 0.
                    if (std::any_of(self->user_types_.begin(), self->user_types_.end(),
                                    [&](const auto& ut) { return ut.first == nm; }))
                        continue;
                    bool numeric =
                        id == arrow::Type::INT8   || id == arrow::Type::INT16  ||
                        id == arrow::Type::INT32  || id == arrow::Type::INT64  ||
                        id == arrow::Type::UINT8  || id == arrow::Type::UINT16 ||
                        id == arrow::Type::UINT32 || id == arrow::Type::UINT64 ||
                        id == arrow::Type::HALF_FLOAT || id == arrow::Type::FLOAT ||
                        id == arrow::Type::DOUBLE;
                    if (numeric) {
                        ++informative;
                        if (!looks_like_plain_number(nm)) ++broken;
                    } else if (id == arrow::Type::BOOL) {
                        ++informative;
                        if (!is_bool_token(nm)) ++broken;
                    }
                }
                headerless = (informative > 0) && (broken == 0);
            }
            if (headerless) {
                std::shared_ptr<arrow::io::RandomAccessFile>  raw2;
                std::shared_ptr<arrow::io::InputStream>   input2;
                auto utf2 = std::make_shared<Utf8State>();
                if (open_stream(path, is_gz, &raw2, &input2, utf2).empty()) {
                    // The first reader keyed force_string to the header-as-data
                    // names; the retry autogenerates f0, f1, …, so recompute the
                    // leading-zero columns under that naming — otherwise a
                    // headerless "007" column loses its zeros (inferred as int).
                    ReaderOptions again = ro;
                    again.autogen_names = true;
                    again.utf8 = utf2;
                    again.force_string = detect_leading_zero_columns(
                        path, is_gz, self->delimiter_, {}, /*headerless=*/true);
                    std::shared_ptr<ReadGate> gate2;
                    // The columns are named f0, f1, … now: the run's names
                    // are looked up again.
                    self->full_schema_.reset();
                    if (self->bad_log_) {
                        self->bad_log_->mute();       // the first reader's lines, read again here
                        std::string err = self->new_bad_log();
                        if (!err.empty()) return err;
                        input2 = self->guard_fields(std::move(input2), is_gz, -1, false, 0, "");
                    }
                    auto r2 = make_reader(input2, again, &gate2, &self->full_schema_);
                    if (r2.ok()) {
                        self->reread_headerless_ = true;
                        self->utf8_ = std::move(utf2);
                        close_stream_reader(self->reader_, self->gate_);
                        self->gate_ = std::move(gate2);
                        self->reader_ = r2.ValueOrDie();
                        self->schema_ = self->reader_->schema();
                        if (self->header_mode_ == HeaderMode::Auto)
                            self->auto_headerless_ = true;
                    }
                }
            }
        }

        // R write.csv() writes the index column with an empty header field
        // ("","x","y",…); Arrow reads it as a column literally named "". Give it
        // the same placeholder as the write.table() form (which has no field at
        // all — handled by the stream injection above) so both round-trip to a
        // clear header instead of a blank one. Only the leading column, only
        // when Arrow auto-detected the header (no explicit col_names / #-header).
        if ((kind == DelimKind::CSV || kind == DelimKind::TSV) &&
            col_names.empty() && self->schema_->num_fields() >= 2 &&
            self->schema_->field(0)->name().empty()) {
            auto fields = self->schema_->fields();
            fields[0] = fields[0]->WithName(kRowIndexColName);
            self->schema_ = arrow::schema(fields);
        }

        // --types names columns as they are shown.
        if (!self->user_type_names_.empty()) {
            const auto& all = self->full_schema_ ? self->full_schema_ : self->schema_;
            std::vector<std::string> names;
            for (int i = 0; i < all->num_fields(); ++i)
                names.push_back(i == 0 && all->field(0)->name().empty() ? kRowIndexColName
                                                                        : all->field(i)->name());
            if (auto e = self->check_user_types(names); !e.empty()) return e;
        }

        // Eagerly read first batch so schema + first rows are immediately available.
        auto st = self->advance();
        if (!st.ok()) return "Error reading '" + path + "': " + st.ToString();

        // BED: detect level (BED3..BED12) by checking column types sequentially,
        // then assign standard names. Cols beyond the detected level get "+1", "+2", ...
        // Allele disambiguation: if col 3 is string but values are very short (≤2 chars,
        // typical of allele columns like "A", "CG") AND col 4 isn't numeric, treat col 3
        // as an extra rather than BED4 Name.
        if (kind == DelimKind::BED) {
            int nf = self->schema_->num_fields();
            if (nf >= 3) {
                auto tt = [&](int c) { return self->schema_->field(c)->type()->id(); };
                auto is_str_t = [](arrow::Type::type t) {
                    return t == arrow::Type::STRING || t == arrow::Type::LARGE_STRING;
                };
                auto is_num_t = [](arrow::Type::type t) {
                    return t == arrow::Type::INT8   || t == arrow::Type::INT16  ||
                           t == arrow::Type::INT32  || t == arrow::Type::INT64  ||
                           t == arrow::Type::UINT8  || t == arrow::Type::UINT16 ||
                           t == arrow::Type::UINT32 || t == arrow::Type::UINT64 ||
                           t == arrow::Type::FLOAT  || t == arrow::Type::DOUBLE ||
                           t == arrow::Type::HALF_FLOAT;
                };
                auto is_int_t = [](arrow::Type::type t) {
                    return t == arrow::Type::INT8   || t == arrow::Type::INT16  ||
                           t == arrow::Type::INT32  || t == arrow::Type::INT64  ||
                           t == arrow::Type::UINT8  || t == arrow::Type::UINT16 ||
                           t == arrow::Type::UINT32 || t == arrow::Type::UINT64;
                };
                int lvl = 3;
                do {
                    if (nf < 4  || !is_str_t(tt(3)))  break; lvl = 4;   // Name: string
                    if (nf < 5  || !is_num_t(tt(4)))  break; lvl = 5;   // Score: numeric
                    if (nf < 6  || !is_str_t(tt(5)))  break; lvl = 6;   // Strand: string
                    if (nf < 7  || !is_int_t(tt(6)))  break; lvl = 7;   // ThickStart: int
                    if (nf < 8  || !is_int_t(tt(7)))  break; lvl = 8;   // ThickEnd: int
                    if (nf < 9  || !is_str_t(tt(8)))  break; lvl = 9;   // itemRgb: string
                    if (nf < 10 || !is_int_t(tt(9)))  break; lvl = 10;  // blockCount: int
                    if (nf < 11 || !is_str_t(tt(10))) break; lvl = 11;  // blockSizes: string
                    if (nf < 12 || !is_str_t(tt(11))) break; lvl = 12;  // blockStarts: string
                } while (false);

                // Allele disambiguation: only trigger if detection stopped at BED4
                // (col 3 string, col 4 not numeric) — in BED5+ layouts the presence
                // of Score/Strand/etc. in the right slots is strong signal.
                if (lvl == 4 && !self->batches_.empty() && self->batches_[0]) {
                    auto col3 = self->batches_[0]->column(3);
                    int64_t n_rows = std::min<int64_t>(self->batches_[0]->num_rows(), 100);
                    int n_nonnull = 0;
                    bool all_short = true;
                    auto check = [&](auto* arr) {
                        for (int64_t i = 0; i < n_rows; ++i) {
                            if (arr->IsNull(i)) continue;
                            ++n_nonnull;
                            if (arr->GetView(i).size() > 2) { all_short = false; return; }
                        }
                    };
                    if (auto sa = std::dynamic_pointer_cast<arrow::StringArray>(col3))
                        check(sa.get());
                    else if (auto la = std::dynamic_pointer_cast<arrow::LargeStringArray>(col3))
                        check(la.get());
                    if (all_short && n_nonnull > 0) lvl = 3;
                }
                self->bed_level_ = lvl;

                static const char* kBedNames[] = {
                    "Chr", "[Beg", "End)", "Name", "Score", "Str",
                    "ThBeg", "ThEnd", "RGB", "NBlk", "BlkSz", "BlkSt"
                };
                arrow::FieldVector fields;
                fields.reserve(nf);
                for (int i = 0; i < nf; ++i) {
                    auto f = self->schema_->field(i);
                    std::string nm = (i < lvl)
                        ? kBedNames[i]
                        : ("+" + std::to_string(i - lvl + 1));
                    fields.push_back(arrow::field(nm, f->type(), f->nullable()));
                }
                self->schema_ = arrow::schema(fields);
            }
        }

        // samtools mpileup: per-sample triplet (depth, bases, qualities)
        // after the fixed chrom/pos/ref prefix. Single-sample files get
        // unsuffixed names; multi-sample files get `_1`, `_2`, … so the
        // user can still --select / --filter by column.
        if (kind == DelimKind::Mpileup) {
            int nf = self->schema_->num_fields();
            if (nf >= 6 && (nf - 3) % 3 == 0) {
                int samples = (nf - 3) / 3;
                self->mpileup_samples_ = samples;
                arrow::FieldVector fields;
                fields.reserve(nf);
                auto add = [&](const std::string& nm, int i) {
                    auto t = self->schema_->field(i)->type();
                    bool n = self->schema_->field(i)->nullable();
                    fields.push_back(arrow::field(nm, t, n));
                };
                add("chrom", 0);
                add("pos",   1);
                add("ref",   2);
                for (int s = 0; s < samples; ++s) {
                    std::string sfx = (samples == 1) ? std::string{}
                                        : "_" + std::to_string(s + 1);
                    add("depth"  + sfx, 3 + s * 3);
                    add("bases"  + sfx, 4 + s * 3);
                    add("quals"  + sfx, 5 + s * 3);
                }
                self->schema_ = arrow::schema(fields);
            }
        }

        if (self->utf8_->converted)
            std::fprintf(stderr, "vv: %s: not all UTF-8; the other bytes are read as Windows-1252 (Latin-1)\n",
                         path.c_str());
        *out = std::move(self);
        return "";
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { return all_read_ ? batches_.rows() : -1; }
    int     num_chunks() const override { return batches_.size(); }
    arrow::Status read_status() const override { return read_status_; }
    bool region_applied() const override { return region_applied_; }
    ChunkMeta chunk_meta(int i) const override {
        // num_rows is read from retained metadata, not the batch, so it stays
        // valid after the batch's data is evicted from the trailing window.
        return batches_.meta(i);
    }

    // Pin retention: stop evicting (used by full-pass ops — search / sort /
    // filter / stats — that must read every row). Already-evicted batches can't
    // be recovered (forward-only stream); evicted_any() reports that case.
    void set_retain_all(bool b) override { batches_.pin(b); }
    bool evicted_any() const override { return batches_.evicted_any(); }
    int64_t chunk_bytes(int i) const override { return batches_.bytes(i); }

    void ensure(int i) override {
        while (!all_read_ && batches_.size() <= i)
            (void)advance();
    }

    arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                              std::shared_ptr<arrow::Table>* out) override {
        ensure(i);
        if (i >= batches_.size())
            return arrow::Status::IndexError("chunk ", i, " out of range");
        if (!batches_[i])
            return arrow::Status::CapacityError(
                "chunk ", i, " was released by the streaming window");
        *out = batch_slice_to_table(*batches_[i], col_indices, schema_);
        return arrow::Status::OK();
    }

    const std::string& path() const override { return path_; }

    std::string footer() const override {
        std::string s = kind_footer();
        if (bad_log_) {
            const auto [n, first] = bad_log_->counts();
            if (n > 0) {
                s += "  |  " + std::to_string(n) + (n == 1 ? " malformed row " : " malformed rows ") +
                     (on_bad_row_ == "null" ? "padded / cut" : "skipped");
                if (first > 0) s += " (first: line " + std::to_string(first) + ")";
            }
        }
        return s;
    }

    std::string kind_footer() const {
        switch (kind_) {
            case DelimKind::VCF: return "Format: VCF";
            case DelimKind::GFF: return "Format: GFF3/GTF";
            case DelimKind::SAM: return "Format: SAM";
            case DelimKind::PAF: return "Format: PAF";
            case DelimKind::IntervalList: return "Format: interval list (Picard)  |  start / end 1-based, both included";
            case DelimKind::Psl: return "Format: PSL  |  start / end 0-based half-open";
            case DelimKind::Mtx:
                return "Format: MatrixMarket coordinate " + mtx_field_ +
                       "  |  shape: " + std::to_string(mtx_rows_) + " \xc3\x97 " +
                       std::to_string(mtx_cols_) + "  |  entries: " +
                       std::to_string(mtx_nnz_) + "  |  row / col are 0-based";
            case DelimKind::Mpileup: {
                std::string s = "Format: mpileup";
                if (mpileup_samples_ > 0) {
                    s += "  |  Samples: " + std::to_string(mpileup_samples_);
                }
                return s;
            }
            case DelimKind::BED: {
                int nf = schema_->num_fields();
                if (bed_variant_ != BedVariant::None) {
                    switch (bed_variant_) {
                        case BedVariant::NarrowPeak: return "Format: narrowPeak (BED6+4)";
                        case BedVariant::BroadPeak:  return "Format: broadPeak (BED6+3)";
                        case BedVariant::GappedPeak: return "Format: gappedPeak (BED12+3)";
                        case BedVariant::BedGraph:
                            return format_note_.empty() ? "Format: bedGraph" : "Format: " + format_note_;
                        case BedVariant::TagAlign:   return "Format: tagAlign (BED6)";
                        case BedVariant::None: break;
                    }
                }
                std::string s = "Format: BED" + std::to_string(bed_level_);
                if (nf > bed_level_) {
                    int extra = nf - bed_level_;
                    s += " + " + std::to_string(extra) + " extra col" + (extra == 1 ? "" : "s");
                }
                return s;
            }
            default:
                std::string d(1, delimiter_);
                if (delimiter_ == '\t') d = "tab";
                std::string s = "Format: delimited (separator: " + d + ")";
                if (!format_note_.empty()) s += "  |  " + format_note_;
                if (auto_headerless_)
                    s += "  |  no header row detected — columns auto-named "
                         "(--header on to override)";
                return s;
        }
    }

    // --info / Details ▸ File: the text layout (separator, header row,
    // preamble lines, malformed rows), then a VCF's or SAM's header.
    void add_details(FileDetails& d) const override {
        DetailItem text{"Text", "", {}};
        auto add = [&](std::string k, std::string v) { text.children.push_back({std::move(k), std::move(v), {}}); };
        add("Separator", delimiter_ == '\t' ? std::string("tab")
                         : delimiter_ == ',' ? std::string("comma") : std::string(1, delimiter_));
        if (kind_ == DelimKind::CSV || kind_ == DelimKind::TSV)
            add("Header row", auto_headerless_ ? "none detected (columns auto-named)" : "yes");
        if (!preamble_lines_.empty())
            add("Preamble lines", digits_with_sep(std::to_string(preamble_lines_.size())));
        if (bad_log_)
            if (const auto [n, first] = bad_log_->counts(); n > 0)
                add("Malformed rows", std::to_string(n) + (on_bad_row_ == "null" ? " padded / cut" : " skipped") +
                                      (first > 0 ? " (first: line " + std::to_string(first) + ")" : ""));
        d.push_back(std::move(text));
        if (kind_ == DelimKind::VCF || kind_ == DelimKind::SAM || kind_ == DelimKind::IntervalList)
            header_details(path_, d);
    }

    // BED track/browser lines are shown above the table; all other format
    // preambles (VCF ##INFO/##FILTER, SAM @SQ/@PG, GFF ##) go below the schema.
    std::vector<std::string> preamble_above() const override {
        return (kind_ == DelimKind::BED) ? preamble_lines_ : std::vector<std::string>{};
    }
    std::vector<std::string> preamble_below() const override {
        if (kind_ == DelimKind::BED) return {};
        return preamble_lines_;
    }
    std::vector<std::string> source_header() const override {
        switch (kind_) {
            case DelimKind::IntervalList:
            case DelimKind::SAM: return lineage_header_lines('@', preamble_lines_);
            case DelimKind::VCF: return lineage_header_lines('V', preamble_lines_);
            case DelimKind::GFF: return lineage_header_lines('G', preamble_lines_);
            default:             return {};
        }
    }

    // Per-format: display coordinate columns with '_' digit grouping.
    std::string format_cell(int col_idx, std::string val) const override {
        switch (kind_) {
            case DelimKind::BED:
            case DelimKind::IntervalList:
                if (col_idx == 1 || col_idx == 2) return digits_with_sep(val);
                break;
            case DelimKind::VCF:
                if (col_idx == 1) return digits_with_sep(val);          // POS
                break;
            case DelimKind::GFF:
                if (col_idx == 3 || col_idx == 4) return digits_with_sep(val); // start, end
                break;
            case DelimKind::SAM:
                if (col_idx == 3 || col_idx == 7) return digits_with_sep(val); // POS, PNEXT
                break;
            default: break;
        }
        return val;
    }

    int min_col_width(int col_idx) const override {
        switch (kind_) {
            case DelimKind::BED:
                if (col_idx >= bed_level_) return 4;
                switch (col_idx) {
                    case 0:         return 6;   // Chr: "chrXII"
                    case 1: case 2: return 11;  // [Beg / End): "999_999_999"
                    case 3:         return 6;   // Name
                    case 5:         return 3;   // Str (strand: +/-/.)
                    case 8:         return 5;   // RGB bar
                    default:        return 4;
                }
            case DelimKind::VCF:
                switch (col_idx) {
                    case 0:  return 6;   // CHROM: "chrXII"
                    case 1:  return 9;   // POS
                    case 7:  return 12;  // INFO
                    default: return 4;
                }
            case DelimKind::GFF:
                switch (col_idx) {
                    case 0:         return 6;   // seqname: "chrXII"
                    case 3: case 4: return 9;   // start / end
                    case 6:         return 3;   // strand (+/-/.)
                    case 8:         return 15;  // attributes
                    default:        return 4;
                }
            case DelimKind::SAM:
                switch (col_idx) {
                    case 0:  return 10;  // QNAME
                    case 2:  return 6;   // RNAME: "chrXII"
                    case 3:  return 9;   // POS
                    case 5:  return 8;   // CIGAR
                    case 7:  return 9;   // PNEXT
                    case 9:  return 10;  // SEQ
                    case 10: return 10;  // QUAL
                    default: return 4;
                }
            default: return 4;
        }
    }
};

bool reads_delimited(const TabularSource& src) { return dynamic_cast<const DelimitedSource*>(&src) != nullptr; }

std::string open_delimited_source(const std::string& path, DelimKind kind, const std::vector<Region>& region,
                                  std::unique_ptr<TabularSource>* out, char delim_override,
                                  HeaderMode header_mode,
                                  TsvDialect dialect,
                                  const std::vector<std::string>& paf_tags,
                                  DelimitedHints hints) {
    std::unique_ptr<DelimitedSource> s;
    std::string e = DelimitedSource::open(path, kind, region, &s, delim_override, header_mode,
                                            dialect, paf_tags, hints);
    if (e.empty()) *out = std::move(s);
    return e;
}
std::string open_delimited_stream(std::shared_ptr<arrow::io::InputStream> input,
                                  const std::string& path_label, DelimKind kind, bool is_gz,
                                  const std::vector<Region>& region, std::unique_ptr<TabularSource>* out,
                                  char delim_override, HeaderMode header_mode,
                                  DelimitedHints hints) {
    std::unique_ptr<DelimitedSource> s;
    std::string e = DelimitedSource::open_from_stream(std::move(input), path_label, kind, is_gz,
                                                        region, &s, delim_override, header_mode,
                                                        hints);
    if (e.empty()) *out = std::move(s);
    return e;
}
bool parse_widen_hint(const std::string& msg, std::string* col, std::string* type) {
    static const std::string kAnd = ", and --types ", kEnd = " reads it";
    const size_t a = msg.rfind(kAnd);
    if (a == std::string::npos) return false;
    const size_t b = msg.find(kEnd, a + kAnd.size());
    if (b == std::string::npos) return false;
    const std::string spec = msg.substr(a + kAnd.size(), b - a - kAnd.size());
    const size_t c = spec.rfind(':');
    if (c == std::string::npos || c == 0) return false;
    *col = spec.substr(0, c);
    *type = spec.substr(c + 1);
    return *type == "float" || *type == "string";
}
bool delimited_took_types(const TabularSource& src) {
    auto* d = dynamic_cast<const DelimitedSource*>(&src);
    return d && d->took_types();
}
// Post-open adjustments of a DelimitedSource made by the dispatcher; no-ops
// on any other source.
void delimited_apply_column_names(TabularSource& src, const std::vector<std::string>& names,
                                  std::string note) {
    if (auto* d = dynamic_cast<DelimitedSource*>(&src)) d->apply_column_names(names, std::move(note));
}
// A MatrixMarket source's declared shape; false for anything else.
bool delimited_mtx_shape(TabularSource* src, int64_t* rows, int64_t* cols) {
    auto* d = dynamic_cast<DelimitedSource*>(src);
    return d && d->mtx_shape(rows, cols);
}
void delimited_apply_tenx_sidecar(TabularSource& src, int kind) {
    if (auto* d = dynamic_cast<DelimitedSource*>(&src)) d->apply_tenx_sidecar(kind);
}
void delimited_apply_bed_variant(TabularSource& src, BedVariant v) {
    if (auto* d = dynamic_cast<DelimitedSource*>(&src)) d->apply_bed_variant(v);
}
std::string delimited_first_line_after_meta(const std::string& path) {
    return DelimitedSource::first_line_after_meta(path);
}
std::string delimited_first_line_after_meta_raw(const std::string& path) {
    return DelimitedSource::first_line_after_meta_raw(path);
}
