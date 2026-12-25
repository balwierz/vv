// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// --filter expressions, --select, and region modifiers.

#include "internal.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>

// ── Simple value-predicate filter (--filter) ─────────────────────────────────
//
// Grammar:
//   filter   := clause ( OR  clause )*
//   clause   := term   ( AND term   )*
//   term     := NOT term | ( filter ) | atom
//   atom     := IDENT OP ( LITERAL | IDENT ) | IDENT in (…) | IDENT is null | …
//   OP       := == | != | < | <= | > | >=
//   LITERAL  := int | float | "double-quoted" | 'single-quoted'
//
// Case-insensitive AND / OR / NOT. Strings may contain anything but the
// surrounding quote (no escapes). The parser returns an OR of ANDs whatever
// the grouping (Dnf below).
//
// The expression is evaluated per row over a Table whose column order
// matches the source's full schema, so atoms reference columns by their
// schema field index (resolved at parse time from the column name).
// (FilterAtom + FilterExpr are defined in vv/vvcore.hpp, included near the top.)

// Token for a backtick-quoted name with no closing backtick.
static constexpr const char kFilterBadBacktick[] = "\x01`";
// Likewise for a string literal with no closing quote.
static constexpr const char kFilterBadQuote[] = "\x01'";

// A column-name token: a bare word, or `name` with its backticks removed.
static bool filter_is_backticked(const std::string& t) {
    return t.size() >= 2 && t.front() == '`' && t.back() == '`';
}
static std::string filter_column_name(const std::string& t) {
    return filter_is_backticked(t) ? t.substr(1, t.size() - 2) : t;
}

static std::vector<std::string> filter_tokenize(const std::string& s) {
    std::vector<std::string> toks;
    size_t i = 0;
    while (i < s.size()) {
        if (std::isspace((unsigned char)s[i])) { ++i; continue; }
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i++];
            std::string lit = std::string(1, q);
            while (i < s.size() && s[i] != q) lit += s[i++];
            if (i >= s.size()) { toks.push_back(kFilterBadQuote); break; }
            lit += s[i++];                    // closing quote
            toks.push_back(lit);
            continue;
        }
        // `name`: a column name that is not a bare word — it has a space or
        // operator characters (`Sample ID`, `End)`). A doubled backtick
        // stands for one inside it. The token keeps the backticks so the
        // parser can tell it from a word; an unterminated one is lexed as
        // kFilterBadBacktick.
        if (s[i] == '`') {
            std::string name = "`";
            bool closed = false;
            for (++i; i < s.size(); ++i) {
                if (s[i] != '`') { name += s[i]; continue; }
                if (i + 1 < s.size() && s[i + 1] == '`') { name += '`'; ++i; continue; }
                ++i; closed = true; break;
            }
            toks.push_back(closed ? name + "`" : std::string(kFilterBadBacktick));
            continue;
        }
        // `in (...)` punctuation, each its own token.
        if (s[i]=='(' || s[i]==')' || s[i]==',') {
            toks.push_back(std::string(1, s[i++]));
            continue;
        }
        // Operator characters as a chunk: == != < <= > >= ~ !~
        if (s[i]=='='||s[i]=='!'||s[i]=='<'||s[i]=='>'||s[i]=='~') {
            std::string op(1, s[i++]);
            // '!' pairs with '=' (!=) and with '~' (!~); the others only '='.
            if (i < s.size() && (s[i]=='=' || (op=="!" && s[i]=='~')))
                op += s[i++];
            toks.push_back(op);
            continue;
        }
        // Bare word: identifier or numeric literal. The terminator set must
        // include the new punctuation, or `Gene~"BRCA"` lexes as one word
        // `Gene~` and `in("A","B")` as a single token.
        std::string w;
        while (i < s.size() && !std::isspace((unsigned char)s[i])
               && s[i]!='"' && s[i]!='\'' && s[i]!='`'
               && s[i]!='=' && s[i]!='!' && s[i]!='<' && s[i]!='>'
               && s[i]!='~' && s[i]!='(' && s[i]!=')' && s[i]!=',')
            w += s[i++];
        if (!w.empty()) toks.push_back(w);
    }
    return toks;
}

// A column name as a filter token: bare when it is a plain identifier that is
// not a filter keyword, else in backticks with any backtick doubled.
std::string filter_quote_name(const std::string& name) {
    static const char* const kWords[] = {"and", "or", "not", "is", "null", "in",
        "contains", "startswith", "endswith", "has", "lacks"};
    bool bare = !name.empty() && (std::isalpha((unsigned char)name[0]) || name[0] == '_');
    for (char c : name)
        if (!(std::isalnum((unsigned char)c) || c == '_' || c == '.')) { bare = false; break; }
    std::string lower;
    for (char c : name) lower += (char)std::tolower((unsigned char)c);
    for (const char* w : kWords) if (lower == w) bare = false;
    if (bare) return name;
    std::string q = "`";
    for (char c : name) { q += c; if (c == '`') q += '`'; }
    return q + "`";
}

// Whether the filter has an OR outside parentheses, quoted strings and
// `names`: it needs parentheses before a condition is ANDed to it.
static bool filter_has_or(const std::string& s) {
    auto boundary = [](char c) {
        return std::isspace((unsigned char)c) || c == '"' || c == '\'' || c == '`' ||
               c == '(' || c == ')';
    };
    size_t i = 0;
    int depth = 0;
    while (i < s.size()) {
        char c = s[i];
        if (c == '"' || c == '\'') {                    // quoted literal
            size_t e = s.find(c, i + 1);
            i = e == std::string::npos ? s.size() : e + 1;
            continue;
        }
        if (c == '`') {                                 // `name`, `` inside
            for (++i; i < s.size(); ++i) {
                if (s[i] != '`') continue;
                if (i + 1 < s.size() && s[i + 1] == '`') { ++i; continue; }
                ++i; break;
            }
            continue;
        }
        if (c == '(') ++depth;
        if (c == ')' && depth > 0) --depth;
        if (depth == 0 && i + 2 <= s.size() && (i == 0 || boundary(s[i - 1])) &&
            std::tolower((unsigned char)s[i]) == 'o' &&
            std::tolower((unsigned char)s[i + 1]) == 'r' &&
            (i + 2 == s.size() || boundary(s[i + 2])))
            return true;
        ++i;
    }
    return false;
}

std::string filter_both(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return a + b;
    const auto side = [](const std::string& f) { return filter_has_or(f) ? "(" + f + ")" : f; };
    return side(a) + " AND " + side(b);
}

static bool filter_parse_op(const std::string& t, FilterAtom::Op* op) {
    if (t == "==") { *op = FilterAtom::Eq; return true; }
    if (t == "!=") { *op = FilterAtom::Ne; return true; }
    if (t == "<")  { *op = FilterAtom::Lt; return true; }
    if (t == "<=") { *op = FilterAtom::Le; return true; }
    if (t == ">")  { *op = FilterAtom::Gt; return true; }
    if (t == ">=") { *op = FilterAtom::Ge; return true; }
    if (t == "~")  { *op = FilterAtom::Match;    return true; }
    if (t == "!~") { *op = FilterAtom::NotMatch; return true; }
    return false;
}


// Case-insensitive token compare, used for the word operators and AND / OR.
static bool filter_tok_is(const std::string& a, const char* b) {
    if (a.size() != std::strlen(b)) return false;
    for (size_t k = 0; k < a.size(); ++k)
        if (std::tolower((unsigned char)a[k]) != std::tolower((unsigned char)b[k]))
            return false;
    return true;
}

// Strip surrounding quotes from a literal token, if present.
static std::string filter_unquote(const std::string& lit) {
    if (lit.size() >= 2 && (lit.front() == '"' || lit.front() == '\'')
        && lit.front() == lit.back())
        return lit.substr(1, lit.size() - 2);
    return lit;
}

// The whole text of a small list file, decompressed (by its content).
static std::string read_text_file(const std::string& path, std::string* text) {
    auto rf = arrow::io::ReadableFile::Open(path);
    if (!rf.ok()) return rf.status().message();
    std::shared_ptr<arrow::io::InputStream> in;
    if (auto e = decode_stream(sniff_file_codec(*rf), *rf, &in); !e.empty()) return e;
    for (;;) {
        auto buf = in->Read(1 << 20);
        if (!buf.ok()) return buf.status().message();
        if ((*buf)->size() == 0) return "";
        text->append(reinterpret_cast<const char*>((*buf)->data()), (size_t)(*buf)->size());
    }
}

// The members of `col in @path`: one value per line — the line's first
// tab-separated field, trimmed; blank lines skipped. Returns "" or an error.
static std::string read_filter_set_file(const std::string& path,
                                        std::vector<std::string>* out) {
    std::string text;
    if (auto e = read_text_file(path, &text); !e.empty())
        return "cannot read '" + path + "' for 'in @': " + e;
    size_t p = 0;
    while (p < text.size()) {
        size_t nl = text.find('\n', p);
        std::string line = text.substr(p, (nl == std::string::npos ? text.size() : nl) - p);
        p = (nl == std::string::npos) ? text.size() : nl + 1;
        if (auto tab = line.find('\t'); tab != std::string::npos) line.resize(tab);
        while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
        size_t lead = 0;
        while (lead < line.size() && std::isspace((unsigned char)line[lead])) ++lead;
        if (lead) line.erase(0, lead);
        if (!line.empty()) out->push_back(std::move(line));
    }
    return "";
}

// Days from 1970-01-01 to y-m-d (proleptic Gregorian; Howard Hinnant's
// days_from_civil).
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

// A date / time literal as a temporal column stores it: days (date32),
// milliseconds (date64) or the timestamp's unit since the epoch. Accepts
// YYYY-MM-DD, optionally followed by [ T]HH:MM[:SS[.fraction]] and a zone
// (Z or ±HH:MM / ±HHMM); a date alone is midnight. A literal with a zone is
// converted to UTC (how Arrow stores a timestamp); one without is taken as
// written. False if `lit` is not such a literal or `type` is not a date /
// timestamp.
static bool parse_temporal_literal(const std::string& lit, const arrow::DataType& type,
                                   int64_t* out) {
    int Y, M, D, h = 0, mi = 0, sec = 0, n = 0;
    if (std::sscanf(lit.c_str(), "%4d-%2d-%2d%n", &Y, &M, &D, &n) != 3 || n != 10) return false;
    if (M < 1 || M > 12 || D < 1 || D > 31) return false;
    size_t p = 10;
    int64_t frac_ns = 0, offset_s = 0;
    if (p < lit.size() && (lit[p] == ' ' || lit[p] == 'T')) {
        int m2 = 0;
        if (std::sscanf(lit.c_str() + p + 1, "%2d:%2d%n", &h, &mi, &m2) != 2 || m2 != 5) return false;
        p += 1 + 5;
        if (p < lit.size() && lit[p] == ':') {
            int m3 = 0;
            if (std::sscanf(lit.c_str() + p + 1, "%2d%n", &sec, &m3) != 1 || m3 != 2) return false;
            p += 3;
            if (p < lit.size() && lit[p] == '.') {
                ++p;
                int digits = 0;
                while (p < lit.size() && std::isdigit((unsigned char)lit[p])) {
                    if (digits < 9) { frac_ns = frac_ns * 10 + (lit[p] - '0'); ++digits; }
                    ++p;
                }
                if (digits == 0) return false;
                for (; digits < 9; ++digits) frac_ns *= 10;
            }
        }
        if (h > 23 || mi > 59 || sec > 60) return false;
    }
    if (p < lit.size()) {
        if (lit[p] == 'Z' && p + 1 == lit.size()) {
            ++p;
        } else if ((lit[p] == '+' || lit[p] == '-')) {
            int oh = 0, om = 0, m4 = 0;
            const char* z = lit.c_str() + p + 1;
            if (std::sscanf(z, "%2d:%2d%n", &oh, &om, &m4) == 2 && m4 == 5) {}
            else if (std::sscanf(z, "%2d%2d%n", &oh, &om, &m4) == 2 && m4 == 4) {}
            else return false;
            offset_s = (lit[p] == '+' ? 1 : -1) * (oh * 3600 + om * 60);
            p += 1 + m4;
        }
        if (p != lit.size()) return false;
    }
    const int64_t days = days_from_civil(Y, (unsigned)M, (unsigned)D);
    const int64_t secs = days * 86400 + h * 3600 + mi * 60 + sec - offset_s;
    switch (type.id()) {
        case arrow::Type::DATE32:
            if (days < INT32_MIN || days > INT32_MAX) return false;
            *out = days;
            return true;
        case arrow::Type::DATE64:
            return !__builtin_mul_overflow(days, (int64_t)86400000, out);
        case arrow::Type::TIMESTAMP: {
            // A literal outside the unit's int64 range (year 2262+ in ns) is
            // not representable: reject it rather than overflow.
            int64_t scale = 1, frac = 0;
            switch (static_cast<const arrow::TimestampType&>(type).unit()) {
                case arrow::TimeUnit::SECOND: break;
                case arrow::TimeUnit::MILLI:  scale = 1000;       frac = frac_ns / 1000000; break;
                case arrow::TimeUnit::MICRO:  scale = 1000000;    frac = frac_ns / 1000;    break;
                case arrow::TimeUnit::NANO:   scale = 1000000000; frac = frac_ns;           break;
            }
            int64_t v;
            if (__builtin_mul_overflow(secs, scale, &v) || __builtin_add_overflow(v, frac, &v))
                return false;
            *out = v;
            return true;
        }
        default: return false;
    }
}

