// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// The JSON tree viewer (see json_tree.hpp).

#include "tui/json_tree.hpp"

#if !defined(VV_CORE_LIB) && !defined(VV_NO_TUI)

// Decode a JSON string body (escapes as written) to UTF-8.
static std::string json_unescape(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    auto put_cp = [&](uint32_t cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
        }
    };
    auto hex4 = [&](size_t i, uint32_t* v) {
        if (i + 4 > raw.size()) return false;
        uint32_t x = 0;
        for (size_t k = i; k < i + 4; ++k) {
            const char c = raw[k];
            x <<= 4;
            if (c >= '0' && c <= '9') x |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') x |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') x |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        *v = x;
        return true;
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c != '\\' || i + 1 >= raw.size()) { out += c; continue; }
        const char e = raw[++i];
        switch (e) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                uint32_t cp;
                if (!hex4(i + 1, &cp)) { out += "\\u"; break; }
                i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 2 < raw.size() && raw[i + 1] == '\\' &&
                    raw[i + 2] == 'u') {
                    uint32_t lo;
                    if (hex4(i + 3, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i += 6;
                    }
                }
                put_cp(cp);
                break;
            }
            default: out += e;   // \" \\ \/
        }
    }
    return out;
}

// Search: case-insensitive; a literal unless the query uses regex syntax.
using vvjson::JsonSearch;

class JsonTUI final : public JsonTree {
public:
    JsonTUI(vvjson::JsonDoc& doc, std::string label) : doc_(doc), label_(std::move(label)) {
        const uint64_t sz = doc_.size();
        depth_ = doc_.root().virt ? 1 : sz <= (256u << 10) ? 99 : sz <= (16u << 20) ? 2 : 1;
        cur_.push_back({doc_.root(), -1});
        top_ = cur_;
    }
    void flash(const std::string& m) override { flash_ = m; }

    const TableTarget& table_target() const override { return table_target_; }

    Exit run_in(TuiSession& session) override {
        // ASCII glyphs with the ASCII frame style, or when the active locale
        // is not UTF-8 — a LANG naming a locale the system lacks leaves "C",
        // where ncurses cannot draw them. Decided here, not at construction:
        // TuiSession::open sets the locale, and the tree may be built first.
        const char* cs = nl_langinfo(CODESET);
        ascii_ = (g_box && std::strcmp(g_box->vline, "|") == 0) ||
                 !cs || std::strcmp(cs, "UTF-8") != 0;
        init_pairs();
        clearok(stdscr, TRUE);
        for (;;) {
            draw();
            timeout(doc_.validation() == 0 ? 200 : -1);
            int ch = session.read_key();
            timeout(-1);
            if (ch == ERR) continue;
            if (help_) { help_ = false; continue; }
            if (theme_open_) { theme_key(ch); continue; }
            if (pane_) { pane_key(ch); continue; }
            if (input_) { input_key(ch); if (quit_) return Exit::Quit; continue; }
            const std::string keep_flash = flash_;
            flash_.clear();
            const int page = std::max(1, rows_ - 3);
            switch (ch) {
                case 'q': case 'Q': return Exit::Quit;
                case 27:
                    if (!query_.empty()) { query_.clear(); break; }
                    return Exit::Quit;
                case 't': pick_table_target(); return Exit::OpenTable;
                case KEY_DOWN: case 'j': step(+1); break;
                case KEY_UP:   case 'k': step(-1); break;
                case KEY_NPAGE: case 6 /* ^F */: step(+page); break;
                case KEY_PPAGE: case 'b': case 2 /* ^B */: step(-page); break;
                case 4  /* ^D */: step(+page / 2); break;
                case 21 /* ^U */: step(-page / 2); break;
                case 'g': case KEY_HOME: cur_.assign(1, {doc_.root(), -1}); top_ = cur_; break;
                case 'G': case KEY_END: go_last(); break;
                case KEY_LEFT: case 'h': left(); break;
                case KEY_RIGHT: case 'l': right(); break;
                case ' ': toggle(); break;
                case '\n': case '\r': case KEY_ENTER:
                    if (cur_.back().node.container()) toggle(); else open_pane();
                    break;
                case 'J': sibling(+1); break;
                case 'K': sibling(-1); break;
                case 'e': set_ov(cur_.back().node, 1); break;
                case 'E': clear_ov_inside(cur_.back().node); set_ov(cur_.back().node, 3); break;
                case 'c': set_ov(cur_.back().node, 2); fix_cursor(); break;
                case 'C': clear_ov_inside(cur_.back().node); set_ov(cur_.back().node, 2); fix_cursor(); break;
                case '0': case '1': case '2': case '3': case '4':
                case '5': case '6': case '7': case '8': case '9':
                    depth_ = ch - '0';
                    ov_.clear();
                    fix_cursor();
                    flash_ = ch == '0' ? "folded to the root" : std::string("folded to depth ") + (char)ch;
                    break;
                case '/': case '?':
                    input_ = true; input_fwd_ = ch == '/'; input_cmd_ = false;
                    input_buf_.clear(); input_cur_ = 0;
                    break;
                case ':':
                    input_ = true; input_cmd_ = true; input_buf_.clear(); input_cur_ = 0;
                    break;
                case '!': goto_error(); break;
                case 'm':
                    lines_ = !lines_;
                    if (!lines_) cur_.back().close = false, top_.back().close = false;
                    flash_ = lines_ ? "line mode: JSON text, % jumps between brackets"
                                    : "data mode";
                    break;
                case '%': match_bracket(); break;
                case 'T':
                    theme_open_ = true;
                    theme_cur_ = 0;
                    for (int i = 0; i < kNumThemes; ++i) if (kAllThemes[i] == g_theme) theme_cur_ = i;
                    break;
                case 'n': if (!query_.empty()) search(fwd_); break;
                case 'N': if (!query_.empty()) search(!fwd_); break;
                case 'y': copy_value(); break;
                case 'p': { const std::string p = path_str(cur_); osc52_copy(p); flash_ = "copied path: " + p; break; }
                case 'Y': copy_key(); break;
                case 'H': case KEY_F(1): help_ = true; break;
                case KEY_MOUSE: mouse(); break;
                case KEY_RESIZE: break;
                default: flash_ = keep_flash; break;
            }
        }
    }

private:
    using JNode = vvjson::JNode;
    using JKind = vvjson::JKind;
    // The last frame of a path may be a container's closing row (line mode).
    struct Frame { JNode node; int64_t idx; bool close = false; };
    using Path = std::vector<Frame>;
    struct Seg { std::string text; int pair; attr_t attr; };

