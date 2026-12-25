// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// UCSC chain files (.chain: liftOver, axtChain): pairwise alignments of two
// genomes, each a "chain score tName tSize tStrand tStart tEnd qName qSize
// qStrand qStart qEnd id" line and a line per ungapped block: its size and the
// gaps after it in the target and in the query. Read forward in batches, once
// per tab: `chains` (a row per chain, the fields as in the file) and `blocks`
// (a row per block, its positions on both genomes' forward strands).

#include "internal.hpp"

namespace {

struct Chain {
    int64_t score = 0, t_size = 0, t_start = 0, t_end = 0, q_size = 0, q_start = 0, q_end = 0, id = 0;
    std::string t_name, q_name;
    char t_strand = '+', q_strand = '+';
};

class ChainSource : public TabularSource {
    std::string                         path_;
    bool                                blocks_ = false;      // the tab of the blocks
    std::vector<Region>                 regions_;
    std::shared_ptr<arrow::Schema>      schema_;
    std::vector<std::string>            header_;              // the "#" lines before the first chain

    std::unique_ptr<LineReader>         lr_;
    std::unique_ptr<WindowScan>         windows_;
    std::string                         line_;
    int64_t                             line_no_ = 0, chains_ = 0;
    // The chain being read, and where its next block starts on each strand.
    Chain                               c_;
    bool                                in_chain_ = false, keep_ = true;
    int64_t                             t_ = 0, q_ = 0, block_ = 0, aligned_ = 0, header_line_ = 0;

    BatchWindow                         batches_;
    bool                                all_read_ = false;
    arrow::Status                       read_status_;         // sticky

    static constexpr int BATCH_SIZE = 32768;

    static int words(std::string_view s, std::string_view* w, int max) {
        int n = 0;
        for (size_t i = 0; i < s.size();) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
            size_t j = i;
            while (j < s.size() && s[j] != ' ' && s[j] != '\t') ++j;
            if (j == i) break;
            if (n == max) return max + 1;
            w[n++] = s.substr(i, j - i);
            i = j;
        }
        return n;
    }
    // A coordinate or a size: below 2^53, so that sums of two cannot overflow.
    static bool number(std::string_view s, int64_t* v) {
        const auto r = std::from_chars(s.data(), s.data() + s.size(), *v);
        return !s.empty() && r.ec == std::errc() && r.ptr == s.data() + s.size() && *v >= 0 &&
               *v < ((int64_t)1 << 53);
    }
    arrow::Status bad(const std::string& why) const {
        return arrow::Status::Invalid("line ", line_no_, ": ", why);
    }

    arrow::Status start_chain() {
        std::string_view w[13];
        const int n = words(line_, w, 13);
        Chain c;
        NumberLiteral score;
        const bool ok = (n == 12 || n == 13) && parse_number(w[1], &score) && number(w[3], &c.t_size) &&
                        number(w[5], &c.t_start) && number(w[6], &c.t_end) && number(w[8], &c.q_size) &&
                        number(w[10], &c.q_start) && number(w[11], &c.q_end) &&
                        (w[4] == "+" || w[4] == "-") && (w[9] == "+" || w[9] == "-");
        if (!ok) return bad("not a chain header: " + valid_utf8(line_.substr(0, 80)));
        if (c.t_start > c.t_end || c.t_end > c.t_size || c.q_start > c.q_end || c.q_end > c.q_size)
            return bad("a chain's range is outside its sequence: " + valid_utf8(line_.substr(0, 80)));
        const double s = score.as_double();
        c.score = score.kind == NumberLiteral::Int ? score.i : std::abs(s) < 9e18 ? std::llround(s) : 0;
        ++chains_;
        // A chain without an id gets its place in the file, as UCSC's tools do.
        if (n == 12) c.id = chains_;
        else if (!number(w[12], &c.id)) return bad("a chain id that is no number: " + valid_utf8(w[12]));
        c.t_name = valid_utf8(w[2]);
        c.q_name = valid_utf8(w[7]);
        c.t_strand = w[4][0];
        c.q_strand = w[9][0];
        c_ = std::move(c);
        t_ = c_.t_start; q_ = c_.q_start;
        block_ = aligned_ = 0;
        header_line_ = line_no_;
        in_chain_ = true;
        return arrow::Status::OK();
    }
    // Start and end on the forward strand.
    static std::pair<int64_t, int64_t> forward(int64_t s, int64_t e, char strand, int64_t size) {
        return strand == '-' ? std::make_pair(size - e, size - s) : std::make_pair(s, e);
    }