bool is_date_or_timestamp(const arrow::DataType& t) {
    return t.id() == arrow::Type::DATE32 || t.id() == arrow::Type::DATE64 ||
           t.id() == arrow::Type::TIMESTAMP;
}

bool is_text_type(arrow::Type::type id) {
    return id == arrow::Type::STRING || id == arrow::Type::LARGE_STRING || id == arrow::Type::STRING_VIEW ||
           id == arrow::Type::BINARY || id == arrow::Type::LARGE_BINARY || id == arrow::Type::BINARY_VIEW ||
           id == arrow::Type::FIXED_SIZE_BINARY;
}

// What a column's cells (dictionary values included) are to a filter.
enum class FilterCol {
    Text,       // strings, binary (its bytes)
    Int,        // integers
    Real,       // floats, decimals
    Date,       // dates and timestamps: a date literal
    Time,       // time of day, duration: the stored count
    Bool,
    Null,       // no cell has a value: any test is allowed, none matches
    Other,      // structs, maps, lists of those, …: only `is null`
};

// A list column's values as a field of the column's name; `f` itself for
// another type. A test of a list is a test of its values.
static std::shared_ptr<arrow::Field> filter_element_field(const std::shared_ptr<arrow::Field>& f) {
    switch (f->type()->id()) {
        case arrow::Type::LIST:
        case arrow::Type::LARGE_LIST:
        case arrow::Type::FIXED_SIZE_LIST:
        case arrow::Type::LIST_VIEW:
        case arrow::Type::LARGE_LIST_VIEW: return f->type()->field(0)->WithName(f->name());
        default:                           return f;
    }
}

static FilterCol filter_column_kind(const arrow::Field& f) {
    const auto id = display_type(f);
    if (is_text_type(id)) return FilterCol::Text;
    if (arrow::is_integer(id)) return FilterCol::Int;
    if (arrow::is_floating(id) || id == arrow::Type::DECIMAL128 || id == arrow::Type::DECIMAL256)
        return FilterCol::Real;
    if (id == arrow::Type::DATE32 || id == arrow::Type::DATE64 || id == arrow::Type::TIMESTAMP)
        return FilterCol::Date;
    if (id == arrow::Type::TIME32 || id == arrow::Type::TIME64 || id == arrow::Type::DURATION)
        return FilterCol::Time;
    if (id == arrow::Type::BOOL) return FilterCol::Bool;
    if (id == arrow::Type::NA)   return FilterCol::Null;
    return FilterCol::Other;
}

// The type of a column's cells, a dictionary's values.
static const arrow::DataType& filter_value_type(const arrow::Field& f) {
    const auto& t = *f.type();
    return t.id() == arrow::Type::DICTIONARY ? *static_cast<const arrow::DictionaryType&>(t).value_type() : t;
}

static bool filter_eq_ci(const std::string& a, const char* b) {
    if (a.size() != std::strlen(b)) return false;
    for (size_t k = 0; k < a.size(); ++k)
        if (std::tolower((unsigned char)a[k]) != std::tolower((unsigned char)b[k])) return false;
    return true;
}

// `text` as a value of a column that does not hold text: a number, a date in
// the column's unit (or, unless `quoted`, the integer it stores for one), or
// true / false as 1 / 0. Returns "" or why it is none.
static std::string filter_value(const std::string& text, bool quoted, const arrow::Field& f, NumberLiteral* v) {
    const auto& type = filter_value_type(f);
    const std::string col = "'" + f.name() + "'";
    switch (filter_column_kind(f)) {
        case FilterCol::Bool:
            v->kind = NumberLiteral::Int;
            if (filter_eq_ci(text, "true"))  { v->i = 1; return ""; }
            if (filter_eq_ci(text, "false")) { v->i = 0; return ""; }
            return "boolean column " + col + " compares with true or false, not '" + text + "'";
        case FilterCol::Date:
            v->kind = NumberLiteral::Int;
            if (parse_temporal_literal(text, type, &v->i)) return "";
            if (!quoted && parse_number(text, v) && v->kind == NumberLiteral::Int) return "";
            return "'" + text + "' is not a date / time (YYYY-MM-DD[ HH:MM[:SS[.fff]]][Z|±HH:MM]) "
                   "within the range of " + type.ToString() + " column " + col;
        case FilterCol::Time:
            if (parse_number(text, v)) return "";
            return "'" + text + "' is not a number; column " + col + " is " + type.ToString() +
                   ", compared as the count it stores";
        default:
            if (parse_number(text, v)) return "";
            return "'" + text + "' is not a number; column " + col + " is " + type_label(*f.type());
    }
}

// The scale of a decimal type; false for another type.
static bool decimal_scale(const arrow::DataType& t, int* scale) {
    if (t.id() != arrow::Type::DECIMAL128 && t.id() != arrow::Type::DECIMAL256) return false;
    *scale = static_cast<const arrow::DecimalType&>(t).scale();
    return true;
}

// `s` (a number parse_number takes: digits, a point, an exponent) for a
// decimal column of `scale`.
static DecimalLiteral decimal_literal(std::string_view s, int scale) {
    DecimalLiteral out;
    const bool neg = !s.empty() && s[0] == '-';
    if (!s.empty() && (s[0] == '-' || s[0] == '+')) s.remove_prefix(1);
    std::string digits;                        // without leading zeros
    int64_t exp = 0;                           // the value is digits * 10^exp
    bool point = false;
    size_t p = 0;
    for (; p < s.size() && s[p] != 'e' && s[p] != 'E'; ++p) {
        if (s[p] == '.') { point = true; continue; }
        if (point) --exp;
        if (s[p] != '0' || !digits.empty()) digits += s[p];
    }
    if (p < s.size()) {
        const bool down = p + 1 < s.size() && s[p + 1] == '-';
        int64_t e = 0;
        for (++p; p < s.size(); ++p)
            if (s[p] >= '0' && s[p] <= '9') e = std::min<int64_t>(e * 10 + (s[p] - '0'), 1000000000);
        exp += down ? -e : e;
    }
    if (digits.empty()) return out;            // zero
    const int64_t shift = exp + scale;
    bool rest = false;                         // digits below the column's last one
    if (shift < 0) {
        const size_t keep = (int64_t)digits.size() > -shift ? digits.size() - (size_t)-shift : 0;
        rest = digits.find_first_not_of('0', keep) != std::string::npos;
        digits.resize(keep);
    }
    if ((int64_t)digits.size() + std::max<int64_t>(shift, 0) > arrow::Decimal256Type::kMaxPrecision) {
        out.beyond = neg ? -1 : 1;
        return out;
    }
    if (shift > 0) digits.append((size_t)shift, '0');
    if (!digits.empty()) {
        auto v = arrow::Decimal256::FromString(digits);
        if (!v.ok()) { out.beyond = neg ? -1 : 1; return out; }
        out.floor = *v;
    }
    if (neg) {
        out.floor.Negate();
        if (rest) out.floor -= arrow::Decimal256(1);
    }
    out.above = rest;
    return out;
}

// A decimal cell as its unscaled integer.
static bool decimal_cell(const arrow::Array& a, int64_t i, arrow::Decimal256* out) {
    if (a.type_id() == arrow::Type::DECIMAL128) {
        *out = arrow::Decimal256(arrow::Decimal128(static_cast<const arrow::Decimal128Array&>(a).GetValue(i)));
        return true;
    }
    if (a.type_id() == arrow::Type::DECIMAL256) {
        *out = arrow::Decimal256(static_cast<const arrow::Decimal256Array&>(a).GetValue(i));
        return true;
    }
    return false;
}

// How an integer compares with a double, exactly: -1, 0 or 1. (As doubles,
// integers past 2^53 equal their neighbours.)
template <typename I>
static int compare_int_double(I v, double d) {
    constexpr double top = std::is_signed_v<I> ? 9223372036854775808.0 : 18446744073709551616.0;
    if (d >= top) return -1;
    if (d < (std::is_signed_v<I> ? -top : 0.0)) return 1;
    const double whole = std::trunc(d);
    const I w = (I)whole;
    if (v != w) return v < w ? -1 : 1;
    return d > whole ? -1 : d < whole ? 1 : 0;
}

// Hash an In / NotIn atom's members once, so a row costs one lookup instead
// of a scan of the list. On a column of numbers, dates or booleans a member
// that is none is an error; in a file (`from_file`: often with a header line)
// only when every line is.
static std::string hash_filter_set(FilterAtom* a, const arrow::Field& field, bool from_file) {
    const FilterCol kind = filter_column_kind(field);
    if (kind == FilterCol::Text || kind == FilterCol::Null) {
        a->set_text = std::make_shared<std::unordered_set<std::string>>(a->set_lits.begin(), a->set_lits.end());
        return "";
    }
    auto num  = std::make_shared<std::unordered_set<double>>();
    auto ints = std::make_shared<std::unordered_set<int64_t>>();
    auto past = std::make_shared<std::unordered_set<uint64_t>>();
    const auto id = filter_value_type(field).id();
    int scale = 0;
    const bool decimal = decimal_scale(filter_value_type(field), &scale);
    auto decs = std::make_shared<std::vector<arrow::Decimal256>>();
    std::string first_err;
    size_t good = 0;
    for (const auto& m : a->set_lits) {
        NumberLiteral v;
        if (std::string e = filter_value(m, false, field, &v); !e.empty()) {
            if (!from_file) return e;
            if (first_err.empty()) first_err = e;
            continue;
        }
        ++good;
        if (decimal) {
            const DecimalLiteral l = decimal_literal(m, scale);
            if (!l.beyond && !l.above) decs->push_back(l.floor);    // else no cell equals it
            continue;
        }
        double d = v.as_double();
        // As the cells: a float32 / float16 column holds the rounded value.
        if (id == arrow::Type::FLOAT)      d = (float)d;
        if (id == arrow::Type::HALF_FLOAT) d = round_to_half(d);
        // An integer no double equals is no cell of a double column.
        const bool exact = v.kind == NumberLiteral::Double || id != arrow::Type::DOUBLE ||
                           (v.kind == NumberLiteral::Int ? compare_int_double(v.i, d) : compare_int_double(v.u, d)) == 0;
        if (exact) num->insert(d);
        if (v.kind == NumberLiteral::Int)       ints->insert(v.i);
        else if (v.kind == NumberLiteral::UInt) past->insert(v.u);
        else if (d == std::floor(d)) {                      // 1e3, 100.0
            if (d >= -9223372036854775808.0 && d < 9223372036854775808.0) ints->insert((int64_t)d);
            else if (d > 0 && d < 18446744073709551616.0)                 past->insert((uint64_t)d);
        }
    }
    if (good == 0) return first_err;
    a->set_num  = std::move(num);
    a->set_int  = std::move(ints);
    a->set_uint = std::move(past);
    if (decimal) {
        std::sort(decs->begin(), decs->end());
        a->set_dec = std::move(decs);
    }
    return "";
}

