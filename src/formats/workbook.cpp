// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// In-memory tables and spreadsheets (xlsx, ods).

#include "internal.hpp"
#include <arrow/util/value_parsing.h>
#include <functional>

// ── Workbook source (xlsx, ods) ──────────────────────────────────────────────
//
// Multi-sheet files have one source per sheet. The sheet that is read first
// is an in-memory table built from CSV text, whose column types Arrow's CSV
// reader infers (numbers, booleans, ISO 8601 dates); open_sibling_sheets()
// returns the others, read when their tab is.

// Quote one CSV cell for inclusion in an in-memory buffer that we then
// feed to Arrow's CSV reader. RFC 4180 rules: wrap in "..." iff the cell
// contains a comma, double-quote, CR, or LF, and double any internal ".
static void csv_append_quoted(std::string& out, const char* s) {
    if (!s) return;
    bool needs_quote = false;
    for (const char* p = s; *p; ++p) {
        if (*p == ',' || *p == '"' || *p == '\n' || *p == '\r') {
            needs_quote = true; break;
        }
    }
    if (!needs_quote) { out += s; return; }
    out += '"';
    for (const char* p = s; *p; ++p) {
        if (*p == '"') out += '"';
        out += *p;
    }
    out += '"';
}

// Parse a complete CSV byte buffer into an arrow::Table via Arrow's CSV
// TableReader. Type inference (int / float / bool / ISO-8601 date /
// string) is whatever Arrow's CSV converter does. For the tables of Markdown
// and HTML documents; a spreadsheet's go through SheetRows.
arrow::Result<std::shared_ptr<arrow::Table>>
csv_buffer_to_table(const std::string& buf) {
    auto in_buf = std::make_shared<arrow::Buffer>(
        reinterpret_cast<const uint8_t*>(buf.data()), (int64_t)buf.size());
    auto in_stream = std::make_shared<arrow::io::BufferReader>(in_buf);

    auto ropts = arrow::csv::ReadOptions::Defaults();
    ropts.use_threads = true;
    auto popts = arrow::csv::ParseOptions::Defaults();
    popts.delimiter = ',';
    auto copts = arrow::csv::ConvertOptions::Defaults();
    copts.strings_can_be_null = true;          // empty cell → null

    // Leading-zero IDs: keep a column like "007" as utf8 instead of letting
    // inference drop the zeros. The buffer is in memory — tokenise the header
    // (line 0) and a sample of data rows directly, then force those columns.
    {
        std::vector<std::string> header, sample;
        std::string line;
        size_t i = 0;
        while (i < buf.size() && sample.size() < 200) {
            size_t nl = buf.find('\n', i);
            line.assign(buf, i, (nl == std::string::npos ? buf.size() : nl) - i);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            i = (nl == std::string::npos) ? buf.size() : nl + 1;
            if (line.empty()) continue;
            if (header.empty()) split_delimited_line(line, ',', &header);
            else                sample.push_back(line);
        }
        for (const auto& name : leading_zero_columns(sample, ',', header))
            copts.column_types[name] = arrow::utf8();
    }
    // A cell's text may have line breaks; blocks are then cut outside quotes.
    popts.newlines_in_values = buf.find('"') != std::string::npos;

    ARROW_ASSIGN_OR_RAISE(auto reader, arrow::csv::TableReader::Make(
        arrow::io::default_io_context(), in_stream, ropts, popts, copts));
    return reader->Read();
}

// Whether Arrow's CSV reader would read this text cell as another value than
// the one it shows: 007, 1.10, 2310009E13, a 20-digit id, TRUE, 10:30. Text
// such as 12 or 2024-01-05 converts and prints the same.
static bool text_changes_on_conversion(const std::string& v) {
    const size_t a = v.find_first_not_of(" \t"), b = v.find_last_not_of(" \t");
    if (a == std::string::npos) return false;
    const char c = v[a];
    // How every number, date, inf / nan, true and false begins.
    if (!(c >= '0' && c <= '9') && !std::strchr("+-.iInNtTfF", c)) return false;
    const std::string t = v.substr(a, b - a + 1);
    int64_t i = 0;
    double d = 0;
    if (arrow::internal::ParseValue<arrow::Int64Type>(t.data(), t.size(), &i))
        // Past 2^53 a decimal elsewhere in the column would round it.
        return std::to_string(i) != v || i > (int64_t(1) << 53) || i < -(int64_t(1) << 53);
    if (arrow::internal::ParseValue<arrow::DoubleType>(t.data(), t.size(), &d)) {
        char buf[40];
        return std::string_view(buf, exact_float_chars(d, false, buf)) != v;
    }
    if (t == "True" || t == "TRUE" || t == "False" || t == "FALSE") return true;
    if (t.find_first_not_of("0123456789-:.TZ +") != std::string::npos || t.find_first_of("-:") == std::string::npos)
        return false;
    // Dates and times print as 2024-01-05, 10:30:00 and 2024-01-05 10:30:00.
    static const char* const kShown[] = {"dddd-dd-dd", "dd:dd:dd", "dddd-dd-dd dd:dd:dd"};
    for (const char* shape : kShown) {
        bool same = std::strlen(shape) == v.size();
        for (size_t k = 0; same && k < v.size(); ++k)
            same = shape[k] == 'd' ? v[k] >= '0' && v[k] <= '9' : v[k] == shape[k];
        if (same) return false;
    }
    return true;
}

// A sheet's rows on their way to an Arrow table: the first one names the
// columns, the others are kept as CSV text whose column types Arrow's reader
// infers. Rows may differ in width: each is padded to the widest, and a column
// past the first row is named "colN".
struct SheetRows {
    std::vector<std::string> names;
    std::vector<std::string> rows;       // comma-joined, without padding
    std::vector<size_t>      widths;
    std::vector<bool>        text_cols;  // some text cell would change on conversion
    bool                     has_names = false;

    bool empty() const { return !has_names; }
    // A cell stored as text, in column `col` of a row below the names.
    void note_text(size_t col, const std::string& v) {
        if (col < text_cols.size() && text_cols[col]) return;
        if (!text_changes_on_conversion(v)) return;
        if (text_cols.size() <= col) text_cols.resize(col + 1);
        text_cols[col] = true;
    }
    size_t width() const {
        size_t w = names.size();
        for (size_t x : widths) w = std::max(w, x);
        return w;
    }

