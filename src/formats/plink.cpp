// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// PLINK 1 binary genotypes: a .bed (after two magic bytes and a mode byte, two
// bits per sample, a whole number of bytes per variant) with the .bim that
// names its variants and the .fam that names its samples. Read as a VCF with a
// GT per sample, so --samples, --gt-stats, --filter and the exports take it as
// one. Allele 1 of the .bim is ALT and allele 2 REF, as plink2 reads them. A
// variant's place in the .bed follows from its number, so any part of the file
// is read without what comes before it. The .bim is read as far as needed: where
// its chunks start is kept, and the variants of the last few.

#include "internal.hpp"

namespace {

// Split at blanks and tabs, as PLINK reads its text files.
int words(std::string_view s, std::string_view* w, int max) {
    int n = 0;
    for (size_t i = 0; i < s.size() && n < max;) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\t') ++j;
        if (j > i) w[n++] = s.substr(i, j - i);
        i = j;
    }
    return n;
}

// The variants of one chunk: their columns, and their numbers in the .bed.
struct Sites {
    std::shared_ptr<arrow::Array> chrom, pos, id, ref, alt;
    std::vector<int64_t>          number;
};

class PlinkSource : public TabularSource {
    std::string                                  path_, bim_, fam_;
    std::shared_ptr<arrow::io::RandomAccessFile> bed_;
    std::shared_ptr<arrow::Schema>               schema_;
    int64_t                                      samples_ = 0, variants_ = 0, stride_ = 0, chunk_rows_ = 0;
    bool                                         region_ = false;

    // The .bim: `next_` is the chunk its reader stands before, starts_[i] where
    // chunk i begins, for those reached.
    struct Start { int64_t byte, line; };
    static constexpr size_t                      kKeep = 4;
    std::shared_ptr<arrow::io::RandomAccessFile> bim_file_;       // null when it is compressed
    std::shared_ptr<arrow::io::InputStream>      bim_in_;
    std::unique_ptr<LineReader>                  bim_lines_;
    int                                          next_ = 0;
    int64_t                                      bim_line_ = 0, bim_variants_ = 0;
    std::vector<Start>                           starts_;
    std::deque<std::pair<int, std::shared_ptr<const Sites>>> recent_;
    std::vector<std::shared_ptr<const Sites>>    sites_;          // -r: the chunks of what it keeps
    int64_t                                      rows_ = 0;       // of the table: the variants, or those -r keeps
    arrow::Status                                status_;         // sticky

    static constexpr int kSite = 9;              // CHROM .. FORMAT