    vvjson::JsonDoc&          doc_;
    std::string               label_;
    int                       depth_ = 1;          // containers above this depth start open
    std::map<uint64_t, uint8_t> ov_;               // 1 open, 2 closed, 3 open with descendants
    Path                      cur_, top_;
    int                       rows_ = 0, cols_ = 0;
    std::string               flash_;
    bool                      help_ = false;
    bool                      quit_ = false;       // ":q"
    bool                      lines_ = false;      // line mode (m): JSON text with closing rows
    TableTarget               table_target_;
    bool                      theme_open_ = false; // the T picker
    int                       theme_cur_ = 0;
    // search
    std::string               query_;
    JsonSearch                pat_;
    bool                      fwd_ = true;
    bool                      input_ = false, input_fwd_ = true, input_cmd_ = false;
    std::string               input_buf_;
    size_t                    input_cur_ = 0;
    // value pane
    bool                      pane_ = false;
    std::vector<std::string>  pane_lines_;
    std::string               pane_value_;
    int                       pane_top_ = 0;
    int                       pair_str_ = 0;
    bool                      ascii_ = false;
    const char* g(const char* utf8, const char* plain) const { return ascii_ ? plain : utf8; }

    static uint64_t ovkey(const JNode& n) { return n.virt ? UINT64_MAX : n.off; }
    int data_rows() const { return std::max(1, rows_ - 2); }

    void init_pairs() {
        tui_init_base_pairs();
        pair_str_ = 0;
        if (has_colors() && COLOR_PAIRS > 16) {
            const std::string name = g_theme ? g_theme->name : "";
            int fg = COLOR_GREEN;
            if (COLORS >= 256)
                fg = name.find("solarized") != std::string::npos ? 64
                   : name.find("light") != std::string::npos ? 28 : 114;
            init_pair((short)tui_reserved_pair(), (short)fg, -1);
            pair_str_ = tui_reserved_pair();
        }
    }

    // ── Folding ────────────────────────────────────────────────────────────
    bool is_open(const Path& p, size_t lvl) const {
        const JNode& n = p[lvl].node;
        if (!n.container() || n.count == 0) return false;
        auto it = ov_.find(ovkey(n));
        if (it != ov_.end()) return it->second != 2;
        for (size_t a = lvl; a-- > 0;) {
            auto jt = ov_.find(ovkey(p[a].node));
            if (jt != ov_.end()) { if (jt->second == 3) return true; break; }
        }
        return (int)lvl < depth_;
    }
    void set_ov(const JNode& n, uint8_t v) { if (n.container()) ov_[ovkey(n)] = v; }
    void clear_ov_inside(const JNode& n) {
        if (n.virt) { ov_.clear(); return; }
        auto it = ov_.upper_bound(n.off);
        while (it != ov_.end() && it->first < n.end && it->first != UINT64_MAX) it = ov_.erase(it);
    }
    // After a fold: keep the cursor (and the top) on a visible node.
    void fix_cursor() {
        auto trim = [&](Path& p) {
            for (size_t lvl = 1; lvl < p.size(); ++lvl)
                if (!is_open(p, lvl - 1)) { p.resize(lvl); p.back().close = false; break; }
            if (p.back().close && !is_open(p, p.size() - 1)) p.back().close = false;
        };
        trim(cur_);
        trim(top_);
    }