    arrow::Result<std::shared_ptr<arrow::Table>> table() const {
        const size_t n = width();
        std::vector<std::string> shown = names;
        for (size_t c = shown.size(); c < n; ++c) shown.push_back("col" + std::to_string(c + 1));
        if (rows.empty()) {
            arrow::FieldVector fields;
            for (const auto& name : shown) fields.push_back(arrow::field(name, arrow::null()));
            return arrow::Table::MakeEmpty(arrow::schema(fields));
        }
        size_t bytes = 0;
        for (size_t i = 0; i < rows.size(); ++i) bytes += rows[i].size() + (n - widths[i]) + 1;
        std::string buf;
        buf.reserve(bytes);
        for (size_t i = 0; i < rows.size(); ++i) {
            buf += rows[i];
            buf.append(n - widths[i], ',');
            buf += '\n';
        }
        auto ropts = arrow::csv::ReadOptions::Defaults();
        auto popts = arrow::csv::ParseOptions::Defaults();
        auto copts = arrow::csv::ConvertOptions::Defaults();
        popts.newlines_in_values = buf.find('"') != std::string::npos;
        copts.strings_can_be_null = true;          // empty cell → null
        // By position: two columns may share a name.
        for (size_t c = 0; c < n; ++c) {
            ropts.column_names.push_back(std::to_string(c));
            if (c < text_cols.size() && text_cols[c]) copts.column_types[ropts.column_names.back()] = arrow::utf8();
        }
        ARROW_ASSIGN_OR_RAISE(auto reader, arrow::csv::TableReader::Make(
            arrow::io::default_io_context(),
            std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(std::move(buf))), ropts, popts, copts));
        ARROW_ASSIGN_OR_RAISE(auto table, reader->Read());
        return table->RenameColumns(shown);
    }
};

// ── Excel (.xlsx / .xlsm) source ─────────────────────────────────────────────
//
// An OOXML workbook is a ZIP of XML parts, read with minizip and expat:
//   _rels/.rels                    → the workbook part (xl/workbook.xml)
//   xl/workbook.xml                → sheet names in tab order, the date system
//   xl/_rels/workbook.xml.rels     → each sheet's part, sharedStrings, styles
//   xl/styles.xml                  → which cell styles show a number as a date
//   xl/sharedStrings.xml           → the text of cells of type "s"
//   xl/worksheets/sheetN.xml       → <row><c r="B2" s="style" t="type"><v>…
// Element names may carry any namespace prefix, so only local names count.
// A sheet's cells become SheetRows, as ODS's do.

namespace {
const char* xml_local(const char* name) {
    const char* colon = std::strrchr(name, ':');
    return colon ? colon + 1 : name;
}
bool xml_is(const char* name, const char* local) { return std::strcmp(xml_local(name), local) == 0; }
// The attribute `key`, with exactly that name (r:id is asked for as "id"
// through xml_attr_ns).
const char* xml_attr(const char** atts, const char* key) {
    for (int i = 0; atts && atts[i]; i += 2)
        if (std::strcmp(atts[i], key) == 0) return atts[i + 1];
    return nullptr;
}
const char* xml_attr_ns(const char** atts, const char* local) {
    for (int i = 0; atts && atts[i]; i += 2)
        if (std::strchr(atts[i], ':') && xml_is(atts[i], local)) return atts[i + 1];
    return nullptr;
}
bool xml_true(const char* v) { return v && (std::strcmp(v, "1") == 0 || std::strcmp(v, "true") == 0); }

// The handlers of one part's parse.
struct XmlHandler {
    XML_Parser parser = nullptr;
    bool       stopped = false;
    void stop() { stopped = true; XML_StopParser(parser, XML_FALSE); }
    virtual void start(const char* name, const char** atts) = 0;
    virtual void end(const char*) {}
    virtual void text(const char*, int) {}
    virtual ~XmlHandler() = default;
};
void XMLCALL xml_on_start(void* ud, const char* name, const char** atts) {
    static_cast<XmlHandler*>(ud)->start(name, atts);
}
void XMLCALL xml_on_end(void* ud, const char* name) { static_cast<XmlHandler*>(ud)->end(name); }
void XMLCALL xml_on_text(void* ud, const char* s, int n) { static_cast<XmlHandler*>(ud)->text(s, n); }

// Parse the part `entry` of the zip at `path`. `missing` (optional) is set,
// with no error, when the zip has no such part.
std::string zip_xml_parse(const std::string& path, const std::string& entry, XmlHandler* h,
                          bool* missing = nullptr) {
    unzFile zf = unzOpen(path.c_str());
    if (!zf) return "Cannot open '" + path + "' as Excel (.xlsx / .xlsm): not a zip file";
    std::unique_ptr<void, int (*)(unzFile)> zguard(zf, unzClose);
    if (unzLocateFile(zf, entry.c_str(), 1) != UNZ_OK && unzLocateFile(zf, entry.c_str(), 2) != UNZ_OK) {
        if (missing) { *missing = true; return ""; }
        return "'" + path + "': not an Excel workbook (missing " + entry + ")";
    }
    if (unzOpenCurrentFile(zf) != UNZ_OK) return "'" + path + "': cannot read " + entry + " inside the zip";
    XML_Parser p = XML_ParserCreate(nullptr);
    if (!p) return "Error parsing '" + path + "': expat: cannot create parser";
    std::unique_ptr<std::remove_pointer_t<XML_Parser>, decltype(&XML_ParserFree)> guard(p, XML_ParserFree);
    XML_SetUserData(p, h);
    XML_SetElementHandler(p, xml_on_start, xml_on_end);
    XML_SetCharacterDataHandler(p, xml_on_text);
    h->parser = p;
    std::vector<char> chunk(256 * 1024);
    while (true) {
        const int n = unzReadCurrentFile(zf, chunk.data(), (unsigned)chunk.size());
        if (n < 0) return "'" + path + "': error inflating " + entry;
        const enum XML_Status st = XML_Parse(p, chunk.data(), n, n == 0);
        if (h->stopped) { unzCloseCurrentFile(zf); return ""; }
        if (st != XML_STATUS_OK)
            return "Error parsing '" + path + "': " + entry + ": " + XML_ErrorString(XML_GetErrorCode(p));
        if (n == 0) break;
    }
    // The checksum is compared here, once the whole part was read.
    if (unzCloseCurrentFile(zf) != UNZ_OK) return "'" + path + "': " + entry + " is damaged (checksum)";
    return "";
}

// "_x000D_" is how OOXML text writes a character XML cannot hold.
std::string ooxml_unescape(const std::string& s) {
    size_t at = s.find("_x");
    if (at == std::string::npos) return s;
    std::string out;
    size_t from = 0;
    for (; at != std::string::npos; at = s.find("_x", at)) {
        unsigned v = 0;
        bool ok = at + 7 <= s.size() && s[at + 6] == '_';
        for (size_t i = at + 2; ok && i < at + 6; ++i) {
            const unsigned char c = (unsigned char)s[i];
            if (!std::isxdigit(c)) ok = false;
            else v = v * 16 + (unsigned)(std::isdigit(c) ? c - '0' : std::tolower(c) - 'a' + 10);
        }
        // Half of a surrogate pair is no character.
        if (!ok || v == 0 || (v >= 0xD800 && v < 0xE000)) { at += 2; continue; }
        out.append(s, from, at - from);
        if (v < 0x80) out += (char)v;
        else if (v < 0x800) { out += (char)(0xC0 | (v >> 6)); out += (char)(0x80 | (v & 0x3F)); }
        else {
            out += (char)(0xE0 | (v >> 12));
            out += (char)(0x80 | ((v >> 6) & 0x3F));
            out += (char)(0x80 | (v & 0x3F));
        }
        from = at += 7;
    }
    return out.append(s, from, std::string::npos);
}

// How a cell style shows a number: as itself, a date and time, a time of day
// or an elapsed time ([h]:mm).
enum class NumberKind : uint8_t { Plain, Date, Time, Elapsed };

// The kind of a number format's code, from its first section (positive
// numbers): the letters outside quotes, escapes and [colour] / [$locale]
// brackets.
NumberKind number_kind_of_code(const std::string& code) {
    bool day = false, clock = false, m = false, elapsed = false;
    for (size_t i = 0; i < code.size() && code[i] != ';'; ++i) {
        const char c = (char)std::tolower((unsigned char)code[i]);
        if (c == '"') {
            while (++i < code.size() && code[i] != '"') {}
        } else if (c == '\\' || c == '_' || c == '*') {
            ++i;
        } else if (c == '[') {
            const size_t close = code.find(']', i);
            if (close == std::string::npos) break;
            std::string in = code.substr(i + 1, close - i - 1);
            for (char& x : in) x = (char)std::tolower((unsigned char)x);
            if (!in.empty() && (in[0] == 'h' || in[0] == 'm' || in[0] == 's') &&
                in.find_first_not_of(in[0]) == std::string::npos)
                elapsed = true;
            i = close;
        } else if (c == 'g' && code.compare(i, 7, "General") == 0) {
            i += 6;
        } else if (c == 'a' && (code.compare(i, 5, "AM/PM") == 0 || code.compare(i, 5, "am/pm") == 0)) {
            i += 4;
        } else if (c == 'y' || c == 'd') {
            day = true;
        } else if (c == 'h' || c == 's') {
            clock = true;
        } else if (c == 'm') {
            m = true;   // a month, or minutes beside hours or seconds
        }
    }
    if (day) return NumberKind::Date;
    if (elapsed) return NumberKind::Elapsed;
    if (clock) return NumberKind::Time;
    return m ? NumberKind::Date : NumberKind::Plain;
}

// The formats every workbook has without listing them (ECMA-376 18.8.30),
// the East Asian date formats included.
NumberKind number_kind_of_builtin(int id) {
    if ((id >= 14 && id <= 17) || id == 22 || (id >= 27 && id <= 31) || id == 36 || (id >= 50 && id <= 58))
        return NumberKind::Date;
    if ((id >= 18 && id <= 21) || (id >= 32 && id <= 35) || id == 45 || id == 47) return NumberKind::Time;
    return id == 46 ? NumberKind::Elapsed : NumberKind::Plain;
}

// A date serial as ISO 8601 text: "2024-02-28", "2024-02-28 13:45:00",
// "13:45:00" for a time of day. False when the number is no date Excel shows
// (negative, after 9999), which stays a number.
bool serial_to_text(double v, NumberKind kind, bool date1904, std::string* out) {
    if (!(v >= 0) || v >= 2958466) return false;
    int64_t ms = std::llround(v * 86400000.0);
    int64_t days = ms / 86400000;
    ms %= 86400000;
    char buf[64];
    int n = 0;
    const bool time_only = kind == NumberKind::Elapsed || (kind == NumberKind::Time && days == 0);
    if (!time_only) {
        // Excel's 1900 system counts a 29 February 1900 that never was.
        const int64_t epoch = date1904 ? -24107 : days < 60 ? -25568 : -25569;
        // civil_from_days (H. Hinnant).
        const int64_t z = days + epoch + 719468;
        const int64_t era = z / 146097;
        const unsigned doe = (unsigned)(z - era * 146097);
        const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const unsigned mp = (5 * doy + 2) / 153;
        const unsigned month = mp < 10 ? mp + 3 : mp - 9;
        const int year = (int)(yoe + era * 400) + (month <= 2 ? 1 : 0);
        n = std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", year, month, doy - (153 * mp + 2) / 5 + 1);
        if (ms == 0) { out->assign(buf, (size_t)n); return true; }
        buf[n++] = ' ';
        days = 0;
    }
    const int64_t s = ms / 1000;
    n += std::snprintf(buf + n, sizeof buf - (size_t)n, "%02lld:%02d:%02d", (long long)(days * 24 + s / 3600),
                       (int)(s / 60 % 60), (int)(s % 60));
    if (ms % 1000) n += std::snprintf(buf + n, sizeof buf - (size_t)n, ".%03d", (int)(ms % 1000));
    out->assign(buf, (size_t)n);
    return true;
}

// What the sheets of a workbook share. Every parse opens the zip itself, so
// tabs can load on different threads; the shared strings are read once, by
// the first sheet that needs them.
struct XlsxBook {
    struct Sheet { std::string name, part; };
    std::string             path;
    std::vector<Sheet>      sheets;
    bool                    date1904 = false;
    std::vector<NumberKind> styles;          // per cellXfs entry
    std::string             strings_part;    // "" when the workbook has none