    struct Builders {
        arrow::Int64Builder  i[9];
        arrow::StringBuilder s[4];
    };
    arrow::Status add_chain(Builders& b) {
        const auto [ts, te] = forward(c_.t_start, c_.t_end, c_.t_strand, c_.t_size);
        if (windows_ && !windows_->overlaps(c_.t_name, ts, te)) return arrow::Status::OK();
        const int64_t v[] = {c_.score, c_.t_size, c_.t_start, c_.t_end, c_.q_size, c_.q_start, c_.q_end, c_.id, block_};
        for (int k = 0; k < 9; ++k) ARROW_RETURN_NOT_OK(b.i[k].Append(v[k]));
        ARROW_RETURN_NOT_OK(b.s[0].Append(c_.t_name));
        ARROW_RETURN_NOT_OK(b.s[1].Append(&c_.t_strand, 1));
        ARROW_RETURN_NOT_OK(b.s[2].Append(c_.q_name));
        ARROW_RETURN_NOT_OK(b.s[3].Append(&c_.q_strand, 1));
        return aligned_b_.Append(aligned_);
    }
    arrow::Int64Builder aligned_b_;

    arrow::Status add_block(Builders& b, int64_t size) {
        const auto [ts, te] = forward(t_, t_ + size, c_.t_strand, c_.t_size);
        if (windows_ && !windows_->overlaps(c_.t_name, ts, te)) return arrow::Status::OK();
        const auto [qs, qe] = forward(q_, q_ + size, c_.q_strand, c_.q_size);
        const int64_t v[] = {ts, te, qs, qe, size, c_.id, block_};
        for (int k = 0; k < 7; ++k) ARROW_RETURN_NOT_OK(b.i[k].Append(v[k]));
        ARROW_RETURN_NOT_OK(b.s[0].Append(c_.t_name));
        ARROW_RETURN_NOT_OK(b.s[1].Append(c_.q_name));
        // The query's strand against the target's.
        return b.s[2].Append(c_.t_strand == c_.q_strand ? "+" : "-", 1);
    }