    // ── Walking the visible rows ───────────────────────────────────────────
    // A container with a closing row in line mode (not the virtual root of
    // a JSON sequence / JSON Lines, which has no brackets in the file).
    bool has_close_row(const Path& p) const {
        return lines_ && !p.back().node.virt && is_open(p, p.size() - 1);
    }
    bool next(Path& p) {
        if (!p.back().close && is_open(p, p.size() - 1)) {
            JNode c;
            if (doc_.child(p.back().node, 0, &c)) { p.push_back({c, 0}); return true; }
            if (has_close_row(p)) { p.back().close = true; return true; }
        }
        Path q = p;
        q.back().close = false;
        while (q.size() > 1) {
            JNode sib;
            const Frame& par = q[q.size() - 2];
            if (doc_.child(par.node, q.back().idx + 1, &sib)) {
                q.back() = {sib, q.back().idx + 1};
                p = q;
                return true;
            }
            q.pop_back();
            if (has_close_row(q)) { q.back().close = true; p = q; return true; }
        }
        return false;
    }
    // The last row of an open container: its closing row in line mode, its
    // deepest last descendant otherwise.
    void descend_last(Path& p) {
        while (is_open(p, p.size() - 1)) {
            if (has_close_row(p)) { p.back().close = true; return; }
            const JNode n = p.back().node;
            int64_t last = n.count - 1;
            JNode c;
            while (last >= 0 && !doc_.child(n, last, &c)) --last;   // a broken tail
            if (last < 0) break;
            p.push_back({c, last});
        }
    }
    bool prev(Path& p) {
        if (p.back().close) {                    // closing row → the container's last child
            p.back().close = false;
            const JNode n = p.back().node;
            int64_t last = n.count - 1;
            JNode c;
            while (last >= 0 && !doc_.child(n, last, &c)) --last;
            if (last < 0) return true;           // nothing inside: the opening row
            p.push_back({c, last});
            descend_last(p);
            return true;
        }
        if (p.size() == 1) return false;
        Frame& f = p.back();
        if (f.idx == 0) { p.pop_back(); return true; }
        JNode sib;
        if (!doc_.child(p[p.size() - 2].node, f.idx - 1, &sib)) { p.pop_back(); return true; }
        f = {sib, f.idx - 1};
        descend_last(p);
        return true;
    }
    static uint64_t row_pos(const Path& p) {
        const Frame& f = p.back();
        if (f.node.virt) return f.close ? UINT64_MAX : 0;
        return f.close ? f.node.end : f.node.start();
    }
    static bool same(const Path& a, const Path& b) {
        return a.size() == b.size() && a.back().node.start() == b.back().node.start() &&
               a.back().node.virt == b.back().node.virt && a.back().close == b.back().close;
    }
    static bool before(const Path& a, const Path& b) {
        const uint64_t x = row_pos(a), y = row_pos(b);
        return x < y || (x == y && a.size() < b.size());
    }
    void step(int n) {
        for (int i = 0; i < std::abs(n); ++i)
            if (!(n > 0 ? next(cur_) : prev(cur_))) break;
    }
    void ensure_visible() {
        if (before(cur_, top_)) { top_ = cur_; return; }
        Path p = top_;
        for (int i = 0; i < data_rows(); ++i) {
            if (same(p, cur_)) return;
            if (!next(p)) break;
        }
        top_ = cur_;
        for (int i = 0; i < data_rows() - 1; ++i) if (!prev(top_)) break;
    }
    void go_last() {
        cur_.assign(1, {doc_.root(), -1});
        descend_last(cur_);
    }
    void left() {
        if (is_open(cur_, cur_.size() - 1)) {    // also from its closing row
            cur_.back().close = false;
            set_ov(cur_.back().node, 2);
            return;
        }
        if (cur_.size() > 1) cur_.pop_back();
    }
    void right() {
        if (cur_.back().close) return;
        const JNode& n = cur_.back().node;
        if (!n.container() || n.count == 0) return;
        if (!is_open(cur_, cur_.size() - 1)) { set_ov(n, 1); return; }
        JNode c;
        if (doc_.child(n, 0, &c)) cur_.push_back({c, 0});
    }
    void toggle() {
        const JNode& n = cur_.back().node;
        if (!n.container() || n.count == 0) return;
        const bool open = is_open(cur_, cur_.size() - 1);
        cur_.back().close = false;
        set_ov(n, open ? 2 : 1);
    }
    void sibling(int d) {
        if (cur_.size() < 2) return;
        JNode s;
        if (doc_.child(cur_[cur_.size() - 2].node, cur_.back().idx + d, &s))
            cur_.back() = {s, cur_.back().idx + d};
    }
    // The nearest array of objects at or above the cursor; the whole
    // document when that is the root (or there is none).
    void pick_table_target() {
        table_target_ = TableTarget{};
        for (size_t l = cur_.size(); l-- > 1;) {         // level 0 is the root
            const JNode& n = cur_[l].node;
            if (n.kind != JKind::Array || n.count == 0) continue;
            JNode first;
            if (!doc_.child(n, 0, &first) || first.kind != JKind::Object) continue;
            Path upto(cur_.begin(), cur_.begin() + (std::ptrdiff_t)l + 1);
            upto.back().close = false;
            table_target_ = {false, n, path_str(upto)};
            return;
        }
    }
    // "%": between a container's opening and closing rows (line mode).
    void match_bracket() {
        if (!lines_) { flash_ = "% jumps between brackets in line mode (m)"; return; }
        if (cur_.back().close) { cur_.back().close = false; return; }
        if (has_close_row(cur_)) { cur_.back().close = true; return; }
        flash_ = cur_.back().node.container() ? "folded: no closing row" : "not on a bracket";
    }