    // The next variant line of the .bim; false at its end.
    arrow::Result<bool> next_variant(std::string* line, std::string_view* w, int64_t* pos) {
        while (true) {
            const bool nl = bim_lines_->read_line(line);
            if (!nl && line->empty()) return false;
            ++bim_line_;
            if (line->empty() || (*line)[0] == '#') continue;
            const int n = words(*line, w, 7);
            // plink2 leaves out the centimorgans: five columns.
            if (n == 5) { w[5] = w[4]; w[4] = w[3]; w[3] = w[2]; }
            const auto r = n == 5 || n == 6 ? std::from_chars(w[3].data(), w[3].data() + w[3].size(), *pos)
                                            : std::from_chars_result{nullptr, std::errc::invalid_argument};
            if (r.ec != std::errc() || r.ptr != w[3].data() + w[3].size())
                return arrow::Status::Invalid(bim_, " line ", bim_line_, ": not a variant (chromosome, ID, cM, position, "
                                              "allele 1, allele 2): ", valid_utf8(std::string_view(*line).substr(0, 60)));
            return true;
        }
    }
    struct SiteBuilder {
        arrow::StringBuilder chrom, id, ref, alt;
        arrow::Int64Builder  pos;
        std::vector<int64_t> number;
        arrow::Status add(int64_t n, const std::string_view* w, int64_t p) {
            // An allele nobody has is 0 (or . from plink2).
            auto allele = [](std::string_view a) { return a == "0" ? std::string(".") : valid_utf8(a); };
            ARROW_RETURN_NOT_OK(chrom.Append(valid_utf8(w[0])));
            ARROW_RETURN_NOT_OK(pos.Append(p));
            ARROW_RETURN_NOT_OK(id.Append(valid_utf8(w[1])));
            ARROW_RETURN_NOT_OK(ref.Append(allele(w[5])));
            ARROW_RETURN_NOT_OK(alt.Append(allele(w[4])));
            number.push_back(n);
            return arrow::Status::OK();
        }
        arrow::Result<Sites> finish() {
            Sites s;
            ARROW_RETURN_NOT_OK(chrom.Finish(&s.chrom));
            ARROW_RETURN_NOT_OK(pos.Finish(&s.pos));
            ARROW_RETURN_NOT_OK(id.Finish(&s.id));
            ARROW_RETURN_NOT_OK(ref.Finish(&s.ref));
            ARROW_RETURN_NOT_OK(alt.Finish(&s.alt));
            s.number = std::exchange(number, {});
            return s;
        }
    };
    std::string count_mismatch() const {
        return "holds " + std::to_string(variants_) + " variants of " + std::to_string(samples_) +
               " samples and " + bim_ + (bim_variants_ > variants_ ? " more than that" : " only " + std::to_string(bim_variants_)) +
               ": the files do not belong together";
    }
    // Put the .bim's reader before chunk `i`, as near as that is known.
    arrow::Status go_to(int i) {
        const int at = bim_file_ ? std::min(i, (int)starts_.size() - 1) : 0;
        if (next_ <= i && next_ >= at) return arrow::Status::OK();
        if (bim_file_) {
            ARROW_RETURN_NOT_OK(bim_file_->Seek(starts_[(size_t)at].byte));
        } else if (std::string e = open_decoded_file(bim_, &bim_in_); !e.empty()) {
            return arrow::Status::IOError(e);
        }
        bim_lines_ = std::make_unique<LineReader>(bim_in_);
        next_ = at;
        bim_variants_ = at * chunk_rows_;
        bim_line_ = starts_[(size_t)at].line;
        return arrow::Status::OK();
    }
    // The variants of chunk `i`.
    arrow::Result<std::shared_ptr<const Sites>> sites(int i) {
        if (region_) return sites_[(size_t)i];
        for (const auto& [k, v] : recent_)
            if (k == i) return v;
        ARROW_RETURN_NOT_OK(go_to(i));
        std::string line;
        std::string_view w[7];
        while (true) {
            if ((int)starts_.size() == next_) {
                int64_t byte = 0;
                if (bim_file_) {
                    ARROW_ASSIGN_OR_RAISE(byte, bim_file_->Tell());
                    byte -= (int64_t)bim_lines_->leftover().size();
                }
                starts_.push_back({byte, bim_line_});
            }
            SiteBuilder b;
            const int64_t want = std::min(chunk_rows_, variants_ - bim_variants_);
            for (int64_t k = 0; k < want; ++k) {
                int64_t pos = 0;
                ARROW_ASSIGN_OR_RAISE(const bool more, next_variant(&line, w, &pos));
                if (!more) return arrow::Status::Invalid(count_mismatch());
                if (next_ == i) ARROW_RETURN_NOT_OK(b.add(bim_variants_, w, pos));
                ++bim_variants_;
            }
            if (bim_variants_ == variants_) {
                int64_t pos = 0;
                ARROW_ASSIGN_OR_RAISE(const bool more, next_variant(&line, w, &pos));
                if (more) { ++bim_variants_; return arrow::Status::Invalid(count_mismatch()); }
            }
            if (next_++ < i) continue;
            ARROW_ASSIGN_OR_RAISE(auto s, b.finish());
            recent_.emplace_back(i, std::make_shared<const Sites>(std::move(s)));
            if (recent_.size() > kKeep) recent_.pop_front();
            return recent_.back().second;
        }
    }
    // -r: the whole .bim, the variants in a window (from POS over REF).
    arrow::Status read_region(const std::vector<Region>& windows) {
        WindowScan scan(windows, path_);
        SiteBuilder b;
        std::string line;
        std::string_view w[7];
        for (int64_t pos = 0;;) {
            ARROW_ASSIGN_OR_RAISE(const bool more, next_variant(&line, w, &pos));
            if (!more) break;
            if (scan.overlaps(w[0], pos - 1, pos - 1 + (int64_t)w[5].size())) {
                ARROW_RETURN_NOT_OK(b.add(bim_variants_, w, pos));
                if ((int64_t)b.number.size() == chunk_rows_) {
                    ARROW_ASSIGN_OR_RAISE(auto s, b.finish());
                    rows_ += (int64_t)s.number.size();
                    sites_.push_back(std::make_shared<const Sites>(std::move(s)));
                }
            }
            ++bim_variants_;
        }
        scan.finish();
        if (bim_variants_ != variants_) return arrow::Status::Invalid(count_mismatch());
        if (!b.number.empty()) {
            ARROW_ASSIGN_OR_RAISE(auto s, b.finish());
            rows_ += (int64_t)s.number.size();
            sites_.push_back(std::make_shared<const Sites>(std::move(s)));
        }
        return arrow::Status::OK();
    }