static void set_number(FilterAtom* a, const NumberLiteral& v) {
    a->kind = v.kind == NumberLiteral::Int  ? FilterAtom::K_Int
            : v.kind == NumberLiteral::UInt ? FilterAtom::K_UInt : FilterAtom::K_Double;
    a->i_lit = v.i;
    a->u_lit = v.u;
    a->f_lit = v.d;
}

// A parsed filter: an OR of ANDs. Parentheses and `not` are worked out while
// parsing: `not` moves inwards to the conditions (not (a and b) = not a or
// not b), and an AND of ORs becomes the OR of their combinations.
using Dnf = std::vector<std::vector<FilterAtom>>;

namespace {

class FilterParser {
public:
    FilterParser(const std::vector<std::string>& t, const arrow::Schema& s, std::string* e)
        : toks(t), schema(s), err(e) {}

    bool parse(Dnf* out) {
        if (!parse_or(false, out)) return false;
        if (i_ == toks.size()) return true;
        *err = toks[i_] == ")" ? "a ')' without its '('" : "expected AND / OR, got '" + toks[i_] + "'";
        return false;
    }

private:
    const std::vector<std::string>& toks;
    const arrow::Schema&            schema;
    std::string*                    err;
    size_t                          i_ = 0;
    int                             depth_ = 0;

    bool at_word(const char* w) const { return i_ < toks.size() && filter_tok_is(toks[i_], w); }

    // Both, as an OR of ANDs. `l` and `r` with one clause each stay one.
    bool combine_and(Dnf* l, Dnf r) {
        constexpr size_t kMaxClauses = 1000;
        if (l->size() > 1 && r.size() > 1 && l->size() * r.size() > kMaxClauses) {
            *err = "the filter expands to more than 1000 combinations of its OR conditions "
                   "(`col in (a, b, c)` counts as one condition)";
            return false;
        }
        Dnf out;
        for (const auto& a : *l)
            for (const auto& b : r) {
                out.push_back(a);
                out.back().insert(out.back().end(), b.begin(), b.end());
            }
        *l = std::move(out);
        return true;
    }

    // `word`-separated parts, each read by `part`. Negated, an OR is an AND
    // of the negated parts and the other way round.
    template <typename Part>
    bool parse_list(const char* word, bool as_or, Part part, Dnf* out) {
        if (!part(out)) return false;
        while (at_word(word)) {
            if (++i_ >= toks.size()) {
                *err = "expected a condition after '" + toks[i_ - 1] + "'";
                return false;
            }
            Dnf more;
            if (!part(&more)) return false;
            if (as_or) for (auto& c : more) out->push_back(std::move(c));
            else if (!combine_and(out, std::move(more))) return false;
        }
        return true;
    }
    bool parse_or(bool neg, Dnf* out) {
        return parse_list("or", !neg, [&](Dnf* o) { return parse_and(neg, o); }, out);
    }
    bool parse_and(bool neg, Dnf* out) {
        return parse_list("and", neg, [&](Dnf* o) { return parse_term(neg, o); }, out);
    }

    // `not` starts a negated term, unless it is a column that is being tested.
    bool at_not() const {
        if (!at_word("not")) return false;
        if (schema.GetFieldIndex(toks[i_]) < 0 || i_ + 1 >= toks.size()) return true;
        FilterAtom::Op op;
        if (filter_parse_op(toks[i_ + 1], &op)) return false;
        for (const char* w : {"is", "in", "not", "contains", "startswith", "endswith", "has", "lacks"})
            if (filter_tok_is(toks[i_ + 1], w)) return false;
        return true;
    }

    bool parse_term(bool neg, Dnf* out) {
        const auto nested = [&](auto inner) {
            if (++depth_ > 200) { *err = "the filter is nested too deeply"; return false; }
            const std::string opener = toks[i_];
            if (++i_ >= toks.size()) { *err = "expected a condition after '" + opener + "'"; return false; }
            const bool ok = inner();
            --depth_;
            return ok;
        };
        if (at_not()) return nested([&] { return parse_term(!neg, out); });
        if (toks[i_] == "(")
            return nested([&] {
                if (!parse_or(neg, out)) return false;
                if (i_ < toks.size() && toks[i_] == ")") { ++i_; return true; }
                *err = i_ < toks.size() ? "expected AND, OR or ')', got '" + toks[i_] + "'"
                                        : std::string("a '(' without its ')'");
                return false;
            });
        FilterAtom a;
        if (!parse_atom(i_, &a, &i_)) return false;
        if (neg) negate(&a);
        out->clear();
        out->emplace_back().push_back(std::move(a));
        return true;
    }

    // The opposite test. Where one operator is the other's opposite it is
    // used: chunks are skipped by some of them. For a list, "a value equals"
    // and "a value differs" are no opposites.
    static void negate(FilterAtom* a) {
        static constexpr std::pair<FilterAtom::Op, FilterAtom::Op> kPairs[] = {
            {FilterAtom::IsNull, FilterAtom::NotNull},    {FilterAtom::Eq, FilterAtom::Ne},
            {FilterAtom::In, FilterAtom::NotIn},          {FilterAtom::Match, FilterAtom::NotMatch},
            {FilterAtom::Contains, FilterAtom::NotContains}};
        for (auto [x, y] : kPairs) {
            if (a->op != x && a->op != y) continue;
            if (x != FilterAtom::IsNull && (a->list || a->col2_idx >= 0)) break;
            a->op = a->op == x ? y : x;
            return;
        }
        a->negate = !a->negate;
    }

    // Make `a` compare with the column `name`, whose values must be of the
    // same kind.
    bool compare_with_column(const std::string& name, FilterCol kind, FilterAtom* a) {
        a->col2_idx = schema.GetFieldIndex(name);
        if (a->col2_idx < 0) { *err = "unknown column '" + name + "' in filter"; return false; }
        const auto left  = filter_element_field(schema.field(a->col_idx));
        const auto right = filter_element_field(schema.field(a->col2_idx));
        a->list = a->list || right != schema.field(a->col2_idx);
        a->kind = FilterAtom::K_None;
        const FilterCol other = filter_column_kind(*right);
        const auto number = [](FilterCol k) { return k == FilterCol::Int || k == FilterCol::Real; };
        const auto lasts  = [](const arrow::Field& f) { return filter_value_type(f).id() == arrow::Type::DURATION; };
        if (other != FilterCol::Other &&
            (kind == FilterCol::Null || other == FilterCol::Null || (number(kind) && number(other)) ||
             (kind == other && (kind != FilterCol::Time || lasts(*left) == lasts(*right)))))
            return true;
        *err = "columns " + filter_quote_name(schema.field(a->col_idx)->name()) + " (" +
               type_label(*schema.field(a->col_idx)->type()) + ") and " + filter_quote_name(name) + " (" +
               type_label(*schema.field(a->col2_idx)->type()) + ") do not compare";
        return false;
    }