    const std::vector<std::string>& strings(std::string* err) const {
        std::call_once(strings_once_, [this] { strings_err_ = load_strings(); });
        *err = strings_err_;
        return strings_;
    }

private:
    mutable std::once_flag           strings_once_;
    mutable std::vector<std::string> strings_;
    mutable std::string              strings_err_;
    std::string load_strings() const {
        struct H final : XmlHandler {
            std::vector<std::string>* out;
            bool in_si = false, in_t = false;
            int  phonetic = 0;   // inside <rPh>, the reading of East Asian text
            std::string cur;
            void start(const char* name, const char**) override {
                if (xml_is(name, "si")) { in_si = true; cur.clear(); }
                else if (xml_is(name, "rPh")) ++phonetic;
                else if (xml_is(name, "t")) in_t = in_si && !phonetic;
            }
            void end(const char* name) override {
                if (xml_is(name, "si")) { in_si = false; out->push_back(ooxml_unescape(cur)); }
                else if (xml_is(name, "rPh")) --phonetic;
                else if (xml_is(name, "t")) in_t = false;
            }
            void text(const char* s, int n) override { if (in_t) cur.append(s, (size_t)n); }
        } h;
        h.out = &strings_;
        return strings_part.empty() ? "" : zip_xml_parse(path, strings_part, &h);
    }
};

// "../worksheets/sheet1.xml" seen from the part `from`; "/xl/…" is from the root.
std::string resolve_part(const std::string& from, const std::string& target) {
    std::string full = !target.empty() && target[0] == '/'
        ? target : from.substr(0, from.rfind('/') == std::string::npos ? 0 : from.rfind('/') + 1) + target;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= full.size()) {
        size_t e = full.find('/', i);
        if (e == std::string::npos) e = full.size();
        const std::string p = full.substr(i, e - i);
        if (p == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!p.empty() && p != ".") parts.push_back(p);
        i = e + 1;
    }
    std::string out;
    for (const auto& p : parts) out += (out.empty() ? "" : "/") + p;
    return out;
}

struct XlsxRelation { std::string type, target; };   // type: the last word of its URI
std::string read_relations(const std::string& path, const std::string& part,
                           std::map<std::string, XlsxRelation>* out, bool* missing) {
    struct H final : XmlHandler {
        std::map<std::string, XlsxRelation>* out;
        void start(const char* name, const char** atts) override {
            if (!xml_is(name, "Relationship")) return;
            const char* id = xml_attr(atts, "Id");
            const char* type = xml_attr(atts, "Type");
            const char* target = xml_attr(atts, "Target");
            if (!id || !type || !target) return;
            const char* slash = std::strrchr(type, '/');
            (*out)[id] = {slash ? slash + 1 : type, target};
        }
    } h;
    h.out = out;
    const size_t slash = part.rfind('/');
    const std::string dir = slash == std::string::npos ? "" : part.substr(0, slash + 1);
    return zip_xml_parse(path, dir + "_rels/" + part.substr(dir.size()) + ".rels", &h, missing);
}

