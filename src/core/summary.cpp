// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// summarize_columns: the per-column statistics behind --describe,
// --value-counts and vvg's Column tab, in one pass over a source.

#include "internal.hpp"
#include "rows.hpp"

#include <cmath>
#include <limits>
#include <unordered_map>

namespace {

// One per column, each filled by one thread at a time: whole cache lines, so
// that neighbours do not slow each other down.
struct alignas(128) Acc {
    bool        numeric = false, track = false;
    int64_t     count = 0, nulls = 0;
    double      d_min = std::numeric_limits<double>::infinity();
    double      d_max = -std::numeric_limits<double>::infinity();
    long double sum = 0.0L;
    std::string s_min, s_max;
    // The extremes of a column stored as integers (dates and times too): a
    // double rounds past 2^53. uint64 values are kept with the sign bit
    // flipped, which keeps their order.
    bool        whole = false, whole_u64 = false;
    int64_t     i_min = INT64_MAX, i_max = INT64_MIN;
    // A decimal column's, unscaled.
    bool        decimal = false, decimal_any = false;
    arrow::Decimal256 dec_min, dec_max;
    // Standard deviation by Welford's update (stable where a sum of squares
    // cancels).
    int64_t     w_n = 0;
    long double w_mean = 0.0L, w_m2 = 0.0L;
    // Percentiles: every non-NaN value up to the cap, then a uniform reservoir
    // sample of that size (Algorithm R, fixed seed so output is reproducible).
    std::vector<double> sample;
    int64_t     sample_seen = 0;
    uint64_t    rng = 0x9e3779b97f4a7c15ULL;
    // Distinct values with their counts, until more than distinct_cap.
    std::unordered_map<std::string, int64_t> counts;
    bool        overflow = false;
};

// Take an integer array's extremes into a.i_min / a.i_max.
template <typename ArrayT>
void widen_by(Acc& a, const arrow::Array& ch) {
    const auto& arr = static_cast<const ArrayT&>(ch);
    int64_t lo = a.i_min, hi = a.i_max;
    const bool nulls = arr.null_count() > 0;
    for (int64_t r = 0, n = arr.length(); r < n; ++r) {
        if (nulls && arr.IsNull(r)) continue;
        int64_t v;
        if constexpr (std::is_same_v<ArrayT, arrow::UInt64Array>) v = (int64_t)(arr.Value(r) ^ (1ULL << 63));
        else v = (int64_t)arr.Value(r);
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    a.i_min = lo;
    a.i_max = hi;
}
void widen(Acc& a, const arrow::Array& ch) {
    switch (ch.type_id()) {
        case arrow::Type::INT8:   return widen_by<arrow::Int8Array>(a, ch);
        case arrow::Type::INT16:  return widen_by<arrow::Int16Array>(a, ch);
        case arrow::Type::INT32:  return widen_by<arrow::Int32Array>(a, ch);
        case arrow::Type::INT64:  return widen_by<arrow::Int64Array>(a, ch);
        case arrow::Type::UINT8:  return widen_by<arrow::UInt8Array>(a, ch);
        case arrow::Type::UINT16: return widen_by<arrow::UInt16Array>(a, ch);
        case arrow::Type::UINT32: return widen_by<arrow::UInt32Array>(a, ch);
        case arrow::Type::UINT64: return widen_by<arrow::UInt64Array>(a, ch);
        case arrow::Type::DATE32: return widen_by<arrow::Date32Array>(a, ch);
        case arrow::Type::DATE64: return widen_by<arrow::Date64Array>(a, ch);
        case arrow::Type::TIME32: return widen_by<arrow::Time32Array>(a, ch);
        case arrow::Type::TIME64: return widen_by<arrow::Time64Array>(a, ch);
        case arrow::Type::TIMESTAMP: return widen_by<arrow::TimestampArray>(a, ch);
        case arrow::Type::DURATION:  return widen_by<arrow::DurationArray>(a, ch);
        default: return;
    }
}

// The same for a decimal array.
template <typename ArrayT, typename DecimalT>
void widen_decimal_by(Acc& a, const arrow::Array& ch) {
    const auto& arr = static_cast<const ArrayT&>(ch);
    for (int64_t r = 0, n = arr.length(); r < n; ++r) {
        if (arr.IsNull(r)) continue;
        const arrow::Decimal256 v{DecimalT(arr.GetValue(r))};
        if (!a.decimal_any || v < a.dec_min) a.dec_min = v;
        if (!a.decimal_any || v > a.dec_max) a.dec_max = v;
        a.decimal_any = true;
    }
}
void widen_decimal(Acc& a, const arrow::Array& ch) {
    if (ch.type_id() == arrow::Type::DECIMAL128)
        widen_decimal_by<arrow::Decimal128Array, arrow::Decimal128>(a, ch);
    else if (ch.type_id() == arrow::Type::DECIMAL256)
        widen_decimal_by<arrow::Decimal256Array, arrow::Decimal256>(a, ch);
}

// A date, timestamp or time of day given as the count it stores.
std::string temporal_text(int64_t n, const std::shared_ptr<arrow::DataType>& t) {
    std::shared_ptr<arrow::Scalar> sc;
    switch (t->id()) {
        case arrow::Type::DATE32:    sc = std::make_shared<arrow::Date32Scalar>((int32_t)n); break;
        case arrow::Type::DATE64:    sc = std::make_shared<arrow::Date64Scalar>(n); break;
        case arrow::Type::TIMESTAMP: sc = std::make_shared<arrow::TimestampScalar>(n, t); break;
        case arrow::Type::TIME32:    sc = std::make_shared<arrow::Time32Scalar>((int32_t)n, t); break;
        case arrow::Type::TIME64:    sc = std::make_shared<arrow::Time64Scalar>(n, t); break;
        default: return "";
    }
    auto arr = arrow::MakeArrayFromScalar(*sc, 1);
    return arr.ok() ? cell_to_string(**arr, 0) : "";
}

// Between two neighbouring values, `f` of the way. An infinite one is its own
// neighbourhood: inf - inf and 0 * inf are no numbers.
double between(double lo, double hi, double f) {
    if (f == 0 || lo == hi) return lo;
    if (std::isinf(lo) && std::isfinite(hi)) return lo;
    return lo + f * (hi - lo);
}

}  // namespace

std::vector<int64_t> histogram_bins(const std::vector<double>& values, double lo, double hi,
                                    int bins) {
    if (bins < 1 || !std::isfinite(lo) || !std::isfinite(hi) || hi < lo) return {};
    if (hi == lo) bins = 1;
    std::vector<int64_t> h((size_t)bins, 0);
    const double width = hi - lo;
    for (double v : values) {
        if (!(v >= lo && v <= hi)) continue;          // NaN too
        int b = width > 0 ? (int)((v - lo) / width * bins) : 0;
        if (b >= bins) b = bins - 1;
        ++h[(size_t)b];
    }
    return h;
}

std::string sparkline(const std::vector<int64_t>& bins) {
    int64_t top = 0;
    for (int64_t c : bins) top = std::max(top, c);
    std::string out;
    for (int64_t c : bins) {
        if (c <= 0 || top <= 0) { out += ' '; continue; }
        const int level = std::clamp((int)std::ceil(8.0 * (double)c / (double)top), 1, 8);
        out += "\xe2\x96";
        out += (char)(0x80 + level);
    }
    return out;
}

std::string summarize_columns(TabularSource& src, const SummaryOptions& opt,
                              std::vector<ColumnSummary>* out) {
    out->clear();
    auto schema = src.schema();
    const size_t n = opt.cols.size();
    for (int c : opt.cols)
        if (c < 0 || c >= schema->num_fields()) return "column index out of range";
    // Value keys are identities: never merge two floats by rounding them.
    std::optional<ExactFloats> exact;
    if (opt.value_counts) exact.emplace();

    std::vector<Acc> acc(n);
    out->resize(n);
    int64_t n_numeric = 0;
    for (size_t k = 0; k < n; ++k) {
        auto f = schema->field(opt.cols[k]);
        ColumnSummary& cs = (*out)[k];
        cs.name     = f->name();
        cs.type     = type_label(*f->type());
        cs.numeric  = is_numeric_type(f->type()->id());
        const auto id = f->type()->id();
        const bool clock = id == arrow::Type::TIME32 || id == arrow::Type::TIME64;
        cs.temporal = cs.numeric && (clock || is_date_or_timestamp(*f->type()));
        acc[k].numeric = cs.numeric;
        acc[k].track   = opt.value_counts || !cs.numeric;
        acc[k].whole     = is_integer_type(id) || cs.temporal || id == arrow::Type::DURATION;
        acc[k].whole_u64 = id == arrow::Type::UINT64;
        acc[k].decimal   = id == arrow::Type::DECIMAL128 || id == arrow::Type::DECIMAL256;
        n_numeric += cs.numeric;
    }

    // Values kept for the percentiles: 16 Mi doubles (128 MiB) shared by the
    // numeric columns, at least 1024 each so a wide matrix still gets an
    // estimate.
    const bool want_pct = !opt.percentiles.empty() || opt.hist_bins > 0;   // the sample
    int64_t sample_cap = std::max<int64_t>(1024, (int64_t{1} << 24) /
                                                 std::max<int64_t>(1, n_numeric));
    // Test hook: a small cap exercises the sampled path on a small file.
    if (const char* e = std::getenv("VV_DESCRIBE_SAMPLE_CAP"); e && std::atoll(e) > 0)
        sample_cap = std::atoll(e);

    RowStream in;
    in.open(src, opt.cols, opt.filter);
    in.limit(opt.max_rows);
    // Before each chunk: the rows passed so far, for a progress bar.
    bool cancelled = false;
    int64_t passed = 0;
    in.before_chunk([&] {
        if (opt.rows_done && in.chunk() > 0) {
            const ChunkMeta m = src.chunk_meta(in.chunk() - 1);
            *opt.rows_done += m.first_row + m.num_rows - passed;
            passed = m.first_row + m.num_rows;
        }
        cancelled = opt.cancel && opt.cancel->load();
        return !cancelled;
    });
    // A wide table is summarised on several threads, a column per thread at
    // a time: each column's statistics are its own, so nothing depends on the
    // thread count. Not for a column whose text cannot be computed
    // concurrently (format_thread_safe).
    int threads = opt.threads > 0 ? opt.threads : effective_threads(Config{});
    if (n < 8) threads = 1;
    for (size_t k = 0; k < n && threads > 1; ++k)
        if (!format_thread_safe(*schema->field(opt.cols[k])->type())) threads = 1;
    const bool exact_floats = opt.value_counts;

    while (auto tbl = in.next()) {
        const int64_t take = tbl->num_rows();
        auto summarize_column = [&](size_t k) {
            Acc& a = acc[k];
            for (auto& ch : tbl->column((int)k)->chunks()) {
                const int64_t len = ch->length();
                if (a.whole) widen(a, *ch);
                if (a.decimal) widen_decimal(a, *ch);
                for (int64_t r = 0; r < len; ++r) {
                    if (ch->IsNull(r)) { a.nulls++; continue; }
                    a.count++;
                    std::string s;
                    if (a.numeric) {
                        double d;
                        if (array_value_as_double(*ch, r, &d)) {
                            if (d < a.d_min) a.d_min = d;
                            if (d > a.d_max) a.d_max = d;
                            a.sum += d;
                            ++a.w_n;
                            const long double delta = d - a.w_mean;
                            a.w_mean += delta / a.w_n;
                            a.w_m2   += delta * (d - a.w_mean);
                            if (want_pct && !std::isnan(d)) {
                                if ((int64_t)a.sample.size() < sample_cap) {
                                    a.sample.push_back(d);
                                } else {
                                    uint64_t j = splitmix64(a.rng) % (uint64_t)(a.sample_seen + 1);
                                    if (j < (uint64_t)sample_cap) a.sample[j] = d;
                                }
                                ++a.sample_seen;
                            }
                        }
                        if (!a.track || a.overflow) continue;
                        s = cell_to_string(*ch, r);
                    } else {
                        s = cell_to_string(*ch, r);
                        if (a.count == 1 || s < a.s_min) a.s_min = s;
                        if (a.count == 1 || s > a.s_max) a.s_max = s;
                        if (a.overflow) continue;
                    }
                    auto it = a.counts.find(s);
                    if (it != a.counts.end()) { ++it->second; continue; }
                    if (a.counts.size() >= opt.distinct_cap) {
                        a.overflow = true;
                        std::unordered_map<std::string, int64_t>().swap(a.counts);
                        continue;
                    }
                    a.counts.emplace(std::move(s), 1);
                }
            }
        };
        if (threads > 1 && tbl->num_rows() * (int64_t)n >= (int64_t{1} << 16)) {
            for (size_t k = 0; k < n; ++k)
                for (const auto& ch : tbl->column((int)k)->chunks()) prepare_parallel_format(*ch);
            std::atomic<size_t> next{0};
            auto work = [&] {
                std::optional<ExactFloats> ef;   // thread-local: hand it on
                if (exact_floats) ef.emplace();
                for (size_t k; (k = next.fetch_add(1)) < n;) summarize_column(k);
            };
            std::vector<std::thread> pool;
            for (int t = 1; t < threads; ++t) pool.emplace_back(work);
            work();
            for (auto& t : pool) t.join();
        } else {
            for (size_t k = 0; k < n; ++k) summarize_column(k);
        }
    }
    if (cancelled) return kExportCanceled;
    // A stream that failed part-way (a malformed record, a truncated file)
    // must not be summarised as if the rows read so far were the whole table.
    if (!src.read_status().ok())
        return shorten_reader_error(src.read_status().ToString());

    for (size_t k = 0; k < n; ++k) {
        Acc& a = acc[k];
        ColumnSummary& cs = (*out)[k];
        cs.count = a.count;
        cs.nulls = a.nulls;
        cs.s_min = std::move(a.s_min);
        cs.s_max = std::move(a.s_max);
        if (cs.numeric) {
            const auto& type = schema->field(opt.cols[k])->type();
            // A column of NaN alone has neither.
            cs.min  = a.d_min <= a.d_max ? a.d_min : std::numeric_limits<double>::quiet_NaN();
            cs.max  = a.d_min <= a.d_max ? a.d_max : std::numeric_limits<double>::quiet_NaN();
            if (a.whole && a.i_min <= a.i_max) {
                auto text = [&](int64_t v) {
                    return a.whole_u64 ? std::to_string((uint64_t)v ^ (1ULL << 63)) : std::to_string(v);
                };
                cs.min_count = text(a.i_min);
                cs.max_count = text(a.i_max);
                cs.min_text = cs.temporal ? temporal_text(a.i_min, type) : cs.min_count;
                cs.max_text = cs.temporal ? temporal_text(a.i_max, type) : cs.max_count;
            }
            if (a.decimal_any) {
                const int scale = static_cast<const arrow::DecimalType&>(*type).scale();
                cs.min_text = a.dec_min.ToString(scale);
                cs.max_text = a.dec_max.ToString(scale);
            }
            cs.sum  = (double)a.sum;
            cs.mean = a.count ? (double)(a.sum / (long double)a.count) : 0;
            // n - 1 in the denominator, as R's sd() and pandas' std().
            if (a.w_n >= 2) {
                cs.std = (double)std::sqrt(a.w_m2 / (long double)(a.w_n - 1));
                cs.has_std = true;
            }
        }
        // Percentiles by linear interpolation between the closest ranks (R's
        // type 7, NumPy's and pandas' default).
        if (!a.sample.empty()) {
            auto& v = a.sample;
            std::sort(v.begin(), v.end());
            if (opt.hist_bins > 0) cs.hist = histogram_bins(v, cs.min, cs.max, opt.hist_bins);
            for (double p : opt.percentiles) {
                const double h = (double)(v.size() - 1) * p / 100.0;
                const size_t lo = (size_t)std::floor(h);
                const size_t hi = std::min(lo + 1, v.size() - 1);
                cs.percentiles.push_back(between(v[lo], v[hi], h - (double)lo));
            }
            cs.percentiles_sampled = a.sample_seen > (int64_t)v.size();
            std::vector<double>().swap(v);
        }
        if (!a.track || a.overflow) continue;
        cs.distinct = (int64_t)a.counts.size();
        if (!opt.value_counts) continue;
        cs.values.reserve(a.counts.size() + 1);
        for (auto& [v, c] : a.counts) cs.values.push_back({v, c, false});
        std::unordered_map<std::string, int64_t>().swap(a.counts);
        if (a.nulls) cs.values.push_back({"", a.nulls, true});
        auto as_num = [](const std::string& v) {
            char* end = nullptr;
            double d = std::strtod(v.c_str(), &end);
            return (end && !*end && !v.empty()) ? d : std::numeric_limits<double>::quiet_NaN();
        };
        const bool numeric = cs.numeric;
        std::sort(cs.values.begin(), cs.values.end(),
                  [&](const ValueCount& x, const ValueCount& y) {
            if (x.count != y.count) return x.count > y.count;
            if (x.null != y.null) return y.null;            // null last among equals
            if (numeric) {
                double p = as_num(x.value), q = as_num(y.value);
                if (p < q) return true;
                if (q < p) return false;
            }
            return x.value < y.value;
        });
    }
    return "";
}

std::string format_temporal_value(double v, const std::shared_ptr<arrow::DataType>& t) {
    return std::isfinite(v) ? temporal_text((int64_t)std::llround(v), t) : "";
}