    // One condition, at token `i`; `*next_out` is the token after it.
    bool parse_atom(size_t i, FilterAtom* out, size_t* next_out) {
        if (i + 2 > toks.size()) {
            *err = "expected '<column> <op> <value>' near token '" + toks[i] + "'";
            return false;
        }
            FilterAtom a;
        const std::string col = filter_column_name(toks[i]);
        a.col_idx = schema.GetFieldIndex(col);
        if (a.col_idx < 0) {
            *err = "unknown column '" + col + "' in filter";
            // A name with a space or operator characters splits into several
            // tokens; say how to write it.
            if (!filter_is_backticked(toks[i]) && i + 1 < toks.size())
                for (int f = 0; f < schema.num_fields(); ++f) {
                    const std::string& n = schema.field(f)->name();
                    if (n.rfind(col, 0) == 0 && n.size() > col.size()) {
                        *err += " (for a name like '" + n + "', write `" + n + "`)";
                        break;
                    }
                }
            return false;
        }
        // Word operators are operators only in operator position, so a column
        // genuinely named `in`, `is` or `contains` stays filterable.
        const std::string& opt = toks[i + 1];
        size_t next = 0;                       // index just past this atom
        const std::shared_ptr<arrow::Field> element = filter_element_field(schema.field(a.col_idx));
        const arrow::Field& field = *element;          // of a list: its values
        const FilterCol kind = filter_column_kind(field);
        a.list = element != schema.field(a.col_idx);
    
        // An operator the column's type has no answer for is an error; it
        // used to match no row.
        auto text_only = [&] {
            if (kind == FilterCol::Text || kind == FilterCol::Null) return true;
            *err = "'" + opt + "' tests text; column '" + col + "' is " + type_label(*schema.field(a.col_idx)->type());
            return false;
        };
        auto comparable = [&] {
            if (kind != FilterCol::Other) return true;
            *err = "column '" + col + "' is " + type_label(*schema.field(a.col_idx)->type()) +
                   ": only 'is null' and 'is not null' test it";
            return false;
        };
    
        auto need_literal = [&](size_t at, std::string* dst) {
            if (at >= toks.size()) {
                *err = "expected a value after '" + opt + "'";
                return false;
            }
            if (filter_is_backticked(toks[at])) {
                *err = toks[at] + " names a column; a value is a number or a "
                       "quoted string";
                return false;
            }
            *dst = filter_unquote(toks[at]);
            return true;
        };
    
        if (filter_tok_is(opt, "has") || filter_tok_is(opt, "lacks")) {
            // has / lacks NAME[,NAME…] — bits of an integer column (SAM FLAG):
            // has = every listed bit set, lacks = none set. A member is a
            // flag name or a number (4, 0x904).
            a.op = filter_tok_is(opt, "has") ? FilterAtom::Has : FilterAtom::Lacks;
            a.kind = FilterAtom::K_Int;
            if (!is_integer_type(field.type()->id())) {
                *err = "'" + opt + "' tests bits of an integer column; '" + col +
                       "' is " + type_label(*schema.field(a.col_idx)->type());
                return false;
            }
            size_t p = i + 2;
            int64_t mask = 0;
            for (;;) {
                if (p >= toks.size()) { *err = "expected a flag after '" + opt + "'"; return false; }
                const std::string& t = toks[p];
                int64_t bit = -1;
                for (const auto& [nm, v] : kSamFlagNames)
                    if (filter_tok_is(t, nm)) { bit = v; break; }
                if (bit < 0) {
                    try {
                        size_t used = 0;
                        long long v = std::stoll(t, &used, 0);   // 4, 0x904
                        if (used == t.size() && v >= 0) bit = v;
                    } catch (...) {}
                }
                if (bit < 0) {
                    std::string names;
                    for (const auto& [nm, v] : kSamFlagNames) names += std::string(names.empty() ? "" : " ") + nm;
                    *err = "unknown flag '" + t + "' after '" + opt +
                           "' (a number, or one of: " + names + ")";
                    return false;
                }
                mask |= bit;
                if (p + 1 < toks.size() && toks[p + 1] == ",") { p += 2; continue; }
                break;
            }
            a.i_lit = mask;
            next = p + 1;
        } else if (filter_tok_is(opt, "is")) {
            // is null | is not null
            if (i + 2 < toks.size() && filter_tok_is(toks[i+2], "null")) {
                a.op = FilterAtom::IsNull; a.kind = FilterAtom::K_None;
                next = i + 3;
            } else if (i + 3 < toks.size() && filter_tok_is(toks[i+2], "not")
                       && filter_tok_is(toks[i+3], "null")) {
                a.op = FilterAtom::NotNull; a.kind = FilterAtom::K_None;
                next = i + 4;
            } else {
                *err = "expected 'is null' or 'is not null'";
                return false;
            }
        } else if (filter_tok_is(opt, "in") ||
                   (filter_tok_is(opt, "not") && i + 2 < toks.size() &&
                    filter_tok_is(toks[i+2], "in"))) {
            // in (a, b, c) | not in (a, b, c) | [not] in @file
            if (!comparable()) return false;
            bool negate = filter_tok_is(opt, "not"), from_file = false;
            size_t p = i + (negate ? 3 : 2);
            a.op   = negate ? FilterAtom::NotIn : FilterAtom::In;
            a.kind = FilterAtom::K_String;
            // in (a, b, c), or in @path / in @"path with spaces": the members
            // come from a file (read_filter_set_file).
            if (p < toks.size() && !toks[p].empty() && toks[p][0] == '@') {
                std::string path = toks[p].substr(1);
                if (path.empty() && p + 1 < toks.size()) path = filter_unquote(toks[++p]);
                if (path.empty()) { *err = "expected a file after 'in @'"; return false; }
                if (auto ferr = read_filter_set_file(path, &a.set_lits); !ferr.empty()) {
                    *err = ferr;
                    return false;
                }
                if (a.set_lits.empty()) { *err = "'" + path + "' lists no values for 'in @'"; return false; }
                from_file = true;
                next = p + 1;
            } else {
                if (p >= toks.size() || toks[p] != "(") {
                    *err = "expected '(' or '@file' after 'in'";
                    return false;
                }
                ++p;
                while (p < toks.size() && toks[p] != ")") {
                    if (toks[p] == ",") { ++p; continue; }
                    if (filter_is_backticked(toks[p])) {
                        *err = toks[p] + " names a column; 'in' takes values";
                        return false;
                    }
                    a.set_lits.push_back(filter_unquote(toks[p]));
                    ++p;
                }
                if (p >= toks.size()) { *err = "unterminated 'in (' list"; return false; }
                if (a.set_lits.empty()) { *err = "'in ()' needs at least one value"; return false; }
                next = p + 1;                      // past ')'
            }
            if (std::string e = hash_filter_set(&a, field, from_file); !e.empty()) { *err = e; return false; }
        } else if (filter_tok_is(opt, "contains") ||
                   filter_tok_is(opt, "startswith") ||
                   filter_tok_is(opt, "endswith")) {
            a.op = filter_tok_is(opt, "contains")   ? FilterAtom::Contains
                 : filter_tok_is(opt, "startswith") ? FilterAtom::StartsWith
                                                    : FilterAtom::EndsWith;
            a.kind = FilterAtom::K_String;
            if (!text_only()) return false;
            if (!need_literal(i + 2, &a.s_lit)) return false;
            next = i + 3;
        } else if (filter_parse_op(opt, &a.op)) {
            if (i + 2 >= toks.size()) {
                *err = "expected a value after '" + opt + "'";
                return false;
            }
            const std::string& lit = toks[i+2];
            if (a.op == FilterAtom::Match || a.op == FilterAtom::NotMatch) {
                if (filter_is_backticked(lit)) {
                    *err = lit + " names a column; '" + opt + "' takes a quoted pattern";
                    return false;
                }
                if (!text_only()) return false;
                // The pattern is always text, never a number.
                a.kind  = FilterAtom::K_String;
                a.s_lit = filter_unquote(lit);
                try { std::regex probe(a.s_lit, std::regex::ECMAScript); (void)probe; }
                catch (const std::regex_error& e) {
                    *err = "bad regex '" + a.s_lit + "': " + e.what();
                    return false;
                }
            } else {
                if (!comparable()) return false;
                const bool quoted = lit.size() >= 2 && (lit.front() == '"' || lit.front() == '\'') &&
                                    lit.front() == lit.back();
                const std::string value = filter_unquote(lit);
                // The other side: a column when it is in backticks, or a bare
                // word that is no value of this column but names another one.
                bool is_column = filter_is_backticked(lit);
                if (!is_column && !quoted && kind != FilterCol::Null && schema.GetFieldIndex(lit) >= 0) {
                    NumberLiteral probe;
                    is_column = kind == FilterCol::Text ? !parse_number(lit, &probe)
                                                        : !filter_value(lit, false, field, &probe).empty();
                }
                if (is_column) {
                    if (!compare_with_column(filter_column_name(lit), kind, &a)) return false;
                    *next_out = i + 3;
                    *out = std::move(a);
                    return true;
                }
                if (kind == FilterCol::Text && !quoted) {
                    // A bare number against text (`CHROM == 1` against "1"):
                    // == / != compare the text written; an ordering would
                    // compare text, so it is asked for with quotes, as any
                    // other word is (it could be meant for a column).
                    const bool numberish = std::isdigit((unsigned char)lit[0]) ||
                                           (lit.size() > 1 && std::strchr("+-.", lit[0]));
                    NumberLiteral number;
                    if (numberish && a.op != FilterAtom::Eq && a.op != FilterAtom::Ne &&
                        parse_number(value, &number)) {
                        *err = "column '" + col + "' holds text, so '" + opt + " " + lit +
                               "' cannot compare it as a number (a text comparison, where 9 is above 10, "
                               "needs quotes: " + filter_quote_name(col) + " " + opt + " \"" + lit + "\")";
                        return false;
                    }
                    if (!numberish || (a.op != FilterAtom::Eq && a.op != FilterAtom::Ne)) {
                        *err = "column '" + col + "' holds text; quote the value to compare it "
                               "as text: " + filter_quote_name(col) + " " + opt + " \"" + lit + "\"";
                        return false;
                    }
                }
                NumberLiteral v;
                if (kind == FilterCol::Text || kind == FilterCol::Null) {
                    a.kind  = FilterAtom::K_String;
                    a.s_lit = value;
                } else if (std::string e = filter_value(value, quoted, field, &v); !e.empty()) {
                    *err = e;
                    return false;
                } else {
                    set_number(&a, v);
                    if (int scale; decimal_scale(filter_value_type(field), &scale))
                        a.dec_lit = std::make_shared<DecimalLiteral>(decimal_literal(value, scale));
                }
            }
            next = i + 3;
        } else {
            *err = "expected an operator (== != < <= > >= ~ !~ contains "
                   "startswith endswith in 'is null' has lacks), got '" + opt + "'";
            return false;
        }
        *next_out = next;
        *out = std::move(a);
        return true;
    }
};

}  // namespace

// Parse the user's `--filter` expression. Returns true on success and
// populates `out`. On failure, writes a human-readable reason to `err`.
bool parse_filter_expr(const std::string& expr,
                              const arrow::Schema& schema,
                              FilterExpr* out, std::string* err) {
    out->groups.clear();
    const auto toks = filter_tokenize(expr);
    if (toks.empty()) { *err = "empty filter expression"; return false; }
    for (const auto& t : toks) {
        if (t == kFilterBadBacktick) {
            *err = "unterminated `name` (a column name opened with ` needs a closing `)";
            return false;
        }
        if (t == kFilterBadQuote) {
            *err = "unterminated string (a value opened with a quote needs a closing one)";
            return false;
        }
    }
    return FilterParser(toks, schema, err).parse(&out->groups);
}

// Walk a ChunkedArray to the array holding `row`, returning it plus the
// offset inside it.
static const arrow::Array* locate_cell(const arrow::Table& tbl, int col,
                                       int64_t row, int64_t* off) {
    auto chunked = tbl.column(col);
    int64_t r = row;
    for (const auto& ch : chunked->chunks()) {
        if (r < ch->length()) { *off = r; return ch.get(); }
        r -= ch->length();
    }
    return nullptr;
}