std::string open_xlsx_book(const std::string& path, XlsxBook* book) {
    book->path = path;
    std::string workbook = "xl/workbook.xml";
    std::map<std::string, XlsxRelation> rels;
    bool none = false;
    if (auto e = read_relations(path, "", &rels, &none); !e.empty()) return e;
    for (const auto& [id, r] : rels)
        if (r.type == "officeDocument") workbook = resolve_part("", r.target);
    rels.clear();
    if (auto e = read_relations(path, workbook, &rels, &none); !e.empty()) return e;

    struct WorkbookH final : XmlHandler {
        std::vector<std::pair<std::string, std::string>> sheets;   // name, relation id
        bool date1904 = false;
        void start(const char* name, const char** atts) override {
            if (xml_is(name, "workbookPr")) date1904 = xml_true(xml_attr(atts, "date1904"));
            if (!xml_is(name, "sheet")) return;
            const char* n = xml_attr(atts, "name");
            const char* id = xml_attr_ns(atts, "id");
            if (n && id) sheets.emplace_back(ooxml_unescape(n), id);
        }
    } wb;
    if (auto e = zip_xml_parse(path, workbook, &wb); !e.empty()) return e;
    book->date1904 = wb.date1904;
    for (const auto& [name, id] : wb.sheets) {
        const auto r = rels.find(id);
        // A chart sheet has no cells.
        if (r != rels.end() && r->second.type == "worksheet")
            book->sheets.push_back({name, resolve_part(workbook, r->second.target)});
    }
    std::string styles;
    for (const auto& [id, r] : rels) {
        if (r.type == "sharedStrings") book->strings_part = resolve_part(workbook, r.target);
        if (r.type == "styles") styles = resolve_part(workbook, r.target);
    }
    if (styles.empty()) return "";

    struct StylesH final : XmlHandler {
        std::map<int, NumberKind> custom;
        std::vector<int> formats;
        bool in_xfs = false;
        // A <dxf> (conditional formatting) has <numFmt> elements of its own,
        // whose ids are not the cells'.
        bool in_formats = false;
        void start(const char* name, const char** atts) override {
            if (xml_is(name, "cellXfs")) in_xfs = true;
            if (xml_is(name, "numFmts")) in_formats = true;
            const char* id = xml_attr(atts, "numFmtId");
            if (in_formats && xml_is(name, "numFmt")) {
                const char* code = xml_attr(atts, "formatCode");
                if (id && code) custom[std::atoi(id)] = number_kind_of_code(code);
            } else if (in_xfs && xml_is(name, "xf")) {
                formats.push_back(id ? std::atoi(id) : 0);
            }
        }
        void end(const char* name) override {
            if (xml_is(name, "cellXfs")) in_xfs = false;
            if (xml_is(name, "numFmts")) in_formats = false;
        }
    } st;
    none = false;
    if (auto e = zip_xml_parse(path, styles, &st, &none); !e.empty()) return e;
    for (int id : st.formats) {
        const auto c = st.custom.find(id);
        book->styles.push_back(c != st.custom.end() ? c->second : number_kind_of_builtin(id));
    }
    return "";
}

// One sheet's cells as CSV rows. Rows without a value are left out.
struct XlsxSheetH final : XmlHandler {
    const XlsxBook* book = nullptr;
    const std::vector<std::string>* strings = nullptr;
    bool   probe = false;        // only find out whether any cell has a value
    bool   any = false;
    std::string error;
    SheetRows   out;

    static constexpr int kMaxCols = 16384;       // XFD, Excel's last column

    std::string line;            // the open row up to its last value
    int  next_col = 0;           // the column of a cell without a reference
    int  col = 0;                // the open cell's
    int  written = 0;            // columns in `line`
    bool in_row = false, in_cell = false, in_v = false, in_is = false, in_t = false;
    int  phonetic = 0;
    NumberKind kind = NumberKind::Plain;
    char type = 'n';             // n number, s shared string, t text, b boolean, d ISO date
    std::string value;

    void start(const char* name, const char** atts) override {
        if (in_cell) {
            if (xml_is(name, "v")) { in_v = true; value.clear(); }
            else if (xml_is(name, "is")) { in_is = true; value.clear(); }
            else if (xml_is(name, "rPh")) ++phonetic;
            else if (xml_is(name, "t")) in_t = in_is && !phonetic;
        } else if (xml_is(name, "row")) {
            in_row = true;
            line.clear();
            next_col = written = 0;
        } else if (in_row && xml_is(name, "c")) {
            in_cell = true;
            value.clear();
            col = next_col;
            if (const char* r = xml_attr(atts, "r")) {
                int c = 0;
                for (; std::isalpha((unsigned char)*r) && c <= kMaxCols; ++r)
                    c = c * 26 + (std::toupper((unsigned char)*r) - 'A' + 1);
                if (c > 0) col = c - 1;
            }
            next_col = col + 1;
            const char* t = xml_attr(atts, "t");
            type = !t || !*t ? 'n' : std::strcmp(t, "s") == 0 ? 's' : *t == 'b' ? 'b' : *t == 'd' ? 'd'
                 : *t == 'n' ? 'n' : 't';       // str, inlineStr, e
            const char* s = xml_attr(atts, "s");
            const int style = s ? std::atoi(s) : 0;
            kind = style >= 0 && (size_t)style < book->styles.size() ? book->styles[(size_t)style]
                                                                      : NumberKind::Plain;
        }
    }
    void text(const char* s, int n) override {
        if (in_v || in_t) value.append(s, (size_t)n);
    }
    void end(const char* name) override {
        if (xml_is(name, "v")) in_v = false;
        else if (xml_is(name, "t")) in_t = false;
        else if (xml_is(name, "rPh")) { if (phonetic) --phonetic; }
        else if (xml_is(name, "is")) in_is = false;
        else if (in_cell && xml_is(name, "c")) { in_cell = false; cell(); }
        else if (in_row && xml_is(name, "row")) {
            in_row = false;
            if (!written) return;
            if (out.has_names) { out.rows.push_back(line); out.widths.push_back((size_t)written); }
            else out.has_names = true;
        } else if (xml_is(name, "sheetData") && !stopped) {
            stop();   // what follows (merges, links, drawings) is not needed
        }
    }
    void cell() {
        if (value.empty() || stopped) return;
        if (probe) { any = true; stop(); return; }
        bool is_text = false;
        const std::string* v = &value;
        switch (type) {
            case 's': {
                const std::optional<size_t> i = index_of(value);
                if (!i || *i >= strings->size()) {
                    error = "a cell of row " + std::to_string(row_number()) + " refers to shared string " +
                            value + " of " + std::to_string(strings->size());
                    stop();
                    return;
                }
                v = &(*strings)[*i];
                is_text = true;
                break;
            }
            case 't': value = ooxml_unescape(value); is_text = true; break;
            case 'b': value = value == "1" ? "true" : value == "0" ? "false" : value; break;
            case 'd': break;
            default: number(); break;
        }
        if (v->empty()) return;
        if (col >= kMaxCols || col < written) {
            error = "a cell of row " + std::to_string(row_number()) + " has a column out of order or past XFD";
            stop();
            return;
        }
        any = true;
        if (!out.has_names) {
            out.names.resize((size_t)col);
            out.names.push_back(*v);
        } else {
            if (is_text) out.note_text((size_t)col, *v);
            line.append((size_t)(col - written + (written ? 1 : 0)), ',');
            csv_append_quoted(line, v->c_str());
        }
        written = col + 1;
    }
    size_t row_number() const { return out.rows.size() + (out.has_names ? 2 : 1); }
    static std::optional<size_t> index_of(const std::string& s) {
        size_t v = 0;
        const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
        return r.ec == std::errc() && r.ptr == s.data() + s.size() ? std::optional<size_t>(v) : std::nullopt;
    }
    // A date style turns the serial into a date. Excel stores 5.1 as
    // 5.0999999999999996: write the shortest text of the same double.
    void number() {
        const bool dated = kind != NumberKind::Plain;
        if (!dated && (value.size() < 17 || value.find('.') == std::string::npos)) return;
        NumberLiteral n;
        if (!parse_number(value, &n)) return;
        if (dated) { serial_to_text(n.as_double(), kind, book->date1904, &value); return; }
        char buf[40];
        const auto r = std::to_chars(buf, buf + sizeof buf, n.as_double());
        if (r.ec == std::errc()) value.assign(buf, r.ptr);
    }
};