    // The file beside the .bed, also compressed as plink2 may write it.
    static std::string beside(const std::string& stem, const std::string& ext, std::string* found,
                              std::shared_ptr<arrow::io::InputStream>* in) {
        std::string err;
        for (const char* z : {"", ".zst", ".gz"}) {
            *found = stem + ext + z;
            std::string e = open_decoded_file(*found, in);
            if (e.empty()) return "";
            if (!*z) err = std::move(e);
        }
        *found = stem + ext;
        return err;
    }

public:
    static std::string open(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out) {
        auto self = std::make_unique<PlinkSource>();
        self->path_ = path;
        auto file = open_input_file(path);
        if (!file.ok()) return "Cannot open '" + path + "': " + file.status().ToString();
        self->bed_ = *file;
        const auto size = self->bed_->GetSize();
        if (!size.ok()) return size.status().ToString();
        uint8_t head[3] = {0, 0, 0};
        const auto got = self->bed_->ReadAt(0, 3, head);
        if (!got.ok() || *got != 3 || head[0] != 0x6c || head[1] != 0x1b)
            return "not a PLINK .bed genotype file";
        if (head[2] != 1)
            return "has a genotype row per sample, as PLINK 1.0 wrote it; plink --bfile … --make-bed "
                   "writes it with a row per variant, which vv reads";
        const std::string stem = path.substr(0, path.size() - 4);
        std::shared_ptr<arrow::io::InputStream> bim, fam;
        if (fends_ci(path, ".bed")) {
            const std::string e1 = beside(stem, ".fam", &self->fam_, &fam), e2 = beside(stem, ".bim", &self->bim_, &bim);
            if (!e1.empty() || !e2.empty()) {
                const std::string lost = !e1.empty() && !e2.empty() ? self->bim_ + " and " + self->fam_
                                         : e1.empty() ? self->bim_ : self->fam_;
                return "the genotypes of a PLINK data set, whose variants and samples are named in a .bim and a .fam "
                       "file beside it: cannot open " + lost;
            }
        } else {
            return "holds PLINK genotypes; name it .bed, beside its .bim and .fam";
        }

        // Samples: the IID, or FID_IID when two families use the same.
        std::vector<std::string> iid, fid;
        {
            LineReader lr(fam);
            int64_t n = 0;
            for (std::string line;;) {
                const bool nl = lr.read_line(&line);
                if (!nl && line.empty()) break;
                ++n;
                std::string_view w[2];
                if (line.empty() || line[0] == '#') continue;
                if (words(line, w, 2) < 2) return self->fam_ + " line " + std::to_string(n) + ": no family and individual ID";
                fid.push_back(valid_utf8(w[0]));
                iid.push_back(valid_utf8(w[1]));
            }
        }
        if (iid.empty()) return self->fam_ + " names no samples";
        self->samples_ = (int64_t)iid.size();
        self->stride_ = (self->samples_ + 3) / 4;
        if ((*size - 3) % self->stride_ != 0)
            return "does not hold a whole number of variants for the " + std::to_string(self->samples_) +
                   " samples of " + self->fam_ + ": the files do not belong together, or one is cut short";
        self->variants_ = (*size - 3) / self->stride_;
        // A chunk of up to 16 M genotypes, as the column text of one takes 7 bytes.
        self->chunk_rows_ = std::clamp<int64_t>((16 << 20) / self->samples_, 64, 16384);

        arrow::FieldVector f{arrow::field("CHROM", arrow::utf8()), arrow::field("POS", arrow::int64()),
                             arrow::field("ID", arrow::utf8()),    arrow::field("REF", arrow::utf8()),
                             arrow::field("ALT", arrow::utf8()),   arrow::field("QUAL", arrow::float64()),
                             arrow::field("FILTER", arrow::utf8()), arrow::field("INFO", arrow::utf8()),
                             arrow::field("FORMAT", arrow::utf8())};
        const bool same = std::set<std::string>(iid.begin(), iid.end()).size() < iid.size();
        for (size_t k = 0; k < iid.size(); ++k)
            f.push_back(arrow::field(same ? fid[k] + "_" + iid[k] : iid[k], arrow::utf8()));
        self->schema_ = arrow::schema(std::move(f));

        // A plain .bim is read from any chunk's start; a compressed one from its own.
        if (fends_ci(self->bim_, ".bim")) {
            auto plain = open_input_file(self->bim_);
            if (!plain.ok()) return "cannot open " + self->bim_;
            self->bim_file_ = *plain;
            bim = self->bim_file_;
        }
        self->bim_in_ = std::move(bim);
        self->bim_lines_ = std::make_unique<LineReader>(self->bim_in_);
        self->region_ = !cfg.windows.empty();
        self->rows_ = self->region_ ? 0 : self->variants_;
        const arrow::Status st = self->region_ ? self->read_region(cfg.windows)
                               : self->variants_ ? self->sites(0).status() : arrow::Status::OK();
        if (!st.ok()) return st.message();
        *out = std::move(self);
        return "";
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { return rows_; }
    int     num_chunks() const override { return region_ ? (int)sites_.size() : (int)((rows_ + chunk_rows_ - 1) / chunk_rows_); }
    ChunkMeta chunk_meta(int i) const override { return {i * chunk_rows_, std::min(chunk_rows_, rows_ - i * chunk_rows_)}; }
    bool random_access() const override { return true; }
    bool region_applied() const override { return region_; }
    arrow::Status read_status() const override { return status_; }
    const std::string& path() const override { return path_; }

    arrow::Status read_chunk(int i, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) override {
        if (i < 0 || i >= num_chunks()) return arrow::Status::IndexError("chunk ", i, " out of range");
        return read_rows(i, chunk_meta(i).num_rows, cols, out);
    }
    arrow::Status read_rows(int i, int64_t rows, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) {
        auto found = sites(i);
        if (!found.ok()) { if (status_.ok()) status_ = found.status(); return found.status(); }
        const Sites& s = **found;
        std::shared_ptr<arrow::Buffer> genotypes;
        const bool any = rows > 0 && std::any_of(cols.begin(), cols.end(), [](int c) { return c >= kSite; });
        const int64_t first = rows ? s.number[0] : 0, last = rows ? s.number[(size_t)rows - 1] : 0;
        // In a file sorted by position a chunk of -r is one stretch of the .bed.
        const bool together = last - first < 4 * rows + 1024;
        if (any && together) {
            ARROW_ASSIGN_OR_RAISE(genotypes, bed_->ReadAt(3 + first * stride_, (last - first + 1) * stride_));
            if (genotypes->size() != (last - first + 1) * stride_) return arrow::Status::IOError("the .bed ends early");
        } else if (any) {
            ARROW_ASSIGN_OR_RAISE(auto all, arrow::AllocateBuffer(rows * stride_));
            for (int64_t r = 0; r < rows; ++r) {
                ARROW_ASSIGN_OR_RAISE(const int64_t n, bed_->ReadAt(3 + s.number[(size_t)r] * stride_, stride_,
                                                                    all->mutable_data() + r * stride_));
                if (n != stride_) return arrow::Status::IOError("the .bed ends early");
            }
            genotypes = std::move(all);
        }
        // Every genotype is three characters: one offsets buffer for all.
        std::shared_ptr<arrow::Buffer> offsets;
        if (any) {
            ARROW_ASSIGN_OR_RAISE(auto o, arrow::AllocateBuffer((rows + 1) * 4));
            for (int64_t r = 0; r <= rows; ++r) reinterpret_cast<int32_t*>(o->mutable_data())[r] = (int32_t)(3 * r);
            offsets = std::move(o);
        }
        arrow::FieldVector fields;
        arrow::ArrayVector arrays;
        for (int c : cols) {
            fields.push_back(schema_->field(c));
            std::shared_ptr<arrow::Array> a;
            switch (c) {
                case 0: a = s.chrom; break;
                case 1: a = s.pos; break;
                case 2: a = s.id; break;
                case 3: a = s.ref; break;
                case 4: a = s.alt; break;
                case 5: { ARROW_ASSIGN_OR_RAISE(a, arrow::MakeArrayOfNull(arrow::float64(), rows)); break; }
                case 6: case 7: case 8: {
                    ARROW_ASSIGN_OR_RAISE(a, arrow::MakeArrayFromScalar(arrow::StringScalar(c == 8 ? "GT" : "."), rows));
                    break;
                }
                default: {
                    ARROW_ASSIGN_OR_RAISE(auto text, arrow::AllocateBuffer(3 * rows));
                    // 00: allele 1 twice; 01: missing; 10: both; 11: allele 2 twice.
                    static const char kGt[4][4] = {"1/1", "./.", "0/1", "0/0"};
                    const int64_t k = c - kSite;
                    const uint8_t* g = rows ? genotypes->data() + k / 4 : nullptr;
                    const int shift = (int)(k % 4) * 2;
                    uint8_t* to = text->mutable_data();
                    for (int64_t r = 0; r < rows; ++r, to += 3)
                        std::memcpy(to, kGt[(g[(together ? s.number[(size_t)r] - first : r) * stride_] >> shift) & 3], 3);
                    a = arrow::MakeArray(arrow::ArrayData::Make(arrow::utf8(), rows, {nullptr, offsets, std::move(text)}, 0));
                }
            }
            arrays.push_back(a->length() > rows ? a->Slice(0, rows) : a);
        }
        *out = arrow::Table::Make(arrow::schema(fields), arrays, rows);
        return arrow::Status::OK();
    }
    arrow::Status read_first(int64_t rows, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) override {
        if (num_chunks() > 0 && rows <= chunk_meta(0).num_rows) return read_rows(0, rows, cols, out);
        return TabularSource::read_first(rows, cols, out);
    }
    std::string footer() const override {
        return "Format: PLINK 1 genotypes  |  " + digits_with_sep(std::to_string(variants_)) + " variants, " +
               digits_with_sep(std::to_string(samples_)) + (samples_ == 1 ? " sample" : " samples") +
               "  |  allele 1 is ALT";
    }
    std::string format_cell(int col, std::string val) const override { return col == 1 ? digits_with_sep(val) : val; }
    int min_col_width(int col) const override { return col == 0 ? 6 : col == 1 ? 9 : 4; }
};

}  // namespace

std::string open_plink_bed_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out) {
    return PlinkSource::open(path, cfg, out);
}