// An integer-typed cell as int64; false for null, a non-integer type (floats
// included), or a uint64 beyond int64.
bool array_value_as_int64(const arrow::Array& ch, int64_t r, int64_t* out) {
    const arrow::Array* a; int64_t i;
    if (!resolve_dict_cell(ch, r, &a, &i)) return false;
    switch (a->type_id()) {
        case arrow::Type::INT64:  *out = static_cast<const arrow::Int64Array&>(*a).Value(i);  return true;
        case arrow::Type::INT32:  *out = static_cast<const arrow::Int32Array&>(*a).Value(i);  return true;
        case arrow::Type::INT16:  *out = static_cast<const arrow::Int16Array&>(*a).Value(i);  return true;
        case arrow::Type::INT8:   *out = static_cast<const arrow::Int8Array&>(*a).Value(i);   return true;
        case arrow::Type::UINT32: *out = (int64_t)static_cast<const arrow::UInt32Array&>(*a).Value(i); return true;
        case arrow::Type::UINT16: *out = static_cast<const arrow::UInt16Array&>(*a).Value(i); return true;
        case arrow::Type::UINT8:  *out = static_cast<const arrow::UInt8Array&>(*a).Value(i);  return true;
        case arrow::Type::UINT64: {
            const uint64_t u = static_cast<const arrow::UInt64Array&>(*a).Value(i);
            if (u > (uint64_t)INT64_MAX) return false;   // compare as double
            *out = (int64_t)u;
            return true;
        }
        // Temporal columns are integers underneath (days, ms, us,
        // ns since the epoch): read the count exactly, so a
        // nanosecond timestamp compares without double rounding.
        case arrow::Type::DATE32: *out = static_cast<const arrow::Date32Array&>(*a).Value(i); return true;
        case arrow::Type::DATE64: *out = static_cast<const arrow::Date64Array&>(*a).Value(i); return true;
        case arrow::Type::TIMESTAMP: *out = static_cast<const arrow::TimestampArray&>(*a).Value(i); return true;
        case arrow::Type::TIME32: *out = static_cast<const arrow::Time32Array&>(*a).Value(i); return true;
        case arrow::Type::TIME64: *out = static_cast<const arrow::Time64Array&>(*a).Value(i); return true;
        case arrow::Type::DURATION: *out = static_cast<const arrow::DurationArray&>(*a).Value(i); return true;
        case arrow::Type::BOOL: *out = static_cast<const arrow::BooleanArray&>(*a).Value(i) ? 1 : 0; return true;
        // FLOAT / DOUBLE are not integers: truncating them made
        // `Score > 0` compare 0.05 as 0 and match nothing. The caller
        // compares them as doubles.
        default: return false;
    }
}
// Extract any value of a type is_numeric_type() accepts from array `a` at
// index `r` as a double. Returns false on null or a genuinely non-numeric
// type. Branches on type_id() (no per-cell dynamic_pointer_cast / RTTI).
// Temporal types yield their underlying epoch / elapsed count, so they sort
// chronologically and scale in heatmaps; decimals honour their scale.
bool array_value_as_double(const arrow::Array& a, int64_t r, double* out) {
    if (a.IsNull(r)) return false;
    if (a.type_id() == arrow::Type::DICTIONARY) {
        // Dictionary-encoded numeric column: read the decoded value.
        const auto& d = static_cast<const arrow::DictionaryArray&>(a);
        return array_value_as_double(*d.dictionary(), d.GetValueIndex(r), out);
    }
    switch (a.type_id()) {
        case arrow::Type::DOUBLE: *out = static_cast<const arrow::DoubleArray&>(a).Value(r); return true;
        case arrow::Type::HALF_FLOAT: *out = half_to_double(static_cast<const arrow::HalfFloatArray&>(a).Value(r)); return true;
        case arrow::Type::FLOAT:  *out = static_cast<const arrow::FloatArray&>(a).Value(r);  return true;
        case arrow::Type::INT64:  *out = (double)static_cast<const arrow::Int64Array&>(a).Value(r);  return true;
        case arrow::Type::INT32:  *out = (double)static_cast<const arrow::Int32Array&>(a).Value(r);  return true;
        case arrow::Type::INT16:  *out = (double)static_cast<const arrow::Int16Array&>(a).Value(r);  return true;
        case arrow::Type::INT8:   *out = (double)static_cast<const arrow::Int8Array&>(a).Value(r);   return true;
        case arrow::Type::UINT64: *out = (double)static_cast<const arrow::UInt64Array&>(a).Value(r); return true;
        case arrow::Type::UINT32: *out = (double)static_cast<const arrow::UInt32Array&>(a).Value(r); return true;
        case arrow::Type::UINT16: *out = (double)static_cast<const arrow::UInt16Array&>(a).Value(r); return true;
        case arrow::Type::UINT8:  *out = (double)static_cast<const arrow::UInt8Array&>(a).Value(r);  return true;
        case arrow::Type::DATE32: *out = (double)static_cast<const arrow::Date32Array&>(a).Value(r); return true;
        case arrow::Type::DATE64: *out = (double)static_cast<const arrow::Date64Array&>(a).Value(r); return true;
        case arrow::Type::TIME32: *out = (double)static_cast<const arrow::Time32Array&>(a).Value(r); return true;
        case arrow::Type::TIME64: *out = (double)static_cast<const arrow::Time64Array&>(a).Value(r); return true;
        case arrow::Type::TIMESTAMP: *out = (double)static_cast<const arrow::TimestampArray&>(a).Value(r); return true;
        case arrow::Type::DURATION:  *out = (double)static_cast<const arrow::DurationArray&>(a).Value(r);  return true;
        case arrow::Type::DECIMAL128: {
            const auto& arr = static_cast<const arrow::Decimal128Array&>(a);
            const arrow::Decimal128 v(arr.GetValue(r));
            const int scale = static_cast<const arrow::Decimal128Type&>(*a.type()).scale();
            // Decimal128::ToDouble is not correctly rounded (99.99 at scale 2
            // came out 99.99000000000001, so `dec == 99.99` matched nothing).
            // An unscaled value and power of ten that are both exact doubles
            // divide to the nearest double, the value strtod gives the text.
            static constexpr double kPow10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7,
                1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19,
                1e20, 1e21, 1e22};
            const int64_t hi = v.high_bits();
            const uint64_t lo = v.low_bits();
            const bool fits = (hi == 0 && lo < (1ULL << 53)) ||
                              (hi == -1 && lo >= (uint64_t)-(int64_t)(1LL << 53) && lo != 0);
            if (fits && scale >= 0 && scale <= 22)
                *out = (double)(int64_t)lo / kPow10[scale];
            else
                *out = v.ToDouble(scale);
            return true;
        }
        case arrow::Type::DECIMAL256: {
            const auto& arr = static_cast<const arrow::Decimal256Array&>(a);
            *out = arrow::Decimal256(arr.GetValue(r)).ToDouble(
                static_cast<const arrow::Decimal256Type&>(*a.type()).scale());
            return true;
        }
        default: return false;
    }
}

bool cell_as_double(const arrow::Table& tbl, int col, int64_t row,
                     double* out) {
    auto chunked = tbl.column(col);
    int64_t r = row;
    for (const auto& ch : chunked->chunks()) {
        if (r < ch->length()) return array_value_as_double(*ch, r, out);
        r -= ch->length();
    }
    return false;
}
// A string or binary cell (plain or dictionary-encoded) as a view into its
// array; false for null or another type.
bool value_as_view(const arrow::Array& ch, int64_t r, std::string_view* out) {
    const arrow::Array* a; int64_t i;
    if (!resolve_dict_cell(ch, r, &a, &i)) return false;
    switch (a->type_id()) {
        case arrow::Type::STRING:
        case arrow::Type::BINARY:
            *out = static_cast<const arrow::BinaryArray&>(*a).GetView(i); return true;
        case arrow::Type::LARGE_STRING:
        case arrow::Type::LARGE_BINARY:
            *out = static_cast<const arrow::LargeBinaryArray&>(*a).GetView(i); return true;
        case arrow::Type::STRING_VIEW:
        case arrow::Type::BINARY_VIEW:
            *out = static_cast<const arrow::BinaryViewArray&>(*a).GetView(i); return true;
        case arrow::Type::FIXED_SIZE_BINARY:
            *out = static_cast<const arrow::FixedSizeBinaryArray&>(*a).GetView(i); return true;
        default: return false;
    }
}

// Translate `col` (a schema-level source-column index) into the
// position of that column inside the projected `tbl` passed to the
// filter. Returns -1 if absent (treated as "no match").
static int filter_col_in_table(int col, const std::vector<int>& read_indices) {
    for (size_t k = 0; k < read_indices.size(); ++k)
        if (read_indices[k] == col) return (int)k;
    return -1;
}

// Compile-once cache for `~` / `!~`. eval_atom runs per row — recompiling the
// pattern for every cell would dominate the scan. thread_local because the Qt
// frontend evaluates filters on a worker thread.
static const TextRegex* filter_regex_for(const std::string& pat) {
    thread_local std::map<std::string, TextRegex> cache;
    auto it = cache.find(pat);
    if (it == cache.end()) {
        try {
            it = cache.try_emplace(pat, pat).first;
        } catch (const std::regex_error&) {
            return nullptr;   // rejected at parse time; belt and braces
        }
    }
    return &it->second;
}

// How a cell of a number, date or boolean column compares with the literal of
// `a`: -1, 0 or 1; false for a null or NaN cell. A float32 / float16 cell is
// compared with the literal rounded to its precision: the column holds 0.05f
// (0.0500000007…), which `Score == 0.05` never equalled.
static bool compare_number(const FilterAtom& a, const arrow::Array& ch, int64_t r, int* c) {
    int64_t v;
    if (array_value_as_int64(ch, r, &v)) {
        *c = a.kind == FilterAtom::K_Int    ? (v < a.i_lit ? -1 : v > a.i_lit)
           : a.kind == FilterAtom::K_Double ? compare_int_double(v, a.f_lit)
                                            : -1;
        return true;
    }
    const arrow::Array* arr; int64_t i;
    if (!resolve_dict_cell(ch, r, &arr, &i)) return false;
    if (arr->type_id() == arrow::Type::UINT64) {          // past int64
        const uint64_t u = static_cast<const arrow::UInt64Array&>(*arr).Value(i);
        *c = a.kind == FilterAtom::K_Double ? compare_int_double(u, a.f_lit)
           : a.kind == FilterAtom::K_Int    ? 1
                                            : (u < a.u_lit ? -1 : u > a.u_lit);
        return true;
    }
    if (arrow::Decimal256 v; a.dec_lit && decimal_cell(*arr, i, &v)) {
        const DecimalLiteral& l = *a.dec_lit;
        *c = l.beyond ? -l.beyond : v < l.floor ? -1 : v == l.floor ? (l.above ? -1 : 0) : 1;
        return true;
    }
    double d;
    if (!array_value_as_double(*arr, i, &d) || std::isnan(d)) return false;
    if (arr->type_id() == arrow::Type::DOUBLE && a.kind != FilterAtom::K_Double) {
        *c = a.kind == FilterAtom::K_Int ? -compare_int_double(a.i_lit, d) : -compare_int_double(a.u_lit, d);
        return true;
    }
    double l = a.kind == FilterAtom::K_Int ? (double)a.i_lit : a.kind == FilterAtom::K_UInt ? (double)a.u_lit : a.f_lit;
    if (arr->type_id() == arrow::Type::FLOAT)      l = (float)l;
    if (arr->type_id() == arrow::Type::HALF_FLOAT) l = round_to_half(l);
    *c = d < l ? -1 : d > l;
    return true;
}

static bool op_holds(FilterAtom::Op op, int c) {
    switch (op) {
        case FilterAtom::Eq: return c == 0;
        case FilterAtom::Ne: return c != 0;
        case FilterAtom::Lt: return c <  0;
        case FilterAtom::Le: return c <= 0;
        case FilterAtom::Gt: return c >  0;
        case FilterAtom::Ge: return c >= 0;
        default:             return false;   // string / set / null operators
    }
}

// Atom `a` on the single value at row `r` of array `ch`, `negate` aside.
static bool eval_value(const FilterAtom& a, const arrow::Array& ch, int64_t r,
                       const TextRegex* re) {
    // Null predicates come first: every other branch treats a null as "no
    // match", which is right for them and wrong here.
    if (a.op == FilterAtom::IsNull)  return  ch.IsNull(r);
    if (a.op == FilterAtom::NotNull) return !ch.IsNull(r);

    if (a.op == FilterAtom::Has || a.op == FilterAtom::Lacks) {
        int64_t v;
        if (!array_value_as_int64(ch, r, &v)) {
            const arrow::Array* arr; int64_t i;
            if (!resolve_dict_cell(ch, r, &arr, &i) || arr->type_id() != arrow::Type::UINT64)
                return false;                                 // null: no match
            v = (int64_t)static_cast<const arrow::UInt64Array&>(*arr).Value(i);
        }
        return a.op == FilterAtom::Has ? (v & a.i_lit) == a.i_lit
                                       : (v & a.i_lit) == 0;
    }

    // String / set predicates read the cell as text whatever the literal
    // looked like, so `Chr in (1,2)` works on a string chrom column.
    std::string_view s;
    switch (a.op) {
        case FilterAtom::Match:
        case FilterAtom::NotMatch: {
            if (!value_as_view(ch, r, &s) || !re) return false;
            bool hit = re->search(s);
            return a.op == FilterAtom::Match ? hit : !hit;
        }
        case FilterAtom::Contains:
        case FilterAtom::NotContains: {
            if (!value_as_view(ch, r, &s)) return false;
            bool hit = s.find(a.s_lit) != std::string_view::npos;
            return a.op == FilterAtom::Contains ? hit : !hit;
        }
        case FilterAtom::StartsWith:
            if (!value_as_view(ch, r, &s)) return false;
            return s.rfind(a.s_lit, 0) == 0;
        case FilterAtom::EndsWith:
            if (!value_as_view(ch, r, &s)) return false;
            return s.size() >= a.s_lit.size() &&
                   s.compare(s.size() - a.s_lit.size(), a.s_lit.size(), a.s_lit) == 0;
        case FilterAtom::In:
        case FilterAtom::NotIn: {
            if (!a.set_text) {
                // Numbers, dates, booleans: `Start in (100, 200)`.
                const arrow::Array* arr; int64_t i, v;
                if (!a.set_int || !resolve_dict_cell(ch, r, &arr, &i)) return false;
                bool hit;
                double d;
                if (arrow::Decimal256 x; a.set_dec && decimal_cell(*arr, i, &x))
                    hit = std::binary_search(a.set_dec->begin(), a.set_dec->end(), x);
                else if (array_value_as_int64(*arr, i, &v))
                    hit = a.set_int->count(v);
                else if (arr->type_id() == arrow::Type::UINT64)
                    hit = a.set_uint->count(static_cast<const arrow::UInt64Array&>(*arr).Value(i));
                else if (array_value_as_double(*arr, i, &d))
                    hit = a.set_num->count(d);
                else
                    return false;
                return a.op == FilterAtom::In ? hit : !hit;
            }
            if (!value_as_view(ch, r, &s)) return false;
            const bool hit = a.set_text && a.set_text->count(std::string(s));
            return a.op == FilterAtom::In ? hit : !hit;
        }
        default: break;   // fall through to the ordering comparisons
    }

    if (a.kind == FilterAtom::K_String)
        return value_as_view(ch, r, &s) && op_holds(a.op, s.compare(a.s_lit));
    int c;
    if (compare_number(a, ch, r, &c)) return op_holds(a.op, c);
    // NaN differs from every number; a null cell matches nothing.
    double d;
    return a.op == FilterAtom::Ne && array_value_as_double(ch, r, &d);
}