// Whether a sheet has any value: parsed up to the first one.
arrow::Result<bool> xlsx_sheet_has_cells(const XlsxBook& book, const XlsxBook::Sheet& sheet) {
    XlsxSheetH h;
    h.book = &book;
    h.probe = true;
    if (auto e = zip_xml_parse(book.path, sheet.part, &h); !e.empty()) return arrow::Status::IOError(e);
    return h.any;
}

arrow::Result<std::shared_ptr<arrow::Table>> xlsx_sheet_to_table(const XlsxBook& book, const XlsxBook::Sheet& sheet) {
    std::string err;
    XlsxSheetH h;
    h.book = &book;
    h.strings = &book.strings(&err);
    if (err.empty()) err = zip_xml_parse(book.path, sheet.part, &h);
    if (err.empty() && !h.error.empty()) err = "'" + book.path + "': sheet '" + sheet.name + "': " + h.error;
    if (!err.empty()) return arrow::Status::IOError(err);
    // Every row is padded to the widest: one stray cell in a far column of a
    // long sheet is gigabytes of commas.
    const size_t widest = h.out.width();
    if (widest * h.out.rows.size() > (size_t(1) << 30))
        return arrow::Status::CapacityError("'", book.path, "': sheet '", sheet.name, "' has ", h.out.rows.size() + 1,
                                            " rows of ", widest, " columns, too many to read");
    if (h.out.empty()) return arrow::Table::Make(arrow::schema({}), std::vector<std::shared_ptr<arrow::ChunkedArray>>{}, 0);
    return h.out.table();
}
}  // namespace

class DeferredSheetSource final : public WorkbookSource {
    using Load = std::function<arrow::Result<std::shared_ptr<arrow::Table>>()>;
    std::string           sheet_;
    mutable Load          load_;
    mutable arrow::Status status_;
    void                  build() const {
        if (!load_) return;
        auto result = load_();
        load_       = {};
        auto* self  = const_cast<DeferredSheetSource*>(this);
        if (result.ok())
            self->replace_table(*result, MemoryTableSource::footer());
        else
            status_ = result.status();
    }

public:
    DeferredSheetSource(std::string path, std::string sheet, std::string format, Load load)
        : WorkbookSource(arrow::Table::Make(arrow::schema({}),
                                            std::vector<std::shared_ptr<arrow::ChunkedArray>>{}, 0),
                         std::move(path), "Format: " + format + "  |  Sheet: " + sheet),
          sheet_(std::move(sheet)),
          load_(std::move(load)) {}
    std::string                    tab_label() const override { return sheet_; }
    std::shared_ptr<arrow::Schema> schema() const override {
        build();
        return MemoryTableSource::schema();
    }
    int64_t total_rows() const override {
        build();
        return MemoryTableSource::total_rows();
    }
    int num_chunks() const override {
        build();
        return MemoryTableSource::num_chunks();
    }
    ChunkMeta chunk_meta(int i) const override {
        build();
        return MemoryTableSource::chunk_meta(i);
    }
    arrow::Status read_status() const override {
        build();
        return status_;
    }
    arrow::Status read_chunk(int i, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        build();
        ARROW_RETURN_NOT_OK(status_);
        return MemoryTableSource::read_chunk(i, cols, out);
    }
    std::vector<std::unique_ptr<TabularSource>> open_sibling_sheets() const override { return {}; }
};

class XlsxSource : public WorkbookSource {
    std::shared_ptr<XlsxBook>     book_;
    XlsxBook::Sheet               sheet_;
    std::vector<XlsxBook::Sheet>  siblings_;

    XlsxSource(std::shared_ptr<arrow::Table> table, std::string footer, std::shared_ptr<XlsxBook> book,
               XlsxBook::Sheet sheet, std::vector<XlsxBook::Sheet> siblings)
        : WorkbookSource(std::move(table), book->path, std::move(footer)),
          book_(std::move(book)), sheet_(std::move(sheet)), siblings_(std::move(siblings)) {}

public:
    // The first sheet with a value is read; the others that have one are its
    // siblings, read when their tab is. An empty sheet gets no tab.
    static std::string open_first(const std::string& path, std::unique_ptr<XlsxSource>* out) {
        auto book = std::make_shared<XlsxBook>();
        if (auto e = open_xlsx_book(path, book.get()); !e.empty()) return e;
        if (book->sheets.empty()) return "'" + path + "': Excel file has no sheets";
        std::vector<XlsxBook::Sheet> filled;
        for (const auto& s : book->sheets) {
            auto has = xlsx_sheet_has_cells(*book, s);
            // A sheet that cannot be read keeps its tab, which says why.
            if (!has.ok() || *has) filled.push_back(s);
        }
        if (filled.empty()) return "'" + path + "': every sheet of the Excel file is empty";
        auto table = xlsx_sheet_to_table(*book, filled.front());
        if (!table.ok()) return table.status().message();
        std::string footer = "Format: Excel  |  Sheet: " + filled.front().name;
        if (filled.size() > 1) footer += "  |  +" + std::to_string(filled.size() - 1) + " more sheet(s)";
        out->reset(new XlsxSource(*table, std::move(footer), std::move(book), filled.front(),
                                  {filled.begin() + 1, filled.end()}));
        return "";
    }

    std::string tab_label() const override { return sheet_.name; }