    // ── Text of a row ──────────────────────────────────────────────────────
    static bool ident(std::string_view k) {
        if (k.empty() || !(std::isalpha((unsigned char)k[0]) || k[0] == '_')) return false;
        for (char c : k) if (!(std::isalnum((unsigned char)c) || c == '_')) return false;
        return true;
    }
    std::string path_str(const Path& p) const {
        std::string s;
        for (size_t l = 1; l < p.size(); ++l) {
            const JNode& par = p[l - 1].node;
            if (par.kind == JKind::Object && !par.virt) {
                const std::string_view k = doc_.key(p[l].node);
                if (ident(k)) { s += '.'; s += k; }
                else { if (s.empty()) s += '.'; s += "[\""; s += k; s += "\"]"; }
            } else {
                if (s.empty()) s += '.';
                s += "[" + std::to_string(p[l].idx) + "]";
            }
        }
        return s.empty() ? "." : s;
    }
    static std::string clean(std::string_view v) {
        std::string s;
        s.reserve(v.size());
        for (char c : v) s += ((unsigned char)c < 0x20 || c == 0x7f) ? '?' : c;
        return s;
    }
    std::string count_label(const JNode& n) const {
        const char* what = n.virt ? (doc_.root_mode() == vvjson::JsonDoc::Root::Lines ? "line" : "value")
                         : n.kind == JKind::Object ? "key" : "item";
        return std::to_string(n.count) + " " + what + (n.count == 1 ? "" : "s");
    }
    int scalar_pair(JKind k) const {
        switch (k) {
            case JKind::String: return pair_str_;
            case JKind::Number: return NCP_NUMBER;
            case JKind::True:   return NCP_BOOL_T;
            case JKind::False:  return NCP_BOOL_F;
            case JKind::Null:   return NCP_NULL;
            default:            return NCP_BOOL_F;
        }
    }
    // A row as JSON text (line mode): quoted keys, the value or an opening
    // bracket, commas between members, closing rows.
    std::vector<Seg> line_segs(const Path& p, int width) const {
        std::vector<Seg> segs;
        const size_t lvl = p.size() - 1;
        const JNode& n = p.back().node;
        const bool virt_child = lvl > 0 && p[lvl - 1].node.virt;
        const int depth = (int)lvl - (lvl > 0 && p[0].node.virt ? 1 : 0);
        const int indent = std::min(std::max(0, depth) * 2, std::max(0, width / 2));
        const bool obj = n.kind == JKind::Object;
        // A comma when a sibling follows (none between top-level values).
        const bool comma = lvl > 0 && !virt_child && p.back().idx + 1 < p[lvl - 1].node.count;
        segs.push_back({std::string((size_t)indent, ' '), 0, A_NORMAL});
        if (p.back().close) {
            segs.push_back({obj ? "}" : "]", NCP_INDEX, A_NORMAL});
            if (comma) segs.push_back({",", NCP_INDEX, A_NORMAL});
            return segs;
        }
        if (n.container() && n.count > 0 && !is_open(p, lvl))
            segs.push_back({g("▸", "+"), NCP_INDEX, A_NORMAL});
        if (lvl > 0 && p[lvl - 1].node.kind == JKind::Object && !p[lvl - 1].node.virt) {
            segs.push_back({"\"" + clean(doc_.key(n)) + "\"", NCP_HEADER, A_BOLD});
            segs.push_back({": ", NCP_INDEX, A_NORMAL});
        }
        if (n.kind == JKind::Error) {
            segs.push_back({std::string(g("⚠ ", "! ")) + (doc_.has_struct_err() ? doc_.struct_err() : std::string("invalid JSON")) +
                                " at byte " + std::to_string(n.off), NCP_BOOL_F, A_BOLD});
            return segs;
        }
        if (n.container()) {
            const std::string open = obj ? "{" : "[", close = obj ? "}" : "]";
            if (n.virt) segs.push_back({count_label(n), NCP_INDEX, A_NORMAL});
            else if (n.count == 0) segs.push_back({open + close, NCP_INDEX, A_NORMAL});
            else if (is_open(p, lvl)) segs.push_back({open, NCP_INDEX, A_NORMAL});
            else {
                segs.push_back({open + g("…", "...") + close, NCP_INDEX, A_NORMAL});
                if (comma) segs.push_back({",", NCP_INDEX, A_NORMAL});
                segs.push_back({"  " + count_label(n), NCP_INDEX, A_DIM});
                return segs;
            }
            if (comma && (n.count == 0 || !is_open(p, lvl))) segs.push_back({",", NCP_INDEX, A_NORMAL});
            if (n.broken) segs.push_back({g("  ⚠ cut short", "  ! cut short"), NCP_BOOL_F, A_BOLD});
            return segs;
        }
        const std::string_view b = doc_.bytes(n);
        const size_t cap = (size_t)std::max(16, width) * 4;
        segs.push_back({clean(b.substr(0, std::min(b.size(), cap))), scalar_pair(n.kind), A_NORMAL});
        if (b.size() > cap)
            segs.push_back({std::string(g("… (", "... (")) + human_bytes((int64_t)b.size()) + ")", NCP_INDEX, A_DIM});
        if (comma) segs.push_back({",", NCP_INDEX, A_NORMAL});
        if (n.broken) segs.push_back({g("  ⚠ cut short", "  ! cut short"), NCP_BOOL_F, A_BOLD});
        return segs;
    }
    std::vector<Seg> row_segs(const Path& p, int width) const {
        if (lines_) return line_segs(p, width);
        std::vector<Seg> segs;
        const size_t lvl = p.size() - 1;
        const JNode& n = p.back().node;
        const int indent = std::min((int)lvl * 2, std::max(0, width / 2));
        segs.push_back({std::string((size_t)indent, ' '), 0, A_NORMAL});
        if (n.container() && n.count > 0)
            segs.push_back({is_open(p, lvl) ? g("▾ ", "- ") : g("▸ ", "+ "), NCP_INDEX, A_NORMAL});
        else
            segs.push_back({"  ", 0, A_NORMAL});
        if (lvl > 0) {
            const JNode& par = p[lvl - 1].node;
            if (par.kind == JKind::Object && !par.virt) {
                const std::string_view k = doc_.key(n);
                segs.push_back({ident(k) ? std::string(k) : "\"" + clean(k) + "\"", NCP_HEADER, A_BOLD});
                segs.push_back({": ", NCP_INDEX, A_NORMAL});
            } else {
                segs.push_back({std::to_string(p.back().idx) + ": ", NCP_INDEX, A_DIM});
            }
        }
        if (n.kind == JKind::Error) {
            segs.push_back({std::string(g("⚠ ", "! ")) + (doc_.has_struct_err() ? doc_.struct_err() : std::string("invalid JSON")) +
                                " at byte " + std::to_string(n.off), NCP_BOOL_F, A_BOLD});
            return segs;
        }
        if (n.container()) {
            const bool obj = n.kind == JKind::Object;
            const std::string open = n.virt ? "[" : obj ? "{" : "[";
            const std::string close = n.virt ? "]" : obj ? "}" : "]";
            if (n.count == 0) { segs.push_back({open + close, NCP_INDEX, A_NORMAL}); }
            else if (is_open(p, lvl)) {
                segs.push_back({open, NCP_INDEX, A_NORMAL});
                segs.push_back({"  " + count_label(n), NCP_INDEX, A_NORMAL});
            } else {
                segs.push_back({open + g("…", "...") + close, NCP_INDEX, A_NORMAL});
                segs.push_back({" " + count_label(n) + "  ", NCP_INDEX, A_NORMAL});
                if (!n.virt) segs.push_back({clean(doc_.compact(n, (size_t)std::max(8, width) * 2)), NCP_INDEX, A_DIM});
            }
            if (n.broken) segs.push_back({g("  ⚠ cut short", "  ! cut short"), NCP_BOOL_F, A_BOLD});
            return segs;
        }
        const std::string_view b = doc_.bytes(n);
        const size_t cap = (size_t)std::max(16, width) * 4;
        if (b.size() > cap) {
            segs.push_back({clean(b.substr(0, cap)), scalar_pair(n.kind), A_NORMAL});
            segs.push_back({std::string(g("… (", "... (")) + human_bytes((int64_t)b.size()) + ")", NCP_INDEX, A_DIM});
        } else {
            segs.push_back({clean(b), scalar_pair(n.kind), A_NORMAL});
        }
        if (n.broken) segs.push_back({g("  ⚠ cut short", "  ! cut short"), NCP_BOOL_F, A_BOLD});
        return segs;
    }
    bool row_matches(const Path& p) const {
        if (query_.empty() || p.back().close) return false;
        const JNode& n = p.back().node;
        if (p.size() > 1 && doc_.key(n).size() && pat_.match(doc_.key(n))) return true;
        if (n.container() || n.kind == JKind::Error) return false;
        std::string_view b = doc_.bytes(n);
        if (n.kind == JKind::String && b.size() >= 2) b = b.substr(1, b.size() - 2);
        return pat_.match(b.substr(0, std::min<size_t>(b.size(), 1 << 16)));
    }