// The values of cell `r` of `ch` as [*first, *first + *n) of *values: a
// list's, or the cell itself. None for a null list.
static void cell_values(const arrow::Array& ch, int64_t r, const arrow::Array** values,
                        int64_t* first, int64_t* n) {
    const auto of = [&](const auto& l) {
        *values = l.values().get();
        *first  = l.value_offset(r);
        *n      = l.IsNull(r) ? 0 : l.value_length(r);
    };
    switch (ch.type_id()) {
        case arrow::Type::LIST:            return of(static_cast<const arrow::ListArray&>(ch));
        case arrow::Type::LARGE_LIST:      return of(static_cast<const arrow::LargeListArray&>(ch));
        case arrow::Type::FIXED_SIZE_LIST: return of(static_cast<const arrow::FixedSizeListArray&>(ch));
        case arrow::Type::LIST_VIEW:       return of(static_cast<const arrow::ListViewArray&>(ch));
        case arrow::Type::LARGE_LIST_VIEW: return of(static_cast<const arrow::LargeListViewArray&>(ch));
        default: *values = &ch; *first = r; *n = 1;
    }
}

// Nanoseconds in one count of a date, time, timestamp or duration type; 0 for
// another type.
static int64_t temporal_unit_ns(const arrow::DataType& t) {
    const auto unit = [](arrow::TimeUnit::type u) -> int64_t {
        return u == arrow::TimeUnit::SECOND ? 1000000000 : u == arrow::TimeUnit::MILLI ? 1000000
             : u == arrow::TimeUnit::MICRO  ? 1000 : 1;
    };
    switch (t.id()) {
        case arrow::Type::DATE32:    return 86400000000000;
        case arrow::Type::DATE64:    return 1000000;
        case arrow::Type::TIME32:
        case arrow::Type::TIME64:    return unit(static_cast<const arrow::TimeType&>(t).unit());
        case arrow::Type::TIMESTAMP: return unit(static_cast<const arrow::TimestampType&>(t).unit());
        case arrow::Type::DURATION:  return unit(static_cast<const arrow::DurationType&>(t).unit());
        default:                     return 0;
    }
}

// How two single values of the same kind compare: -1, 0 or 1; 2 when one is
// NaN, 3 when one is null. Integers and decimals compare exactly, with each
// other and with floats; dates and times whatever their units.
static int compare_values(const arrow::Array& xa, int64_t xr, const arrow::Array& ya, int64_t yr) {
    const arrow::Array *x, *y;
    int64_t i, j;
    if (!resolve_dict_cell(xa, xr, &x, &i) || !resolve_dict_cell(ya, yr, &y, &j)) return 3;
    const auto sign = [](const auto& l, const auto& r) { return l < r ? -1 : r < l ? 1 : 0; };
    std::string_view s, t;
    if (value_as_view(*x, i, &s)) return value_as_view(*y, j, &t) ? sign(s, t) : 3;
    int64_t a, b;
    const bool xi = array_value_as_int64(*x, i, &a), yi = array_value_as_int64(*y, j, &b);
    if (xi && yi) {
        const int64_t xu = temporal_unit_ns(*x->type()), yu = temporal_unit_ns(*y->type());
        if (xu == yu) return sign(a, b);
        return sign((__int128)a * xu, (__int128)b * yu);
    }
    const auto past_int64 = [](const arrow::Array& v, int64_t r, uint64_t* u) {
        if (v.type_id() != arrow::Type::UINT64) return false;
        *u = static_cast<const arrow::UInt64Array&>(v).Value(r);
        return true;
    };
    uint64_t u = 0, w = 0;
    const bool xp = !xi && past_int64(*x, i, &u), yp = !yi && past_int64(*y, j, &w);
    if (xp && yp) return sign(u, w);
    if (xp && yi) return 1;
    if (xi && yp) return -1;
    // Decimals and integers, at the larger scale.
    arrow::Decimal256 dx, dy;
    int sx = 0, sy = 0;
    const bool xd = decimal_scale(*x->type(), &sx) && decimal_cell(*x, i, &dx);
    const bool yd = decimal_scale(*y->type(), &sy) && decimal_cell(*y, j, &dy);
    if ((xd || xi || xp) && (yd || yi || yp)) {
        if (!xd) dx = xi ? arrow::Decimal256(a) : arrow::Decimal256(u);
        if (!yd) dy = yi ? arrow::Decimal256(b) : arrow::Decimal256(w);
        if (sx == sy) return sign(dx, dy);
        auto scaled = sx < sy ? dx.Rescale(sx, sy) : dy.Rescale(sy, sx);
        if (scaled.ok()) return sx < sy ? sign(*scaled, dy) : sign(dx, *scaled);
        // Too large at that scale, so of the larger magnitude.
        const bool x_larger = sx < sy;
        const bool negative = (x_larger ? dx : dy).IsNegative();
        return x_larger == negative ? -1 : 1;
    }
    double d, e;
    if (!array_value_as_double(*x, i, &d) || !array_value_as_double(*y, j, &e)) return 3;
    if (std::isnan(d) || std::isnan(e)) return 2;
    if (xi) return compare_int_double(a, e);
    if (xp) return compare_int_double(u, e);
    if (yi) return -compare_int_double(b, d);
    if (yp) return -compare_int_double(w, d);
    return sign(d, e);
}

// Atom `a` on row `r` of array `ch` (one chunk of the column). `re`: the
// compiled pattern of a Match / NotMatch atom. `ch2`, `r2`: the cell of a
// column it is compared with. A list matches when one of its values does, and
// a negated test when none does; a cell without any value matches neither.
static bool eval_cell(const FilterAtom& a, const arrow::Array& ch, int64_t r,
                      const TextRegex* re, const arrow::Array* ch2 = nullptr, int64_t r2 = 0) {
    if (!a.list && !a.negate && a.col2_idx < 0) return eval_value(a, ch, r, re);
    if (a.op == FilterAtom::IsNull)  return  ch.IsNull(r);
    if (a.op == FilterAtom::NotNull) return !ch.IsNull(r);
    const arrow::Array* v; int64_t first, n;
    cell_values(ch, r, &v, &first, &n);
    bool some = false;                          // a value (a pair of them) was there to test
    if (a.col2_idx >= 0) {
        if (!ch2) return false;
        const arrow::Array* v2; int64_t first2, n2;
        cell_values(*ch2, r2, &v2, &first2, &n2);
        for (int64_t k = 0; k < n; ++k)
            for (int64_t k2 = 0; k2 < n2; ++k2) {
                const int c = compare_values(*v, first + k, *v2, first2 + k2);
                if (c == 3) continue;
                some = true;
                if (c == 2 ? a.op == FilterAtom::Ne : op_holds(a.op, c)) return !a.negate;
            }
    } else {
        for (int64_t k = first; k < first + n; ++k) {
            const arrow::Array* cell; int64_t at;
            if (!resolve_dict_cell(*v, k, &cell, &at)) continue;
            some = true;
            if (eval_value(a, *cell, at, re)) return !a.negate;
        }
    }
    return a.negate && some;
}

static const TextRegex* regex_of(const FilterAtom& a) {
    return a.op == FilterAtom::Match || a.op == FilterAtom::NotMatch
        ? filter_regex_for(a.s_lit) : nullptr;
}

// ── Skipping chunks by their bounds ──────────────────────────────────────────
//
// A chunk whose ChunkBounds show that no row can satisfy the filter is not
// read. The test runs eval_cell itself on the bounds' min / max cells, so a
// skip agrees with what evaluating every row would give: for an ordering,
// `x > L` matches nothing when max > L is false; `x == L` nothing when
// min <= L or max >= L is false; `in (...)` nothing when no member could
// equal; `is null` nothing without nulls; anything but `is null` nothing in
// an all-null chunk. Other operators (!=, not in, regex, text tests, bits)
// and bounds of another type than the column's are never used to skip.

namespace {

// `a`'s literal kind is one the bounds compare by: text against text,
// numbers against numbers, dates and timestamps.
bool bounds_comparable(const FilterAtom& a, const arrow::DataType& value_type) {
    const auto id = value_type.id();
    if (a.kind == FilterAtom::K_String)
        return id == arrow::Type::STRING || id == arrow::Type::LARGE_STRING;
    if (a.kind == FilterAtom::K_Int || a.kind == FilterAtom::K_UInt || a.kind == FilterAtom::K_Double)
        return arrow::is_integer(id) || arrow::is_floating(id) ||
               id == arrow::Type::DATE32 || id == arrow::Type::DATE64 ||
               id == arrow::Type::TIMESTAMP;
    return false;
}

// True when no value in [min, max] satisfies the ordering / equality atom `a`.
bool range_excludes(const FilterAtom& a, const arrow::Array& mm) {
    FilterAtom t = a;
    auto holds = [&](FilterAtom::Op op, int64_t row) {
        t.op = op;
        return eval_cell(t, mm, row, nullptr);
    };
    switch (a.op) {
        case FilterAtom::Lt: return !holds(FilterAtom::Lt, 0);
        case FilterAtom::Le: return !holds(FilterAtom::Le, 0);
        case FilterAtom::Gt: return !holds(FilterAtom::Gt, 1);
        case FilterAtom::Ge: return !holds(FilterAtom::Ge, 1);
        case FilterAtom::Eq: return !(holds(FilterAtom::Le, 0) && holds(FilterAtom::Ge, 1));
        default:             return false;
    }
}

// True when `a` matches no row of the chunk `b` describes.
bool atom_excludes(const FilterAtom& a, const arrow::Field& field, const ChunkBounds& b) {
    if (a.op == FilterAtom::IsNull) return b.null_count == 0;
    if (a.op == FilterAtom::NotNull)
        return b.num_rows >= 0 && b.null_count == b.num_rows;
    if (a.list || a.negate || a.col2_idx >= 0) return false;
    const bool ordering = a.op == FilterAtom::Eq || a.op == FilterAtom::Lt ||
                          a.op == FilterAtom::Le || a.op == FilterAtom::Gt ||
                          a.op == FilterAtom::Ge || a.op == FilterAtom::In;
    if (!ordering) return false;
    // Every other operator is false on a null cell.
    if (b.num_rows > 0 && b.null_count == b.num_rows) return true;
    if (!b.minmax || b.minmax->length() != 2 || b.minmax->null_count() != 0) return false;
    auto vt = field.type();
    if (vt->id() == arrow::Type::DICTIONARY)
        vt = static_cast<const arrow::DictionaryType&>(*vt).value_type();
    if (!b.minmax->type()->Equals(*vt)) return false;
    // NaN bounds order nothing.
    for (int64_t r = 0; r < 2; ++r) {
        double d;
        if (arrow::is_floating(vt->id()) && array_value_as_double(*b.minmax, r, &d) && std::isnan(d))
            return false;
    }
    if (a.op != FilterAtom::In) {
        if (!bounds_comparable(a, *vt)) return false;
        return range_excludes(a, *b.minmax);
    }
    // in (...): each member as an == atom, read as eval_cell reads the set: a
    // text column by the members' text, any other by their numbers
    // (set_num, set_int, set_uint: dates as their stored counts, float32
    // rounded).
    const bool text = vt->id() == arrow::Type::STRING || vt->id() == arrow::Type::LARGE_STRING;
    FilterAtom eq;
    eq.col_idx = a.col_idx;
    eq.op = FilterAtom::Eq;
    if (text) {
        eq.kind = FilterAtom::K_String;
        for (const std::string& m : a.set_lits) {
            eq.s_lit = m;
            if (!range_excludes(eq, *b.minmax)) return false;
        }
        return true;
    }
    if (!a.set_num) return false;
    auto all_excluded = [&](FilterAtom::Kind kind, const auto& members, auto set) {
        eq.kind = kind;
        if (!bounds_comparable(eq, *vt)) return false;
        for (auto v : members) {
            set(v);
            if (!range_excludes(eq, *b.minmax)) return false;
        }
        return true;
    };
    if (arrow::is_floating(vt->id()))
        return all_excluded(FilterAtom::K_Double, *a.set_num, [&](double v) { eq.f_lit = v; });
    return all_excluded(FilterAtom::K_Int, *a.set_int, [&](int64_t v) { eq.i_lit = v; }) &&
           all_excluded(FilterAtom::K_UInt, *a.set_uint, [&](uint64_t v) { eq.u_lit = v; });
}

bool pushdown_off() {
    static const bool off = [] {
        const char* e = std::getenv("VV_NO_PUSHDOWN");
        return e && *e && *e != '0';
    }();
    return off;
}

}  // namespace