    std::vector<std::unique_ptr<TabularSource>> open_sibling_sheets() const override {
        std::vector<std::unique_ptr<TabularSource>> out;
        for (const auto& s : siblings_)
            out.push_back(std::make_unique<DeferredSheetSource>(
                path(), s.name, "Excel", [book = book_, s] { return xlsx_sheet_to_table(*book, s); }));
        return out;
    }
};

std::string open_xlsx_source(const std::string& path, std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<XlsxSource> s;
    std::string e = XlsxSource::open_first(path, &s);
    if (e.empty()) *out = std::move(s);
    return e;
}

// ── OpenDocument Spreadsheet (.ods) source ───────────────────────────────────
//
// .ods is a ZIP archive whose `content.xml` carries the spreadsheet body
// in OpenDocument SpreadsheetML. We unzip content.xml with minizip and
// SAX-parse it with expat into SheetRows, as the xlsx reader does.
//
// Element grammar (only the parts we care about):
//   <table:table table:name="…">                  ← sheet
//     <table:table-row table:number-rows-repeated="N">
//       <table:table-cell office:value-type="…"
//                          office:value="…"
//                          office:date-value="…"
//                          office:boolean-value="…"
//                          table:number-columns-repeated="K">
//         <text:p>display-text</text:p>           ← cell text
//       </table:table-cell>
//     </table:table-row>
//   </table:table>
//
// Type policy:
//   value-type="float" / "percentage" / "currency" → use office:value
//   value-type="date"                               → use office:date-value
//   value-type="boolean"                            → use office:boolean-value
//   value-type="time"                               → use office:time-value
//   anything else (string, missing, …)              → use accumulated text
// The typed attribute (when present) is canonical and locale-free, so it
// feeds Arrow's CSV type inference reliably even if the spreadsheet
// formats numbers with thousands separators.
//
// Compaction: ODS aggressively uses table:number-{columns,rows}-repeated
// to collapse long runs of identical / empty cells. We honour the cell
// repeat by emitting the cell N times — *unless* it's trailing-empty,
// in which case it would balloon the CSV. We detect trailing empties by
// buffering the row's cells and dropping the empty suffix at row close.

// Position of the current event in the XML stream, and its length (-1 when
// unknown). Expat before 2.9 has only the `long` forms, 32 bits on Windows:
// a sheet past 2 GiB there then gets no span and is found by a full parse.
static int64_t ods_byte_index(XML_Parser p) {
#if XML_MAJOR_VERSION > 2 || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION >= 9)
    return XML_GetCurrentByteIndex64(p);
#else
    return (int64_t)XML_GetCurrentByteIndex(p);
#endif
}
static int64_t ods_byte_count(XML_Parser p) {
#if XML_MAJOR_VERSION > 2 || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION >= 9)
    return XML_GetCurrentByteCount64(p);
#else
    return (int64_t)XML_GetCurrentByteCount(p);
#endif
}

namespace {
struct OdsParserState {
    // Every sheet in document order: its name, whether any cell holds a
    // value (an empty sheet gets no tab), and the bytes of its table:table
    // element in the XML, [begin, end) (-1: unknown).
    struct Sheet { std::string name; bool nonempty = false; int64_t begin = -1, end = -1; };
    std::vector<Sheet> sheets;

    // Which sheet's text to keep: `target` >= 0 is a sheet's position in
    // `sheets`; -1 keeps the first non-empty sheet. Only that sheet's rows
    // are buffered; the others are scanned for a value and dropped.
    int          target = -1;
    bool         stop_after_target = false;  // stop parsing once it closes
    int          found = -1;                 // position of the sheet kept
    SheetRows    kept;                       // its rows
    bool         collect = false;            // keeping the current sheet's rows
    XML_Parser   parser = nullptr;
    bool         stopped = false;
    std::vector<int> open_tables;            // positions of the table:table elements open

    // Current sheet state.
    std::string row_csv;                 // bytes for the current row (un-terminated)
    std::vector<std::string> row_cells;  // cells buffered for trailing-empty trim
    std::vector<int>         row_repeat; // repeat count per buffered cell
    std::vector<bool>        row_text;   // whether the cell is stored as text
    int          row_repeat_count = 1;   // table:number-rows-repeated for this row
    bool         in_sheet = false;

    // Current cell state.
    int          cell_depth = 0;          // > 0 while inside a table:table-cell
    int          cell_repeat = 1;
    bool         cell_covered = false;    // table:covered-table-cell (merge filler)
    std::string  cell_value_type;         // office:value-type
    std::string  cell_typed_value;        // office:value / date-value / boolean-value
    std::string  cell_text;               // accumulated <text:p>
    bool         in_text_p = false;
    int          cell_paragraphs = 0;     // text:p children of the cell so far
    bool         after_space = false;     // white space in the XML now adds nothing
    int          note_depth = 0;          // cell_depth of an open comment; 0: none

    SheetRows    rows;                    // the current sheet's

    static const char* attr(const char** atts, const char* key) {
        for (int i = 0; atts && atts[i]; i += 2)
            if (std::strcmp(atts[i], key) == 0) return atts[i + 1];
        return nullptr;
    }
};
}  // namespace