    // Draw `segs` on row y from column 0, clipped to the width.
    void put_segs(int y, const std::vector<Seg>& segs, bool cursor, bool hit) {
        int x = 0;
        move_to(y, 0);
        for (const Seg& s : segs) {
            if (x >= cols_) break;
            const size_t k = utf8_prefix_for_width(s.text, cols_ - x);
            const std::string t = s.text.substr(0, k);
            attr_t a = s.attr;
            int pr = s.pair;
            if (hit && pr != NCP_SEP && pr != 0 && pr != NCP_INDEX) pr = NCP_SEARCH;
            if (pr) a |= COLOR_PAIR(pr);
            if (cursor) a |= A_REVERSE;
            attron(a);
            mvaddstr(y, x, t.c_str());
            attroff(a);
            x += display_width(t);
        }
        if (cursor && x < cols_) {
            attron(A_REVERSE);
            mvhline(y, x, ' ', cols_ - x);
            attroff(A_REVERSE);
        }
    }
    static void move_to(int y, int x) { ::move(y, x); clrtoeol(); }

    void draw() {
        getmaxyx(stdscr, rows_, cols_);
        erase();
        ensure_visible();
        // Title.
        const JNode& r = doc_.root();
        std::string title = " " + display_basename(label_) +
                            "  " + human_bytes((int64_t)doc_.size());
        if (r.virt) title += doc_.root_mode() == vvjson::JsonDoc::Root::Lines ? "  JSON Lines" : "  JSON sequence";
        attron(A_BOLD | COLOR_PAIR(NCP_HEADER));
        mvaddnstr(0, 0, title.c_str(), cols_);
        attroff(A_BOLD | COLOR_PAIR(NCP_HEADER));
        // Rows.
        Path p = top_;
        for (int y = 1; y <= data_rows(); ++y) {
            put_segs(y, row_segs(p, cols_), same(p, cur_), row_matches(p));
            if (!next(p)) break;
        }
        draw_status();
        if (pane_) draw_pane();
        if (theme_open_) draw_theme_picker();
        if (help_) draw_help();
        refresh();
    }

    std::string type_info(const JNode& n) const {
        switch (n.kind) {
            case JKind::Object: return std::string("object") + g(" · ", " - ") + count_label(n);
            case JKind::Array:  return std::string(n.virt ? "document" : "array") + g(" · ", " - ") + count_label(n);
            case JKind::String: return "string";
            case JKind::Number: return "number";
            case JKind::True: case JKind::False: return "boolean";
            case JKind::Null:   return "null";
            default:            return "error";
        }
    }
    void draw_status() {
        const int y = rows_ - 1;
        move_to(y, 0);
        if (input_) {
            const std::string prompt = input_cmd_ ? ":" : input_fwd_ ? "/" : "?";
            mvaddnstr(y, 0, (prompt + input_buf_).c_str(), cols_);
            curs_set(1);
            ::move(y, std::min(cols_ - 1, 1 + display_width(input_buf_.substr(0, input_cur_))));
            return;
        }
        curs_set(0);
        const JNode& n = cur_.back().node;
        std::string left = " " + path_str(cur_) + "  " + type_info(n);
        if (!n.container() && n.kind != JKind::Error) left += g(" · ", " - ") + human_bytes((int64_t)(n.end - n.off));
        std::string right;
        const uint64_t pos = n.virt ? 0 : cur_.back().close && n.end > 0 ? n.end - 1 : n.start();
        const int pct = doc_.size() ? (int)(100.0 * (double)pos / (double)doc_.size()) : 0;
        right = "@ " + digits_with_sep(std::to_string(pos)) + " (" + std::to_string(pct) + "%)  ";
        const int v = doc_.validation();
        bool zeroed = false;
        if (doc_.file_changed(&zeroed) || zeroed) {
            right += std::string(g("⚠ ", "! ")) + (zeroed ? "file shrank on disk: zeros past its end"
                                                          : "file changed on disk");
        } else if (v == 0) {
            const int vp = doc_.size() ? (int)(100.0 * (double)doc_.validated_bytes() / (double)doc_.size()) : 0;
            right += "validating " + std::to_string(vp) + "%";
        } else if (v == 1) right += g("✓ valid", "valid");
        else {
            const vvjson::JsonError e = doc_.validation_error();
            right += std::string(g("⚠ invalid at ", "invalid at ")) + std::to_string(e.line) + ":" +
                     std::to_string(e.col);
        }
        right += "  H:help ";
        if (!flash_.empty()) left += "   " + flash_;
        attron(A_REVERSE);
        mvhline(y, 0, ' ', cols_);
        mvaddnstr(y, 0, left.c_str(), cols_);
        const int rw = display_width(right);
        if (display_width(left) + rw + 1 < cols_) mvaddstr(y, cols_ - rw, right.c_str());
        attroff(A_REVERSE);
    }