bool chunk_may_match(TabularSource& src, int chunk, const FilterExpr& fx) {
    if (fx.groups.empty() || pushdown_off()) return true;
    const auto schema = src.schema();
    std::map<int, ChunkBounds> bounds;      // per column, asked once
    std::set<int> unknown;
    auto bounds_of = [&](int col) -> const ChunkBounds* {
        if (unknown.count(col)) return nullptr;
        auto it = bounds.find(col);
        if (it != bounds.end()) return &it->second;
        ChunkBounds b;
        if (col < 0 || col >= schema->num_fields() || !src.chunk_bounds(chunk, col, &b)) {
            unknown.insert(col);
            return nullptr;
        }
        return &bounds.emplace(col, std::move(b)).first->second;
    };
    for (const auto& group : fx.groups) {
        bool group_excluded = false;           // an AND group: one atom suffices
        for (const auto& a : group) {
            const ChunkBounds* b = bounds_of(a.col_idx);
            if (b && atom_excludes(a, *schema->field(a.col_idx), *b)) { group_excluded = true; break; }
        }
        if (!group_excluded) return true;      // an OR of groups: any may match
    }
    static const bool debug = [] {
        const char* e = std::getenv("VV_DEBUG_PUSHDOWN");
        return e && *e && *e != '0';
    }();
    if (debug) std::fprintf(stderr, "pushdown: chunk %d skipped\n", chunk);
    return false;
}

bool eval_atom(const arrow::Table& tbl, int64_t row, const FilterAtom& a,
                const std::vector<int>& read_indices) {
    int tcol = filter_col_in_table(a.col_idx, read_indices);
    if (tcol < 0) return false;
    int64_t off = 0;
    const arrow::Array* ch = locate_cell(tbl, tcol, row, &off);
    if (!ch) return false;
    int64_t off2 = 0;
    const int tcol2 = a.col2_idx < 0 ? -1 : filter_col_in_table(a.col2_idx, read_indices);
    return eval_cell(a, *ch, off, regex_of(a),
                     tcol2 < 0 ? nullptr : locate_cell(tbl, tcol2, row, &off2), off2);
}

namespace {

// An atom bound to its columns in one table: their positions (tcol2: of the
// column it is compared with, or -1) and the compiled pattern of a Match /
// NotMatch atom.
struct BoundAtom {
    const FilterAtom* a;
    int tcol, tcol2;
    const TextRegex* re;
};

std::vector<std::vector<BoundAtom>> bind_filter(const arrow::Table& tbl, const FilterExpr& expr,
                                                const std::vector<int>& read_indices) {
    std::vector<std::vector<BoundAtom>> groups;
    for (const auto& clause : expr.groups) {
        groups.emplace_back();
        for (const auto& a : clause) {
            const int tcol = filter_col_in_table(a.col_idx, read_indices);
            const int tcol2 = a.col2_idx < 0 ? -1 : filter_col_in_table(a.col2_idx, read_indices);
            groups.back().push_back({&a, tcol, tcol2, regex_of(a)});
        }
    }
    return groups;
}

// Call on_match(row) for each row of `tbl` the filter keeps, in order. The
// table is walked in batches that share chunk boundaries across columns, so
// each atom reads its column's array directly.
template <typename F>
void for_each_match(const arrow::Table& tbl, const FilterExpr& expr,
                    const std::vector<int>& read_indices, F&& on_match) {
    const auto groups = bind_filter(tbl, expr, read_indices);
    std::vector<std::shared_ptr<arrow::Array>> cols((size_t)tbl.num_columns());
    arrow::TableBatchReader rdr(tbl);
    std::shared_ptr<arrow::RecordBatch> batch;
    int64_t base = 0;
    while (rdr.ReadNext(&batch).ok() && batch) {
        for (const auto& g : groups)
            for (const auto& b : g)
                for (int c : {b.tcol, b.tcol2})
                    if (c >= 0) cols[(size_t)c] = batch->column(c);
        const int64_t n = batch->num_rows();
        for (int64_t r = 0; r < n; ++r) {
            bool any = false;
            for (const auto& g : groups) {
                bool all = true;
                for (const auto& b : g) {
                    if (b.tcol < 0 ||
                        !eval_cell(*b.a, *cols[(size_t)b.tcol], r, b.re,
                                   b.tcol2 < 0 ? nullptr : cols[(size_t)b.tcol2].get(), r)) {
                        all = false;
                        break;
                    }
                }
                if (all) { any = true; break; }
            }
            if (any) on_match(base + r);
        }
        base += n;
    }
}

}  // namespace

// The rows of `ca` in `runs` ([start, start + length), ascending), copied
// into one array with the builder's AppendArraySlice (a builder method, not a
// compute kernel). A dictionary column whose chunks share one dictionary
// keeps it and copies only the indices; an extension column copies its
// storage.
static arrow::Result<std::shared_ptr<arrow::Array>>
copy_runs(const arrow::ChunkedArray& ca, const std::vector<std::pair<int64_t, int64_t>>& runs,
          int64_t total) {
    const auto& type = ca.type();
    if (type->id() == arrow::Type::EXTENSION) {
        arrow::ArrayVector storage;
        for (const auto& ch : ca.chunks())
            storage.push_back(static_cast<const arrow::ExtensionArray&>(*ch).storage());
        const arrow::ChunkedArray st(std::move(storage),
            static_cast<const arrow::ExtensionType&>(*type).storage_type());
        ARROW_ASSIGN_OR_RAISE(auto copied, copy_runs(st, runs, total));
        return arrow::ExtensionType::WrapArray(type, copied);
    }
    if (type->id() == arrow::Type::DICTIONARY && ca.num_chunks() > 0) {
        const auto& first = static_cast<const arrow::DictionaryArray&>(*ca.chunk(0)).dictionary();
        bool shared = true;
        arrow::ArrayVector indices;
        for (const auto& ch : ca.chunks()) {
            const auto& da = static_cast<const arrow::DictionaryArray&>(*ch);
            if (da.dictionary() != first && !da.dictionary()->Equals(*first)) { shared = false; break; }
            indices.push_back(da.indices());
        }
        if (shared) {
            const arrow::ChunkedArray idx(std::move(indices),
                static_cast<const arrow::DictionaryType&>(*type).index_type());
            ARROW_ASSIGN_OR_RAISE(auto copied, copy_runs(idx, runs, total));
            return arrow::DictionaryArray::FromArrays(type, copied, first);
        }
    }
    std::unique_ptr<arrow::ArrayBuilder> b;
    ARROW_RETURN_NOT_OK(arrow::MakeBuilderExactIndex(arrow::default_memory_pool(), type, &b));
    ARROW_RETURN_NOT_OK(b->Reserve(total));
    std::vector<arrow::ArraySpan> spans;
    for (const auto& ch : ca.chunks()) spans.emplace_back(*ch->data());
    size_t c = 0;
    int64_t chunk_start = 0;   // first row of chunk c
    for (auto [start, len] : runs) {
        while (len > 0) {
            while (start >= chunk_start + spans[c].length) chunk_start += spans[c++].length;
            const int64_t take = std::min(len, chunk_start + spans[c].length - start);
            ARROW_RETURN_NOT_OK(b->AppendArraySlice(spans[c], start - chunk_start, take));
            start += take;
            len -= take;
        }
    }
    std::shared_ptr<arrow::Array> out;
    ARROW_RETURN_NOT_OK(b->Finish(&out));
    return out;
}

// Apply `expr` to `tbl`, returning the subset of rows that match. A few runs
// of matching rows are slices of `tbl`, concatenated (no copy); more than 64
// are copied into one array per column, so a filter that keeps scattered rows
// does not leave a table of millions of one-row chunks behind (4.9 M rows in
// 2.1 M runs: 2.1 M Table slices, each a ChunkedArray per column).
using RowRuns = std::vector<std::pair<int64_t, int64_t>>;   // [start, start + length)

// The rows of `tbl` matching `expr`, as ascending runs; returns their count.
static int64_t filter_runs(const arrow::Table& tbl, const FilterExpr& expr,
                           const std::vector<int>& read_indices, RowRuns* runs) {
    int64_t kept = 0;
    for_each_match(tbl, expr, read_indices, [&](int64_t r) {
        ++kept;
        if (!runs->empty() && runs->back().first + runs->back().second == r) { ++runs->back().second; return; }
        runs->push_back({r, 1});
    });
    return kept;
}

// The rows of `tbl` in `runs` (`kept` of them).
static std::shared_ptr<arrow::Table> take_runs(const std::shared_ptr<arrow::Table>& tbl,
                                               const RowRuns& runs, int64_t kept);

std::shared_ptr<arrow::Table> apply_filter(
 const std::shared_ptr<arrow::Table>& tbl, const FilterExpr& expr,
 const std::vector<int>& read_indices) {
    RowRuns runs;
    const int64_t kept = filter_runs(*tbl, expr, read_indices, &runs);
    return take_runs(tbl, runs, kept);
}

static std::shared_ptr<arrow::Table> take_runs(const std::shared_ptr<arrow::Table>& tbl,
                                               const RowRuns& runs, int64_t kept) {
    if (runs.empty())
        return tbl->Slice(0, 0);
    if (runs.size() == 1) return tbl->Slice(runs[0].first, runs[0].second);
    if (runs.size() > 64) {
        arrow::ArrayVector cols;
        bool ok = true;
        for (int c = 0; c < tbl->num_columns() && ok; ++c) {
            auto copied = copy_runs(*tbl->column(c), runs, kept);
            if (copied.ok()) cols.push_back(*copied);
            else ok = false;
        }
        if (ok) return arrow::Table::Make(tbl->schema(), cols, kept);
        // A type without a builder: fall back to slices.
    }
    std::vector<std::shared_ptr<arrow::Table>> slices;
    for (auto [start, len] : runs) slices.push_back(tbl->Slice(start, len));
    auto cr = arrow::ConcatenateTables(slices);
    return cr.ok() ? cr.ValueOrDie() : tbl;
}