static void XMLCALL ods_start(void* ud, const char* name, const char** atts) {
    auto* s = static_cast<OdsParserState*>(ud);
    // Everything inside a cell is that cell's content, a table:table too:
    // only its text:p text is kept, joined to the cell's. A sheet is a
    // table:table outside any cell. A comment (office:annotation) is no part of
    // the text. White space is written as elements: text:s is spaces.
    if (s->cell_depth > 0) {
        s->cell_depth++;
        if (s->note_depth) return;
        if (std::strcmp(name, "office:annotation") == 0) {
            s->note_depth = s->cell_depth;
        } else if (std::strcmp(name, "text:p") == 0) {
            if (s->cell_depth == 2 && s->cell_paragraphs++) s->cell_text += '\n';
            s->in_text_p = true;
            s->after_space = true;
        } else if (s->in_text_p && std::strcmp(name, "text:s") == 0) {
            const char* c = OdsParserState::attr(atts, "text:c");
            s->cell_text.append((size_t)std::clamp(c ? std::atoi(c) : 1, 1, 32767), ' ');
            s->after_space = false;
        } else if (s->in_text_p && std::strcmp(name, "text:tab") == 0) {
            s->cell_text += '\t';
            s->after_space = false;
        } else if (s->in_text_p && std::strcmp(name, "text:line-break") == 0) {
            s->cell_text += '\n';
            s->after_space = true;
        }
        return;
    }
    if (std::strcmp(name, "table:table") == 0) {
        s->sheets.push_back({"Sheet" + std::to_string(s->sheets.size() + 1)});
        if (auto n = OdsParserState::attr(atts, "table:name"))
            s->sheets.back().name = n;
        if (s->parser) s->sheets.back().begin = ods_byte_index(s->parser);
        s->open_tables.push_back((int)s->sheets.size() - 1);
        s->in_sheet = true;
        s->collect = s->found < 0 &&
                     (s->target < 0 || s->target == (int)s->sheets.size() - 1);
        s->rows = {};
    } else if (s->in_sheet && std::strcmp(name, "table:table-row") == 0) {
        s->row_cells.clear();
        s->row_repeat.clear();
        s->row_text.clear();
        // table:number-rows-repeated repeats the whole row N times. Empty
        // repeated rows (trailing/filler) are still dropped by the
        // trailing-empty trim at row close; a *non-empty* repeated row is
        // emitted N times (capped) instead of losing the duplicates.
        s->row_repeat_count = 1;
        if (auto v = OdsParserState::attr(atts,
                                          "table:number-rows-repeated")) {
            int n = std::atoi(v);
            if (n > 1) s->row_repeat_count = n;
        }
    } else if (s->in_sheet &&
               (std::strcmp(name, "table:table-cell") == 0 ||
                std::strcmp(name, "table:covered-table-cell") == 0)) {
        // A table:covered-table-cell holds the grid positions a spanned
        // (merged) cell overlaps. It carries no value of its own but still
        // occupies columns; dropping it shifted every later column left. Treat
        // it as an empty cell so the columns after a merge stay aligned (what
        // pandas/odf do — the merged value stays in its top-left column).
        s->cell_depth = 1;
        s->cell_repeat = 1;
        s->cell_covered =
            std::strcmp(name, "table:covered-table-cell") == 0;
        s->cell_value_type.clear();
        s->cell_typed_value.clear();
        s->cell_text.clear();
        s->cell_paragraphs = 0;
        if (!s->cell_covered) {
            if (auto v = OdsParserState::attr(atts, "office:value-type"))
                s->cell_value_type = v;
            if (auto v = OdsParserState::attr(atts, "office:value"))
                s->cell_typed_value = v;
            else if (auto v = OdsParserState::attr(atts, "office:date-value"))
                s->cell_typed_value = v;
            else if (auto v = OdsParserState::attr(atts, "office:time-value"))
                s->cell_typed_value = v;
            else if (auto v = OdsParserState::attr(atts, "office:boolean-value"))
                s->cell_typed_value = v;
        }
        if (auto v = OdsParserState::attr(atts,
                                           "table:number-columns-repeated")) {
            int n = std::atoi(v);
            if (n > 0 && n < 1000000) s->cell_repeat = n;
        }
    }
}

static void XMLCALL ods_chardata(void* ud, const char* data, int len) {
    auto* s = static_cast<OdsParserState*>(ud);
    if (s->cell_depth <= 0 || !s->in_text_p || s->note_depth) return;
    for (int i = 0; i < len; ++i) {       // a run of white space is one space
        const char c = data[i];
        const bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r';
        if (!space) s->cell_text += c;
        else if (!s->after_space) s->cell_text += ' ';
        s->after_space = space;
    }
}

static void XMLCALL ods_end(void* ud, const char* name) {
    auto* s = static_cast<OdsParserState*>(ud);
    if (s->cell_depth > 0) {
        if (s->note_depth) {
            if (s->cell_depth-- == s->note_depth) s->note_depth = 0;
            return;
        }
        if (std::strcmp(name, "text:p") == 0) s->in_text_p = false;
        // The cell's own end tag (depth 1), not one of a table inside it.
        if (s->cell_depth == 1 &&
            (std::strcmp(name, "table:table-cell") == 0 ||
             std::strcmp(name, "table:covered-table-cell") == 0)) {
            // Pick the canonical value: typed attribute wins for numeric /
            // date / boolean cells; text is the fallback (string cells +
            // anything without office:value). A covered cell holds no value —
            // it only reserves the columns a merge spans.
            std::string v;
            bool is_text = false;
            if (s->cell_covered) {
                // empty placeholder — keeps later columns aligned
            } else if (!s->cell_typed_value.empty() &&
                       s->cell_value_type != "string" &&
                       !s->cell_value_type.empty()) {
                v = std::move(s->cell_typed_value);
            } else {
                v = std::move(s->cell_text);
                is_text = true;
                if (v.find_first_not_of('\n') == std::string::npos) v.clear();   // empty paragraphs
            }

            if (!v.empty() && !s->sheets.empty()) s->sheets.back().nonempty = true;
            if (s->collect) {
                s->row_cells.push_back(std::move(v));
                s->row_repeat.push_back(s->cell_repeat);
                s->row_text.push_back(is_text);
            }
            s->cell_depth = 0;
            s->cell_covered = false;
        } else {
            s->cell_depth--;
        }
        return;
    }
    if (s->in_sheet && std::strcmp(name, "table:table-row") == 0) {
        if (!s->collect) return;
        // Drop trailing empty cells so a million-column-wide repeated
        // empty doesn't poison the CSV. Keep the row only if it has at
        // least one non-empty cell.
        int last_nonempty = -1;
        for (int i = 0; i < (int)s->row_cells.size(); ++i)
            if (!s->row_cells[i].empty()) last_nonempty = i;
        if (last_nonempty < 0) return;  // entirely empty row → skip

        // The first row's copies, when it repeats, are data.
        int row_reps = std::min(s->row_repeat_count, 16384);   // no table repeats a row more often
        SheetRows& out = s->rows;
        if (!out.has_names) {
            out.has_names = true;
            for (int i = 0; i <= last_nonempty; ++i)
                out.names.insert(out.names.end(), (size_t)std::min(s->row_repeat[i], 16384), s->row_cells[i]);
            if (--row_reps == 0) return;
        }
        // Render the row as one comma-joined CSV fragment (no trailing pad).
        std::string line;
        size_t emitted = 0;
        for (int i = 0; i <= last_nonempty; ++i) {
            int reps = s->row_repeat[i];
            // Cap repeats sanely; ODS sometimes uses huge values for
            // "rest of the row" even when there's no real data.
            if (reps > 16384) reps = 16384;
            // Quote once, then repeat — a cell carrying a large
            // number-columns-repeated would otherwise re-scan and re-quote the
            // same value up to `reps` times.
            std::string quoted;
            csv_append_quoted(quoted, s->row_cells[i].c_str());
            for (int r = 0; r < reps; ++r) {
                if (s->row_text[i]) out.note_text(emitted, s->row_cells[i]);
                if (emitted) line += ',';
                line += quoted;
                ++emitted;
            }
        }
        // Emit the row table:number-rows-repeated times (non-empty rows only;
        // empty ones already returned above).
        for (int r = 0; r < row_reps; ++r) {
            out.rows.push_back(line);
            out.widths.push_back(emitted);
        }
    } else if (std::strcmp(name, "table:table") == 0) {
        if (!s->open_tables.empty()) {
            const int k = s->open_tables.back();
            s->open_tables.pop_back();
            const int64_t at = s->parser ? ods_byte_index(s->parser) : -1;
            const int64_t n = s->parser ? ods_byte_count(s->parser) : -1;
            if (at >= 0 && n > 0) s->sheets[(size_t)k].end = at + n;
        }
        if (s->collect && !s->sheets.empty()) {
            if (!s->rows.empty() || s->target >= 0) {
                s->kept = std::move(s->rows);
                s->found = (int)s->sheets.size() - 1;
            }
        }
        s->collect = false;
        s->rows = {};
        s->in_sheet = false;
        if (s->found >= 0 && s->stop_after_target && s->parser) {
            s->stopped = true;
            XML_StopParser(s->parser, XML_FALSE);
        }
    }
}