    // ── Search ─────────────────────────────────────────────────────────────
    void input_key(int ch) {
        if (ch == 27) { input_ = false; return; }
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            input_ = false;
            if (input_buf_.empty()) return;
            if (input_cmd_) { command(input_buf_); return; }
            query_ = input_buf_;
            pat_.compile(query_);
            fwd_ = input_fwd_;
            search(fwd_, /*include_cursor=*/false);
            return;
        }
        line_edit_key(input_buf_, input_cur_, ch);
    }
    void search(bool forward, bool include_cursor = false) {
        const JNode& n = cur_.back().node;
        // Resume after the cursor's own token (inside a container: after its
        // opening bracket; on a closing row: after the bracket), so a search
        // never starts in the middle of a string.
        const uint64_t from = cur_.back().close ? std::min<uint64_t>(n.end, doc_.size())
                                                : vvjson::JsonDoc::search_from(n, include_cursor);
        const uint64_t cur_start = n.virt ? 0 : n.start();
        // Any key cancels a long scan; the status line shows its progress.
        nodelay(stdscr, TRUE);
        auto tick = [&](uint64_t pos) {
            if (::getch() != ERR) return false;
            const int pct = (int)(100.0 * (double)pos / (double)std::max<uint64_t>(1, doc_.size()));
            attron(A_REVERSE);
            mvhline(rows_ - 1, 0, ' ', cols_);
            mvaddstr(rows_ - 1, 0, (std::string(" searching") + g("… ", "... ") + std::to_string(pct) +
                                    "%  (any key cancels)").c_str());
            attroff(A_REVERSE);
            refresh();
            return true;
        };
        bool cancelled = false, wrapped = false;
        const uint64_t hit = doc_.search(pat_, forward, from, cur_start, tick, &wrapped, &cancelled);
        nodelay(stdscr, FALSE);
        if (cancelled) { flash_ = "search cancelled"; return; }
        if (hit == UINT64_MAX) { flash_ = "not found: " + query_; return; }
        jump_to(path_at(hit));
        flash_ = (wrapped ? "(wrapped) " : "") + std::string("/") + query_;
    }

    // ── Jumps: a byte offset, a jq path, a line, the first error ───────────
    Path path_at(uint64_t off) {
        Path p;
        for (const auto& pr : doc_.path_to(off)) p.push_back({pr.first, pr.second});
        return p;
    }
    // Put the cursor on `p`, opening its ancestors, and centre it.
    void jump_to(const Path& p) {
        Path q = p;
        for (size_t l = 0; l + 1 < q.size(); ++l)
            if (!is_open(q, l)) set_ov(q[l].node, 1);
        cur_ = q;
        top_ = cur_;
        for (int i = 0; i < data_rows() / 2; ++i) if (!prev(top_)) break;
    }
    // ":" — a line number, a jq-style path (.a.b[3], .["odd key"], .[0]),
    // or q to quit.
    void command(const std::string& in) {
        std::string t = in;
        while (!t.empty() && t.back() == ' ') t.pop_back();
        while (!t.empty() && t.front() == ' ') t.erase(0, 1);
        if (t == "q" || t == "quit") { quit_ = true; return; }
        if (!t.empty() && std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            goto_line(std::strtoll(t.c_str(), nullptr, 10));
            return;
        }
        if (t.empty() || (t[0] != '.' && t[0] != '[')) {
            flash_ = "not a line number or a path (.key, [0], .[\"key\"]): " + t;
            return;
        }
        Path p;
        std::string err;
        if (!resolve(t, &p, &err)) { flash_ = err; return; }
        jump_to(p);
        flash_ = path_str(cur_);
    }
    bool resolve(const std::string& t, Path* out, std::string* err) {
        Path p;
        p.push_back({doc_.root(), -1});
        size_t i = 0;
        if (t[0] == '.') ++i;                     // the leading "." of ".", ".a", ".[0]"
        while (i < t.size()) {
            if (t[i] == '.') ++i;
            const JNode cur = p.back().node;
            std::string key;
            int64_t index = -1;
            bool is_key = false;
            if (i < t.size() && t[i] == '[') {
                const size_t close_at = t.find(']', i);
                if (i + 1 < t.size() && t[i + 1] == '"') {
                    size_t k = i + 2;
                    for (; k < t.size() && t[k] != '"'; ++k) {
                        if (t[k] == '\\' && k + 1 < t.size()) ++k;
                        key += t[k];
                    }
                    if (k + 1 >= t.size() || t[k + 1] != ']') { *err = "unclosed [\"…\"] in " + t; return false; }
                    is_key = true;
                    i = k + 2;
                } else {
                    if (close_at == std::string::npos) { *err = "unclosed [ in " + t; return false; }
                    const std::string num = t.substr(i + 1, close_at - i - 1);
                    if (num.empty() || !std::all_of(num.begin(), num.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                        *err = "not an index: [" + num + "]";
                        return false;
                    }
                    index = std::strtoll(num.c_str(), nullptr, 10);
                    i = close_at + 1;
                }
            } else {
                size_t k = i;
                while (k < t.size() && t[k] != '.' && t[k] != '[') ++k;
                key = t.substr(i, k - i);
                if (key.empty()) { *err = "empty key in " + t; return false; }
                is_key = true;
                i = k;
            }
            const std::string so_far = path_str(p);
            if (is_key) {
                if (cur.kind != JKind::Object || cur.virt) { *err = so_far + " is not an object"; return false; }
                int64_t found = -1;
                JNode c;
                for (int64_t j = 0; j < cur.count; ++j) {
                    if (!doc_.child(cur, j, &c)) break;
                    if (json_unescape(doc_.key(c)) == key) { found = j; break; }
                }
                if (found < 0) { *err = "no key \"" + key + "\" in " + so_far; return false; }
                p.push_back({c, found});
            } else {
                if (cur.kind != JKind::Array) { *err = so_far + " is not an array"; return false; }
                JNode c;
                if (index >= cur.count || !doc_.child(cur, index, &c)) {
                    *err = so_far + " has " + count_label(cur) + "; no [" + std::to_string(index) + "]";
                    return false;
                }
                p.push_back({c, index});
            }
        }
        *out = p;
        return true;
    }
    void goto_line(int64_t line) {
        if (line < 1) line = 1;
        const char* d = doc_.data();
        const uint64_t n = doc_.size();
        uint64_t off = 0;
        for (int64_t l = 1; l < line && off < n; ++l) {
            const void* nl = std::memchr(d + off, '\n', (size_t)(n - off));
            if (!nl) { flash_ = "the document has " + std::to_string(l) + " line" + (l == 1 ? "" : "s"); return; }
            off = (uint64_t)(static_cast<const char*>(nl) - d) + 1;
        }
        while (off < n && (d[off] == ' ' || d[off] == '\t' || d[off] == '\r' || d[off] == '\n' ||
                           d[off] == ',' || d[off] == ']' || d[off] == '}'))
            ++off;
        jump_to(path_at(std::min<uint64_t>(off, n ? n - 1 : 0)));
        flash_ = "line " + std::to_string(line);
    }
    // "!" — the first error the structure scan or the validator found.
    void goto_error() {
        uint64_t off = UINT64_MAX;
        std::string msg;
        if (doc_.has_struct_err()) { off = doc_.struct_err_off(); msg = doc_.struct_err(); }
        if (doc_.validation() == 2) {
            const vvjson::JsonError e = doc_.validation_error();
            if (e.offset >= 0 && (uint64_t)e.offset < off) { off = (uint64_t)e.offset; msg = e.msg; }
        }
        if (off == UINT64_MAX) {
            flash_ = doc_.validation() == 1 ? "no errors: the document is valid"
                                            : "no error found yet (still validating)";
            return;
        }
        // The validator reports the byte after a bad token, often between
        // values: also try the last token before it and keep the deeper path.
        const uint64_t at = std::min<uint64_t>(off, doc_.size() ? doc_.size() - 1 : 0);
        uint64_t back = at;
        const char* d = doc_.data();
        while (back > 0 && std::strchr(" \t\r\n,:]}", d[back])) --back;
        Path p1 = path_at(at), p2 = path_at(back);
        jump_to(p2.size() > p1.size() ? p2 : p1);
        flash_ = msg + " at byte " + std::to_string(off);
    }

    // ── Copy, value pane, help, mouse ──────────────────────────────────────
    void copy_value() {
        const JNode& n = cur_.back().node;
        if (n.kind == JKind::Error) return;
        std::string v;
        std::string_view b = doc_.bytes(n);
        if (n.virt) b = std::string_view();
        const size_t cap = 1u << 20;
        const bool cut = b.size() > cap;
        if (cut) b = b.substr(0, cap);
        if (n.kind == JKind::String && b.size() >= 2) v = json_unescape(b.substr(1, b.size() - 2));
        else v = std::string(b);
        osc52_copy(v);
        flash_ = cut ? "copied the first 1 MiB of the value" : "copied " + human_bytes((int64_t)v.size());
    }
    void copy_key() {
        if (cur_.size() < 2) return;
        const JNode& par = cur_[cur_.size() - 2].node;
        std::string k = par.kind == JKind::Object && !par.virt
                            ? json_unescape(doc_.key(cur_.back().node))
                            : std::to_string(cur_.back().idx);
        osc52_copy(k);
        flash_ = "copied key: " + k;
    }
    void open_pane() {
        const JNode& n = cur_.back().node;
        if (n.container() || n.kind == JKind::Error) return;
        std::string_view b = doc_.bytes(n);
        pane_value_ = n.kind == JKind::String && b.size() >= 2 ? json_unescape(b.substr(1, b.size() - 2))
                                                              : std::string(b);
        pane_lines_.clear();
        const int w = std::max(10, cols_ - 6);
        std::string line;
        auto flush_line = [&]() { pane_lines_.push_back(clean(line)); line.clear(); };
        for (size_t i = 0; i < pane_value_.size();) {
            int len = 1;
            utf8_decode(pane_value_, i, &len);
            const std::string cp = pane_value_.substr(i, (size_t)len);
            i += (size_t)len;
            if (cp == "\n") { flush_line(); continue; }
            if (display_width(line + cp) > w) flush_line();
            line += cp;
        }
        flush_line();
        pane_top_ = 0;
        pane_ = true;
    }
    void pane_key(int ch) {
        const int h = std::max(1, rows_ - 6);
        const int maxtop = std::max(0, (int)pane_lines_.size() - h);
        switch (ch) {
            case 'q': case 27: case '\n': case '\r': case KEY_ENTER: pane_ = false; break;
            case 'j': case KEY_DOWN: pane_top_ = std::min(maxtop, pane_top_ + 1); break;
            case 'k': case KEY_UP: pane_top_ = std::max(0, pane_top_ - 1); break;
            case ' ': case KEY_NPAGE: pane_top_ = std::min(maxtop, pane_top_ + h); break;
            case 'b': case KEY_PPAGE: pane_top_ = std::max(0, pane_top_ - h); break;
            case 'g': pane_top_ = 0; break;
            case 'G': pane_top_ = maxtop; break;
            case 'y': osc52_copy(pane_value_); flash_ = "copied the value"; pane_ = false; break;
            default: break;
        }
    }
    // A frame, blank inside: Unicode, or ASCII when the tree's glyphs are
    // (--box ascii, or outside a UTF-8 locale).
    void draw_box(int y0, int x0, int h, int w, const std::string& title) {
        if (h < 2 || w < 2) return;
        const BoxGlyphs& bx = ascii_ ? kBoxAscii : kBoxUnicode;
        const std::string hl = repeat_utf8(bx.hline, w - 2);
        attron(COLOR_PAIR(NCP_INDEX));
        mvaddstr(y0, x0, (std::string(bx.tl) + hl + bx.tr).c_str());
        for (int y = y0 + 1; y < y0 + h - 1; ++y) {
            mvaddstr(y, x0, bx.vline);
            mvhline(y, x0 + 1, ' ', w - 2);
            mvaddstr(y, x0 + w - 1, bx.vline);
        }
        mvaddstr(y0 + h - 1, x0, (std::string(bx.bl) + hl + bx.br).c_str());
        attroff(COLOR_PAIR(NCP_INDEX));
        attron(A_BOLD);
        mvaddnstr(y0, x0 + 2, title.c_str(), std::max(0, w - 4));
        attroff(A_BOLD);
    }
    void draw_pane() {
        const int h = std::max(3, rows_ - 4), w = std::max(10, cols_ - 2);
        draw_box(1, 1, h, w, " " + path_str(cur_) + " ");
        for (int i = 0; i < h - 2 && pane_top_ + i < (int)pane_lines_.size(); ++i) {
            const std::string& l = pane_lines_[(size_t)(pane_top_ + i)];
            mvaddstr(2 + i, 3, l.substr(0, utf8_prefix_for_width(l, w - 4)).c_str());
        }
    }
    // ── Theme picker (T): the table viewer's themes, saved to the config ───
    void theme_key(int ch) {
        switch (ch) {
            case 'q': case 'T': case 27: theme_open_ = false; break;
            case 'j': case KEY_DOWN: theme_cur_ = std::min(kNumThemes - 1, theme_cur_ + 1); break;
            case 'k': case KEY_UP: theme_cur_ = std::max(0, theme_cur_ - 1); break;
            case 'g': case KEY_HOME: theme_cur_ = 0; break;
            case 'G': case KEY_END: theme_cur_ = kNumThemes - 1; break;
            case ' ': case '\n': case '\r': case KEY_ENTER: {
                g_theme = themed(kAllThemes[theme_cur_]);
                init_pairs();
                const bool saved = save_user_setting("theme", g_theme->name);
                flash_ = std::string("theme: ") + g_theme->name + (saved ? "" : "  (couldn't save)");
                theme_open_ = false;
                clearok(stdscr, TRUE);
                break;
            }
            default: break;
        }
    }
    void draw_theme_picker() {
        int wn = 0;
        for (int i = 0; i < kNumThemes; ++i) wn = std::max(wn, display_width(kAllThemes[i]->name));
        const std::string hint = "j/k move  Enter select+save  Esc close";
        const int w = std::min(cols_, std::max(wn + 8, display_width(hint) + 4));
        const int h = std::min(rows_, kNumThemes + 4);
        const int y0 = std::max(0, (rows_ - h) / 2), x0 = std::max(0, (cols_ - w) / 2);
        draw_box(y0, x0, h, w, " theme ");
        for (int i = 0; i < kNumThemes && i < h - 3; ++i) {
            const std::string line = std::string(kAllThemes[i] == g_theme ? "[*] " : "[ ] ") + kAllThemes[i]->name;
            const attr_t a = i == theme_cur_ ? (attr_t)(A_BOLD | A_REVERSE) : A_NORMAL;
            attron(a);
            mvaddnstr(y0 + 1 + i, x0 + 2, line.c_str(), w - 4);
            attroff(a);
        }
        attron(A_DIM);
        mvaddnstr(y0 + h - 2, x0 + 2, hint.c_str(), w - 4);
        attroff(A_DIM);
    }

    void draw_help() {
        struct Row { const char* k; const char* d; };
        static const Row rows[] = {
            {"j k  Down Up", "move"},
            {"h  Left", "collapse; on a leaf or closed node, go to the parent"},
            {"l  Right", "expand; if open, go to the first child"},
            {"Space  Enter", "toggle; Enter on a value opens it in full"},
            {"J  K", "next / previous sibling"},
            {"e  E", "expand the node / the node and everything inside"},
            {"c  C", "collapse the node / and everything inside"},
            {"1-9  0", "fold the document to depth N / to the root"},
            {"PgUp PgDn  ^U ^D", "page / half page"},
            {"g  G", "first / last row"},
            {"/  ?  n  N", "search keys and values (regex, icase); next / previous"},
            {":", "go to a line (:120) or a path (:.a.b[3]); :q quits"},
            {"!", "go to the first error"},
            {"y  p  Y", "copy the value / its jq path / its key (OSC 52)"},
            {"t", "table of the records: the array of objects at or above the cursor, else the document"},
            {"T", "choose a colour theme (saved)"},
            {"m  %", "line mode (JSON text, closing brackets); jump to the matching bracket"},
            {"q  Esc", "quit (Esc clears a search first)"},
            {"H  F1", "this help"},
        };
        const int n = (int)(sizeof(rows) / sizeof(rows[0]));
        int wk = 0, wd = 0;
        for (const Row& r : rows) { wk = std::max(wk, display_width(r.k)); wd = std::max(wd, display_width(r.d)); }
        const int w = std::min(cols_, wk + wd + 6), h = std::min(rows_, n + 2);
        const int y0 = std::max(0, (rows_ - h) / 2), x0 = std::max(0, (cols_ - w) / 2);
        draw_box(y0, x0, h, w, " vv JSON - keys ");
        for (int i = 0; i < n && i < h - 2; ++i) {
            attron(A_BOLD);
            mvaddnstr(y0 + 1 + i, x0 + 2, rows[i].k, w - 4);
            attroff(A_BOLD);
            mvaddnstr(y0 + 1 + i, x0 + 2 + wk + 2, rows[i].d, std::max(0, w - wk - 6));
        }
    }
    void mouse() {
        MEVENT ev;
        if (getmouse(&ev) == ERR) return;
        if (ev.bstate & BUTTON4_PRESSED) { step(-3); return; }
        if (ev.bstate & BUTTON5_PRESSED) { step(+3); return; }
        if (ev.bstate & (BUTTON1_CLICKED | BUTTON1_DOUBLE_CLICKED)) {
            if (ev.y < 1 || ev.y > data_rows()) return;
            Path p = top_;
            for (int y = 1; y < ev.y; ++y) if (!next(p)) return;
            cur_ = p;
            if (ev.bstate & BUTTON1_DOUBLE_CLICKED) toggle();
        }
    }
};

std::unique_ptr<JsonTree> make_json_tree(vvjson::JsonDoc& doc, const std::string& label) {
    return std::make_unique<JsonTUI>(doc, label);
}

#endif  // !VV_CORE_LIB && !VV_NO_TUI