    arrow::Status read_batch(int64_t cap) {
        Builders b;
        arrow::Status st;
        auto rows = [&] { return b.s[0].length(); };
        while (rows() < cap) {
            const bool nl = lr_->read_line(&line_);
            if (!nl && line_.empty()) {
                all_read_ = true;
                if (in_chain_) st = arrow::Status::Invalid("the chain at line ", header_line_, " has no last block (a truncated file?)");
                if (windows_) windows_->finish();
                break;
            }
            ++line_no_;
            if (line_.empty() || line_[0] == '#') continue;
            if (!in_chain_) {
                st = line_.rfind("chain", 0) == 0 ? start_chain()
                     : bad("expected a line that starts with \"chain\": " + valid_utf8(line_.substr(0, 60)));
                if (!st.ok()) break;
                continue;
            }
            std::string_view w[3];
            int64_t size = 0, dt = 0, dq = 0;
            const int n = words(line_, w, 3);
            if ((n != 1 && n != 3) || !number(w[0], &size) || (n == 3 && (!number(w[1], &dt) || !number(w[2], &dq)))) {
                st = bad("not a block of a chain (size, or size and two gaps): " + valid_utf8(line_.substr(0, 60)));
                break;
            }
            if (t_ + size + dt > c_.t_end || q_ + size + dq > c_.q_end) {
                st = bad("the blocks go past the end of the chain at line " + std::to_string(header_line_));
                break;
            }
            ++block_;
            aligned_ += size;
            if (blocks_) ARROW_RETURN_NOT_OK(add_block(b, size));
            t_ += size + dt;
            q_ += size + dq;
            if (n == 1) {
                in_chain_ = false;
                if (t_ != c_.t_end || q_ != c_.q_end) {
                    st = bad("the blocks end before the chain at line " + std::to_string(header_line_) + " does");
                    break;
                }
                if (!blocks_) ARROW_RETURN_NOT_OK(add_chain(b));
            }
        }
        if (!st.ok()) all_read_ = true;
        const int64_t n = rows();
        if (n == 0) return st;
        // The builders in the order of the tab's columns.
        std::vector<arrow::ArrayBuilder*> order;
        if (blocks_) order = {&b.s[0], &b.i[0], &b.i[1], &b.s[1], &b.i[2], &b.i[3], &b.s[2], &b.i[4], &b.i[5], &b.i[6]};
        else order = {&b.i[0], &b.s[0], &b.i[1], &b.s[1], &b.i[2], &b.i[3], &b.s[2], &b.i[4], &b.s[3],
                      &b.i[5], &b.i[6], &b.i[7], &b.i[8], &aligned_b_};
        arrow::ArrayVector a(order.size());
        for (size_t k = 0; k < order.size(); ++k) ARROW_RETURN_NOT_OK(order[k]->Finish(&a[k]));
        batches_.push(arrow::RecordBatch::Make(schema_, n, a));
        return st;
    }

public:
    static std::string open(const std::string& path, bool blocks, const std::vector<Region>& regions,
                            std::unique_ptr<TabularSource>* out) {
        auto self = std::make_unique<ChainSource>();
        self->path_ = path;
        self->blocks_ = blocks;
        self->regions_ = regions;
        std::shared_ptr<arrow::io::InputStream> in;
        if (auto e = open_decoded_file(path, &in); !e.empty()) return e;
        // The "#" lines in front: read off, then the rest.
        std::string rest;
        self->header_ = strip_prefix_preamble(in, '#', &rest);
        self->line_no_ = (int64_t)self->header_.size();
        self->lr_ = std::make_unique<LineReader>(std::make_shared<PrependInputStream>(std::move(rest), in));
        if (!regions.empty()) self->windows_ = std::make_unique<WindowScan>(regions, path);
        auto text = [](const char* n) { return arrow::field(n, arrow::utf8()); };
        auto num = [](const char* n) { return arrow::field(n, arrow::int64()); };
        self->schema_ = blocks
            ? arrow::schema({text("tName"), num("tStart"), num("tEnd"), text("qName"), num("qStart"), num("qEnd"),
                             text("strand"), num("size"), num("chain"), num("block")})
            : arrow::schema({num("score"), text("tName"), num("tSize"), text("tStrand"), num("tStart"), num("tEnd"),
                             text("qName"), num("qSize"), text("qStrand"), num("qStart"), num("qEnd"), num("id"),
                             num("blocks"), num("aligned")});
        self->read_status_ = self->read_batch(BATCH_SIZE);
        if (!self->read_status_.ok() && self->batches_.empty() && !blocks)
            return "'" + path + "': " + self->read_status_.message();
        *out = std::move(self);
        return "";
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { return all_read_ ? batches_.rows() : -1; }
    int     num_chunks() const override { return batches_.size(); }
    ChunkMeta chunk_meta(int i) const override { return batches_.meta(i); }
    void set_retain_all(bool b) override { batches_.pin(b); }
    bool evicted_any() const override { return batches_.evicted_any(); }
    int64_t chunk_bytes(int i) const override { return batches_.bytes(i); }
    arrow::Status read_status() const override { return read_status_; }
    bool region_applied() const override { return !regions_.empty(); }
    void ensure(int i) override {
        while (!all_read_ && batches_.size() <= i)
            if (auto st = read_batch(BATCH_SIZE); !st.ok()) { read_status_ = st; all_read_ = true; }
    }
    arrow::Status read_chunk(int i, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) override {
        ensure(i);
        if (i >= batches_.size()) return arrow::Status::IndexError("chunk ", i, " out of range");
        if (!batches_[i])
            return arrow::Status::CapacityError("chunk ", i, " was released by the streaming window");
        *out = batch_slice_to_table(*batches_[i], cols, schema_);
        return arrow::Status::OK();
    }
    const std::string& path() const override { return path_; }
    std::string tab_label() const override { return blocks_ ? "blocks" : "chains"; }
    std::string footer() const override {
        return blocks_ ? "Format: UCSC chain blocks  |  0-based half-open, on the forward strands"
                       : "Format: UCSC chain  |  0-based half-open; qStart / qEnd on qStrand, as in the file";
    }
    std::vector<std::string> preamble_below() const override { return header_; }
    std::vector<std::unique_ptr<TabularSource>> expand_tabs() const override {
        std::vector<std::unique_ptr<TabularSource>> v;
        std::unique_ptr<TabularSource> b;
        if (!blocks_ && open(path_, true, regions_, &b).empty()) v.push_back(std::move(b));
        return v;
    }
};

}  // namespace

std::string open_chain_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out) {
    return ChainSource::open(path, false, cfg.windows, out);
}