// Parse an ODS's content.xml (inflated from the zip in 64 KiB pieces) or a
// flat .fods file through `state`, without holding the document: only the
// target sheet's rows are kept (OdsParserState::target). With a span
// [begin, end), only those bytes are parsed — one table:table element, a
// well-formed document on its own (the parser does no namespace processing,
// and ODS declares no entities); the bytes before it are inflated or seeked
// past, not parsed.
static std::string ods_parse(const std::string& path, bool flat, OdsParserState* state,
                             int64_t begin = -1, int64_t end = -1) {
    const bool span = begin >= 0 && end > begin;
    XML_Parser p = XML_ParserCreate(nullptr);
    if (!p) return "Error parsing '" + path + "': expat: cannot create parser";
    std::unique_ptr<std::remove_pointer_t<XML_Parser>, decltype(&XML_ParserFree)> guard(p, XML_ParserFree);
    XML_SetUserData(p, state);
    XML_SetElementHandler(p, ods_start, ods_end);
    XML_SetCharacterDataHandler(p, ods_chardata);
    state->parser = p;
    // false: stop reading (an expat error, or the target sheet is done).
    auto feed = [&](const char* data, int n, bool last) -> bool {
        return XML_Parse(p, data, n, last ? 1 : 0) == XML_STATUS_OK;
    };
    auto parse_error = [&]() -> std::string {
        if (state->stopped) return "";
        return "Error parsing '" + path + "': expat: " + XML_ErrorString(XML_GetErrorCode(p));
    };
    char chunk[64 * 1024];
    int64_t left = span ? end - begin : INT64_MAX;   // bytes still to parse
    if (flat) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return "Cannot open '" + path + "'";
        if (span && !in.seekg(begin)) return "'" + path + "': read error";
        while (true) {
            in.read(chunk, (std::streamsize)std::min<int64_t>(sizeof(chunk), left));
            const std::streamsize n = in.gcount();
            if (in.bad()) return "'" + path + "': read error";
            left -= n;
            const bool last = left == 0 || n == 0 || (!span && n < (std::streamsize)sizeof(chunk));
            if (!feed(chunk, (int)n, last)) return parse_error();
            if (last) return "";
        }
    }
    unzFile zf = unzOpen(path.c_str());
    if (!zf) return "Cannot open '" + path + "' as ODS (zip)";
    std::unique_ptr<void, int (*)(unzFile)> zguard(zf, unzClose);
    if (unzLocateFile(zf, "content.xml", /*iCaseSensitivity=*/1) != UNZ_OK)
        return "'" + path + "': not an ODS (missing content.xml)";
    if (unzOpenCurrentFile(zf) != UNZ_OK)
        return "'" + path + "': cannot open content.xml inside the zip";
    std::string err;
    for (int64_t skip = span ? begin : 0; skip > 0;) {   // inflate past the bytes before the span
        const int n = unzReadCurrentFile(zf, chunk, (unsigned)std::min<int64_t>(sizeof(chunk), skip));
        if (n <= 0) { err = "'" + path + "': error inflating content.xml"; break; }
        skip -= n;
    }
    while (err.empty()) {
        const int n = unzReadCurrentFile(zf, chunk, (unsigned)std::min<int64_t>(sizeof(chunk), left));
        if (n < 0) { err = "'" + path + "': error inflating content.xml"; break; }
        left -= n;
        const bool last = n == 0 || left == 0;
        if (!feed(chunk, n, last)) { err = parse_error(); break; }
        if (last) break;
    }
    unzCloseCurrentFile(zf);
    return err;
}

class OdsSource : public WorkbookSource {
    // The other non-empty sheets: name and position in the document. A
    // sibling tab parses the document again when first read, keeping only
    // its sheet, so no sheet's text outlives its conversion to Arrow.
    struct Sibling { std::string name; int index; int64_t begin, end; };
    bool                      flat_ = false;
    std::string               sheet_;
    std::vector<Sibling>      sibling_sheets_;

    OdsSource(std::shared_ptr<arrow::Table> table, std::string path, std::string footer, bool flat,
              std::string sheet, std::vector<Sibling> siblings)
        : WorkbookSource(std::move(table), std::move(path), std::move(footer)),
          flat_(flat),
          sheet_(std::move(sheet)),
          sibling_sheets_(std::move(siblings)) {}

public:
    // `flat`: a flat OpenDocument file (.fods) — the same office:spreadsheet
    // body as an .ods's content.xml, as one uncompressed XML document.
    static std::string open_first(const std::string& path,
                                   std::unique_ptr<OdsSource>* out,
                                   bool flat = false) {
        OdsParserState state;   // target -1: keep the first non-empty sheet
        if (auto err = ods_parse(path, flat, &state); !err.empty()) return err;
        if (state.found < 0)
            return "'" + path + "': ODS file has no data sheets";
        const std::string sheet = state.sheets[(size_t)state.found].name;
        std::vector<Sibling> siblings;
        for (size_t i = (size_t)state.found + 1; i < state.sheets.size(); ++i)
            if (state.sheets[i].nonempty)
                siblings.push_back({state.sheets[i].name, (int)i, state.sheets[i].begin, state.sheets[i].end});

        auto tbl_or = state.kept.table();
        if (!tbl_or.ok())
            return tbl_or.status().ToString();
        std::string footer = "Format: ODS  |  Sheet: " + sheet;
        if (!siblings.empty())
            footer += "  |  +" + std::to_string(siblings.size()) +
                      " more sheet(s)";
        out->reset(new OdsSource(*tbl_or, path, std::move(footer), flat, sheet,
                                 std::move(siblings)));
        return "";
    }

    std::string tab_label() const override { return sheet_; }

    std::vector<std::unique_ptr<TabularSource>>
    open_sibling_sheets() const override {
        std::vector<std::unique_ptr<TabularSource>> out;
        for (const auto& s : sibling_sheets_) {
            out.push_back(std::make_unique<DeferredSheetSource>(
                path(), s.name, "ODS",
                [path = path(), flat = flat_, s]() -> arrow::Result<std::shared_ptr<arrow::Table>> {
                    // Its own bytes when the open pass recorded them, else a
                    // parse of the document up to the sheet's end.
                    const bool span = s.begin >= 0 && s.end > s.begin;
                    OdsParserState state;
                    state.target = span ? 0 : s.index;
                    state.stop_after_target = true;
                    if (auto err = span ? ods_parse(path, flat, &state, s.begin, s.end)
                                        : ods_parse(path, flat, &state);
                        !err.empty())
                        return arrow::Status::IOError(err);
                    if (state.found != state.target || state.kept.empty())
                        return arrow::Status::Invalid("ODS: missing sheet '", s.name, "'");
                    return state.kept.table();
                }));
        }
        return out;
    }
};

std::string open_ods_source(const std::string& path, std::unique_ptr<TabularSource>* out, bool flat) {
    std::unique_ptr<OdsSource> s;
    std::string e = OdsSource::open_first(path, &s, flat);
    if (e.empty()) *out = std::move(s);
    return e;
}