arrow::Status read_filtered_chunk(TabularSource& src, int c, const std::vector<int>& cols,
                                  const FilterExpr& fx, std::shared_ptr<arrow::Table>* out,
                                  LateReadTally* tally) {
    *out = nullptr;
    if (!chunk_may_match(src, c, fx)) return arrow::Status::OK();
    auto count = [&](bool matched) {
        if (!tally) return;
        ++tally->chunks;
        if (matched) ++tally->with_matches;
    };
    const std::vector<int> fcols = union_with_filter({}, fx);
    std::vector<int> rest;
    for (int col : cols)
        if (!std::binary_search(fcols.begin(), fcols.end(), col)) rest.push_back(col);
    // A split read decodes nothing twice but costs a second read call per
    // chunk: past 4 chunks, three quarters of them with matches, one read.
    const bool mostly_matching = tally && tally->chunks >= 4 &&
                                 tally->with_matches * 4 >= tally->chunks * 3;
    bool late = src.random_access() && !src.region_applied() && !rest.empty() && !pushdown_off() &&
                !mostly_matching;
    for (int f : fcols)
        late = late && std::find(cols.begin(), cols.end(), f) != cols.end();
    std::shared_ptr<arrow::Table> full;
    if (late) {
        // The filter's columns first; the rest only for a chunk with matches.
        std::shared_ptr<arrow::Table> ft;
        ARROW_RETURN_NOT_OK(src.read_chunk(c, fcols, &ft));
        if (!ft) return arrow::Status::OK();
        RowRuns runs;
        const int64_t kept = filter_runs(*ft, fx, fcols, &runs);
        count(kept > 0);
        if (kept == 0) return arrow::Status::OK();
        std::shared_ptr<arrow::Table> rt;
        ARROW_RETURN_NOT_OK(src.read_chunk(c, rest, &rt));
        if (rt && rt->num_rows() == ft->num_rows()) {
            arrow::FieldVector fields;
            std::vector<std::shared_ptr<arrow::ChunkedArray>> columns;
            for (int col : cols) {
                const bool in_f = std::binary_search(fcols.begin(), fcols.end(), col);
                const auto& from = in_f ? fcols : rest;
                const auto& t    = in_f ? ft : rt;
                const int pos = (int)(std::find(from.begin(), from.end(), col) - from.begin());
                fields.push_back(t->schema()->field(pos));
                columns.push_back(t->column(pos));
            }
            *out = take_runs(arrow::Table::Make(arrow::schema(fields), columns, ft->num_rows()),
                             runs, kept);
            return arrow::Status::OK();
        }
        // The two reads disagree on the rows: read the chunk whole.
    }
    ARROW_RETURN_NOT_OK(src.read_chunk(c, cols, &full));
    if (full) *out = apply_filter(full, fx, cols);
    if (!late) count(*out && (*out)->num_rows() > 0);
    return arrow::Status::OK();
}

int64_t count_filter_matches(const arrow::Table& tbl, const FilterExpr& expr,
                             const std::vector<int>& read_indices) {
    int64_t n = 0;
    for_each_match(tbl, expr, read_indices, [&](int64_t) { ++n; });
    return n;
}

// Field indices the filter expression references, union'd with `base`.
// Used to widen the read-projection so the filter has the cells it needs.
std::vector<int> union_with_filter(
 const std::vector<int>& base, const FilterExpr& expr) {
    std::set<int> s(base.begin(), base.end());
    for (auto& g : expr.groups)
        for (auto& a : g) {
            s.insert(a.col_idx);
            if (a.col2_idx >= 0) s.insert(a.col2_idx);
        }
    return std::vector<int>(s.begin(), s.end());
}

// Evaluate a parsed filter over the entire source, returning the source row
// indices that match, in source order. Drains streaming sources and reads
// every chunk with only the columns the filter names (a 62,710-gene matrix
// tab reads one column per atom, not the matrix). The GUI uses this to build
// a filtered view; CLI export paths use apply_filter on the already-projected
// table instead.
std::vector<int64_t> filter_rows(TabularSource& src, const FilterExpr& expr,
                                 const std::atomic<bool>* cancel) {
    auto cancelled = [&] { return cancel && cancel->load(); };
    std::vector<int64_t> keep;
    const int nf = src.schema()->num_fields();
    std::vector<int> all = union_with_filter({}, expr);
    if (all.empty() && nf > 0) all.push_back(0);   // still walk the rows
    src.set_retain_all(true);            // re-reads every chunk after draining
    while (true) {                       // drain streaming sources
        if (cancelled()) return {};
        int n = src.num_chunks();
        src.ensure(n);
        if (src.num_chunks() == n) break;
    }
    for (int c = 0; c < src.num_chunks(); ++c) {
        if (cancelled()) return {};
        if (!chunk_may_match(src, c, expr)) continue;   // its bounds rule it out
        ChunkMeta m = src.chunk_meta(c);
        std::shared_ptr<arrow::Table> tbl;
        if (auto st = src.read_chunk(c, all, &tbl); !st.ok() || !tbl) { note_chunk_error(st); continue; }
        for_each_match(*tbl, expr, all, [&](int64_t r) { keep.push_back(m.first_row + r); });
    }
    return keep;
}

// The windows of a --regions-file: BED lines, their first three fields
// separated by tabs or, in a line without one, spaces. Always 0-based
// half-open. `#`, track, browser and blank lines are skipped.
static std::string read_regions_file(const std::string& path, std::vector<Region>* out) {
    std::string text;
    if (auto e = read_text_file(path, &text); !e.empty())
        return "Cannot read --regions-file '" + path + "': " + e;
    int64_t line_no = 0;
    for (size_t p = 0; p < text.size();) {
        const size_t nl = std::min(text.find('\n', p), text.size());
        std::string_view line(text.data() + p, nl - p);
        p = nl + 1;
        ++line_no;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.remove_suffix(1);
        if (line.empty() || line[0] == '#') continue;
        const bool tabs = line.find('\t') != std::string_view::npos;
        std::string_view f[3];
        size_t n = 0;
        for (size_t a = 0; n < 3 && a <= line.size();) {
            const size_t b = std::min(tabs ? line.find('\t', a) : line.find(' ', a), line.size());
            f[n++] = line.substr(a, b - a);
            a = b + 1;
            while (!tabs && a < line.size() && line[a] == ' ') ++a;
        }
        if (f[0] == "track" || f[0] == "browser" || line.substr(0, 6) == "track " || line.substr(0, 8) == "browser ")
            continue;
        const std::string where = "--regions-file '" + path + "', line " + std::to_string(line_no) + ": ";
        Region r;
        auto number = [](std::string_view t, int64_t* v) {
            const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), *v);
            return ec == std::errc() && end == t.data() + t.size() && *v >= 0;
        };
        if (n < 3 || f[0].empty() || !number(f[1], &r.start) || !number(f[2], &r.end))
            return where + "expected a chromosome, a start and an end";
        if (r.end < r.start) return where + "the end is before the start";
        r.chrom = std::string(f[0]);
        out->push_back(std::move(r));
    }
    return "";
}

// Fill cfg.windows from -r, --regions-file and --slop, and bring cfg.region,
// their text, into line: 0-based half-open, whatever --coords said (a
// --regions-file is BED, so never affected by it).
std::string apply_region_modifiers(Config& cfg) {
    const bool one_based = cfg.coords_one_based;
    if (one_based) cfg.coords_ncbi_given = true;
    cfg.coords_one_based = false;
    cfg.no_windows = false;
    cfg.windows.clear();
    if (cfg.region.empty() && cfg.regions_file.empty()) return "";
    std::vector<Region> regs;
    if (auto e = parse_region_list(cfg.region, one_based, &regs); !e.empty()) return e;
    if (!cfg.regions_file.empty())
        if (auto e = read_regions_file(cfg.regions_file, &regs); !e.empty()) return e;

    // --slop. Open bounds stay open.
    if (cfg.slop != 0)
        for (auto& r : regs) {
            if (r.start != INT64_MIN) r.start = std::max<int64_t>(0, r.start - cfg.slop);
            if (r.end != INT64_MAX)
                r.end = r.end > INT64_MAX - 1 - std::max<int64_t>(0, cfg.slop) ? INT64_MAX - 1 : r.end + cfg.slop;
        }

    // A window of no bases holds nothing.
    const size_t before = regs.size();
    regs.erase(std::remove_if(regs.begin(), regs.end(), [](const Region& r) {
        return r.end != INT64_MAX && r.end <= std::max<int64_t>(0, r.start);
    }), regs.end());
    cfg.no_windows = regs.empty();
    if (one_based || cfg.slop != 0 || !cfg.regions_file.empty() || regs.size() != before)
        cfg.region = region_list_text(regs);
    cfg.windows = std::move(regs);
    return "";
}

bool narrow_filter_to_value(const std::string& current, const arrow::Schema& schema,
                            int col, const ValueCount& v, std::string* out,
                            std::string* why) {
    return narrow_filter_by_values(current, schema, col, {v}, false, out, why);
}

bool narrow_filter_by_values(const std::string& current, const arrow::Schema& schema,
                             int col, const std::vector<ValueCount>& values, bool exclude,
                             std::string* out, std::string* why) {
    if (col < 0 || col >= schema.num_fields()) { *why = "no such column"; return false; }
    if (values.empty()) { *why = "no value"; return false; }
    auto field = schema.field(col);
    const std::string ident = filter_quote_name(field->name());
    // A dictionary column compares by its decoded values.
    const arrow::DataType* vt = field->type().get();
    if (vt->id() == arrow::Type::DICTIONARY)
        vt = static_cast<const arrow::DictionaryType&>(*vt).value_type().get();
    const auto id = vt->id();
    const bool number = arrow::is_integer(id) || arrow::is_floating(id) ||
                        arrow::is_decimal(id) || id == arrow::Type::BOOL;
    const bool text = id == arrow::Type::STRING || id == arrow::Type::LARGE_STRING ||
                      id == arrow::Type::STRING_VIEW || is_date_or_timestamp(*vt);
    // The literals, each quoted on its own; nulls apart.
    bool has_null = false;
    std::vector<std::string> lits;
    std::unordered_set<std::string> seen;
    for (const ValueCount& v : values) {
        if (v.null) { has_null = true; continue; }
        if (!number && !text) {
            // Lists, structs, maps, binary and extension columns: == does not
            // compare their values.
            *why = "a " + type_label(*field->type()) + " column cannot be filtered by value";
            return false;
        }
        std::string lit;
        if (number) lit = v.value;
        else if (v.value.find('"') == std::string::npos) lit = "\"" + v.value + "\"";
        else if (v.value.find('\'') == std::string::npos) lit = "'" + v.value + "'";
        else {
            *why = "this value holds both quote characters; no filter can name it";
            return false;
        }
        if (seen.insert(lit).second) lits.push_back(lit);
    }
    // Keep: any of the values (alternatives, OR). Drop: none of them (AND).
    std::vector<std::string> atoms;
    if (lits.size() == 1) atoms.push_back(ident + (exclude ? " != " : " == ") + lits[0]);
    else if (lits.size() > 1) {
        std::string set;
        for (const auto& l : lits) set += (set.empty() ? "" : ", ") + l;
        atoms.push_back(ident + (exclude ? " not in (" : " in (") + set + ")");
    }
    if (has_null) atoms.push_back(ident + (exclude ? " is not null" : " is null"));

    std::string added;
    for (const auto& a : atoms) added += (added.empty() ? "" : exclude ? " AND " : " OR ") + a;
    FilterExpr fx;
    if (!current.empty() && !parse_filter_expr(current, schema, &fx, why)) return false;
    const std::string expr = filter_both(current, added);
    if (!parse_filter_expr(expr, schema, &fx, why)) return false;
    *out = expr;
    return true;
}
