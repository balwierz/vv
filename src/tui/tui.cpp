// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// The table viewer, and the entry points of both ncurses viewers (CLI only).

#include "tui/json_tree.hpp"
#include "tui/terminal.hpp"

// ── Interactive TUI viewer (ncurses) ─────────────────────────────────────────
// Everything from here through the end of TableTUI is the ncurses CLI
// frontend; excluded from libvvcore (the headless reader core) and from a CLI
// built with VV_NO_TUI (Windows).
#if !defined(VV_CORE_LIB) && !defined(VV_NO_TUI)

// One run of a text line that shares a single attribute + colour.
struct AnsiRun {
    std::string text;
    attr_t      attr = A_NORMAL;
    int         fg   = -1;   // 256-colour index, -1 = terminal default
    int         bg   = -1;
    int         col0 = 0;    // display column where this run starts
    int         width = 0;   // display columns it occupies
};

// Split a line of a text file into paintable runs, interpreting SGR colour
// and dropping everything else.
//
// The pipe path is verbatim — `vv f.log > copy` round-trips byte for byte —
// but the screen path must not be. A .log can carry an OSC title sequence, a
// cursor-move, or a raw BEL, and ncurses would hand all of those straight to
// the terminal (same reasoning as md_no_osc_title_injection). Stripping only
// the ESC byte is not enough either: the tail of the sequence would show up
// as literal "]0;PWNED" / "[31m" garbage the user cannot tell from content.
// So a non-SGR escape is dropped WHOLE, and SGR becomes a real attribute —
// which is `less -R` behaviour, minus the parts that can drive the terminal.
//
// Tabs expand to the next 8-column stop, like less.
static std::vector<AnsiRun> ansi_runs(const std::string& in) {
    std::vector<AnsiRun> out;
    AnsiRun cur;
    int col = 0;
    auto flush = [&]() {
        if (!cur.text.empty()) { out.push_back(cur); cur.text.clear(); }
        cur.col0 = col; cur.width = 0;
    };
    auto set_style = [&](attr_t a, int fg, int bg) {
        if (a == cur.attr && fg == cur.fg && bg == cur.bg) return;
        flush();
        cur.attr = a; cur.fg = fg; cur.bg = bg;
    };
    attr_t attr = A_NORMAL;
    int fg = -1, bg = -1;

    for (size_t i = 0; i < in.size(); ) {
        unsigned char c = (unsigned char)in[i];
        if (c == 0x1b) {
            // CSI: ESC [ params final. Only 'm' (SGR) is honoured; every
            // other final byte (cursor moves, erases, scroll regions) is
            // dropped along with its parameters.
            if (i + 1 < in.size() && in[i+1] == '[') {
                size_t j = i + 2;
                while (j < in.size() &&
                       ((unsigned char)in[j] < 0x40 || (unsigned char)in[j] > 0x7e))
                    ++j;
                if (j < in.size() && in[j] == 'm') {
                    // Parse the SGR parameter list.
                    std::vector<int> ps;
                    int v = 0; bool any = false;
                    for (size_t k = i + 2; k < j; ++k) {
                        if (in[k] >= '0' && in[k] <= '9') { v = v*10 + (in[k]-'0'); any = true; }
                        else { ps.push_back(any ? v : 0); v = 0; any = false; }
                    }
                    ps.push_back(any ? v : 0);
                    for (size_t k = 0; k < ps.size(); ++k) {
                        int q = ps[k];
                        if (q == 0)                  { attr = A_NORMAL; fg = bg = -1; }
                        else if (q == 1)             attr |= A_BOLD;
                        else if (q == 2)             attr |= A_DIM;
                        else if (q == 4)             attr |= A_UNDERLINE;
                        else if (q == 7)             attr |= A_REVERSE;
                        else if (q == 22)            attr &= ~(attr_t)(A_BOLD | A_DIM);
                        else if (q == 24)            attr &= ~(attr_t)A_UNDERLINE;
                        else if (q == 27)            attr &= ~(attr_t)A_REVERSE;
                        else if (q >= 30 && q <= 37) fg = q - 30;
                        else if (q == 39)            fg = -1;
                        else if (q >= 40 && q <= 47) bg = q - 40;
                        else if (q == 49)            bg = -1;
                        else if (q >= 90 && q <= 97) fg = q - 90 + 8;
                        else if (q >= 100 && q <= 107) bg = q - 100 + 8;
                        else if (q == 38 || q == 48) {
                            int* slot = (q == 38) ? &fg : &bg;
                            if (k + 2 < ps.size() && ps[k+1] == 5) {
                                *slot = ps[k+2]; k += 2;
                            } else if (k + 4 < ps.size() && ps[k+1] == 2) {
                                *slot = nearest_256(ps[k+2], ps[k+3], ps[k+4]);
                                k += 4;
                            }
                        }
                    }
                    set_style(attr, fg, bg);
                }
                i = (j < in.size()) ? j + 1 : in.size();
                continue;
            }
            // OSC: ESC ] ... terminated by BEL or ST (ESC \). This is the
            // window-title injection vector; drop the whole thing.
            if (i + 1 < in.size() && in[i+1] == ']') {
                size_t j = i + 2;
                while (j < in.size() && (unsigned char)in[j] != 0x07 &&
                       !(in[j] == 0x1b && j + 1 < in.size() && in[j+1] == '\\'))
                    ++j;
                if (j < in.size() && in[j] == 0x1b) ++j;
                i = (j < in.size()) ? j + 1 : in.size();
                continue;
            }
            // Any other two-byte escape (charset select, ESC 7/8, …).
            i += (i + 1 < in.size()) ? 2 : 1;
            continue;
        }
        if (c == '\t') {
            int n = 8 - (col % 8);
            cur.text.append((size_t)n, ' ');
            cur.width += n; col += n; ++i;
            continue;
        }
        if (c < 0x20 || c == 0x7f) { ++i; continue; }   // BEL, DEL, stray C0
        int len = 1;
        int cw = codepoint_width(utf8_decode(in, i, &len));
        cur.text.append(in, i, (size_t)len);
        cur.width += cw; col += cw;
        i += (size_t)len;
    }
    if (!cur.text.empty()) out.push_back(cur);
    return out;
}


// Each of the above pairs has an optional zebra twin at pair + ZEBRA_OFFSET,
// identical fg but with a dim grey background — applied to odd data rows.
static constexpr int ZEBRA_OFFSET = 100;

static void nc_str(int y, int x, const std::string& s,
                   attr_t attrs = A_NORMAL, int cp = 0) {
    attr_t full = attrs | (cp ? (attr_t)COLOR_PAIR(cp) : 0);
    if (full != A_NORMAL) attron(full);
    mvaddstr(y, x, s.c_str());
    if (full != A_NORMAL) attroff(full);
}

// Per-chunk cache.  Columns are loaded lazily (null until fetched) so a
// horizontal viewport only pays for the source columns currently on screen.
// Strings are rendered on demand in the draw loop; we never materialize an
// NxM grid of strings for a million-row row-group.
struct CachedRG {
    int64_t first_row = 0, num_rows = 0;
    std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
    bool ok = false;  // false if read_chunk failed
};


class TableTUI {
    // SearchMode is up here for TabState (and FilterMode below).
    enum class SearchMode { None, Input, Active };

    // One tab: its source and everything the viewer keeps for it. tab_ is the
    // one on screen; switching tabs moves that pointer.
    struct TabState {
        std::unique_ptr<TabularSource>  source;
        std::string                     path;          // file path
        std::string                     label;         // short label for the tab bar
        std::string                     region;        // given with :region
        std::shared_ptr<const Config>   made;          // TuiStart::made
        bool                            has_region = false;
        bool                            initialised = false;   // setup_for_active_source ran
        // Plain text: the source is one utf8 column of lines, rendered as a
        // document — no header row, no truncation, chopped at the screen edge
        // with h/l scrolling sideways (less -S).
        bool                            text_view = false;
        int                             hscroll = 0;   // first displayed column of the line
        // Columns. Virtual → source: 1:1 for a plain source; each declared
        // INFO key of a VCF is a virtual column reading the INFO column.
        int                             num_cols = 0;
        int                             src_num_cols = 0;
        int                             idx_w = 1;     // the row-number column's width
        std::vector<std::string>        col_names;
        std::vector<std::string>        col_types_str; // the label under the name
        std::vector<int>                col_widths;
        std::vector<bool>               width_manual;  // resized with `,` / `.`
        std::vector<bool>               sized;         // width fitted to the cells (not for integers)
        std::vector<bool>               right_align, is_bool, is_rgb;
        std::vector<bool>               is_integer;    // an integer source column (not an INFO key)
        std::vector<int>                virt_src_col;
        std::vector<std::string>        virt_info_key; // "" for a source column
        std::vector<bool>               col_visible;
        // The viewport's corner, and the cell cursor every per-cell action
        // acts on. Rows are display rows (they survive a sort or filter),
        // columns virtual ones.
        int64_t                         top_row = 0;
        int                             left_col = 0;
        int64_t                         cur_row = 0;
        int                             cur_col = 0;
        // Columns 0 .. frozen-1 stay at the left while the rest scrolls: `z`
        // toggles the first one, `Z` freezes the columns through the cursor.
        int                             frozen = 0;
        bool                            wrap = false;  // `w`: long cells on several lines
        // Chunk LRU cache.
        std::map<int, CachedRG>         cache;
        std::list<int>                  lru;
        // Search: the committed query, lowercased and as a regex (ECMAScript,
        // icase; unset when it is not a valid one), and the focused match.
        SearchMode                      search_mode = SearchMode::None;
        std::string                     search_query;
        std::string                     search_query_lc;
        std::optional<std::regex>       search_regex;
        int64_t                         search_row = -1;
        bool                            search_wrap = false;   // the last one wrapped around
        bool                            search_fail = false;   // … found nothing
        bool                            search_dir_forward = true;
        // Sort and filter share the display → source row order.
        int                             sort_col = -1;
        bool                            sort_desc = false;
        std::vector<int64_t>            sort_order;
        bool                            order_materialized = false;
        bool                            filter_active = false;
        std::string                     filter_expr_str;
        FilterExpr                      filter_fx;
        int64_t                         filter_total = 0;
        // Sticky: a full-file pass (search / sort / filter / stats) ran after
        // the streaming source had already released batches, so its answer
        // covers only part of the file. Set by note_full_pass(), shown in the
        // status bar and the stats overlay until the tab is closed.
        bool                            partial_pass = false;
        std::string                     read_error;
        // Marks (`m{a-z}`): source row and column, so a sort or filter keeps
        // them on their row; and where the last mark jump came from (`''`).
        std::map<char, std::pair<int64_t, int>> marks;
        std::pair<int64_t, int>         before_jump{-1, 0};
    };
    std::vector<std::unique_ptr<TabState>> tabs_;
    TabState*      tab_ = nullptr;      // tabs_[active_tab_]
    TabularSource* src_ = nullptr;      // tab_->source
    int            active_tab_ = 0;
    int   max_col_w_;
    bool  no_index_;
    int   max_cols_cfg_;          // remembered from cfg.max_cols
    // The run's Config (region modifiers applied by main), the base of the
    // view a :w export or a copied command reproduces.
    Config base_cfg_;
    BarHistory search_hist_, filter_hist_, cmd_hist_;
    int64_t    count_ = 0;      // a count typed before a motion (12j, 3G)
    int                     tui_cap_ = 50;   // per-column ceiling for auto-fit (>= -w)
    bool                    w_set_   = false; // -w given: it caps every tab
    // The cell / width cap of the active tab: none for a tab that asks for
    // its cells in full (an AnnData summary), unless -w was given.
    int cell_cap() const {
        if (cap_override_ > 0) return cap_override_;
        return (!w_set_ && src_ && src_->show_cells_in_full()) ? (1 << 20) : tui_cap_;
    }

    // Dynamic color-pair allocation for RGB cells (pair range chosen in setup_colors).
    std::unordered_map<int,int> rgb_pair_;   // packed 0xRRGGBB → ncurses pair number
    int                         next_rgb_pair_ = NCP_PLAIN + 1;
    bool                        zebra_enabled_ = false;
    // Wrapped rows (`w`): a cell wider than its column is laid out on up to
    // kWrapMaxLines lines of the column's width, and a row is as tall as its
    // tallest cell. row_boxes_ is the frame's layout: each row drawn, its
    // first line within the data area and its height. wrap_memo_ holds the
    // frame's wrapped cells (empty: drawn as one line).
    static constexpr int        kWrapMaxLines = 8;
    struct RowBox { int64_t row; int y; int h; };
    std::vector<RowBox>         row_boxes_;
    std::unordered_map<int64_t, std::vector<std::string>> wrap_memo_;
    mutable int                 cap_override_ = 0;   // cell_cap() while a wrapped cell is formatted

    // Colour pairs for SGR-coloured text lines. Distinct from get_rgb_pair(),
    // which allocates BACKGROUND swatches for RGB columns; this one sets the
    // foreground (and optionally the background) the way a coloured log means
    // it. Bounded by COLOR_PAIRS, and shared with the RGB allocator's counter
    // so the two cannot collide.
    std::map<int, int> fg_pair_;
    bool start_applied_ = false;   // apply_start_view() ran (once per viewer)
    bool tree_return_ = false;     // opened from the JSON tree: `t` goes back
    bool back_to_tree_ = false;    // the viewer closed with `t`
    std::string tree_request_;     // `t` on a JSON file's tab: the file to view as a tree
    int get_fg_pair(int fg, int bg) {
        if (next_rgb_pair_ >= tui_reserved_pair()) return 0;
        int key = ((fg + 1) << 9) | (bg + 1);
        auto it = fg_pair_.find(key);
        if (it != fg_pair_.end()) return it->second;
        int pair = next_rgb_pair_++;
        init_pair(pair, (short)fg, (short)bg);
        fg_pair_[key] = pair;
        return pair;
    }

    int get_rgb_pair(int r, int g, int b) {
        if (COLORS < 256 || next_rgb_pair_ >= tui_reserved_pair()) return 0;
        int key = (r << 16) | (g << 8) | b;
        auto it = rgb_pair_.find(key);
        if (it != rgb_pair_.end()) return it->second;
        int pair = next_rgb_pair_++;
        init_pair(pair, -1, nearest_256(r, g, b));
        rgb_pair_[key] = pair;
        return pair;
    }

    static constexpr int    MAX_CACHE = 4;
    // Chunks the frame being drawn reads from: a sorted or filtered view can
    // show rows of more than MAX_CACHE chunks at once, and evicting one of
    // them left its rows blank. ensure_cols evicts others first, and the
    // cache may hold all of these (cache_limit_).
    std::vector<int>        frame_pin_;
    size_t                  cache_limit_ = MAX_CACHE;

    // Per-frame formatted-cell memo, keyed by frame_key(source_row, virt_col).
    // The width-fitting pass and the render pass both want the formatted text
    // of every visible integer cell; without this they'd each format it once
    // (integer columns — Start/End genomic positions — are the common case).
    // Cleared at the top of every draw(); bounded by the visible cell count.
    std::unordered_map<int64_t, std::string> frame_cells_;
    int64_t frame_key(int64_t srow, int vc) const {
        return srow * (int64_t)tab_->num_cols + vc;
    }

    // Rows to keep between the cursor and the top/bottom edge while scrolling,
    // à la vim's 'scrolloff'. Overridable from the config file.
    int     scrolloff_ = 3;
    bool    wheel_wrapped_ = false;  // the wheel placed the wrapped view; until the next key
    int     scr_r_ = 24, scr_c_ = 80;
    bool    help_open_        = false;   // overlay shown via `?` / F1 / H

    // ── Stats popup (`S` over the column under the cursor) ───────────────────
    struct TuiColStat {
        std::string name;
        std::string type;
        bool        is_num = false;
        int64_t     count  = 0;
        int64_t     nulls  = 0;
        double      d_min  = std::numeric_limits<double>::infinity();
        double      d_max  = -std::numeric_limits<double>::infinity();
        long double sum    = 0.0L;
        std::string s_min, s_max;
        std::set<std::string> distinct;
        bool        distinct_overflow = false;
        // Numeric: a uniform sample of the values (all of them up to 1 Mi)
        // for the histogram row, then the histogram's bins.
        std::vector<double>  sample;
        int64_t              seen = 0;
        uint64_t             rng  = 0x9e3779b97f4a7c15ULL;
        std::vector<int64_t> hist;
    };
    bool                       stats_open_   = false;
    int                        stats_col_    = -1;   // virtual column index
    std::optional<TuiColStat>  stats_data_;

    // ── Value-count sheet (`F`) ──────────────────────────────────────────────
    // How often each value of the cursor's column occurs among the rows the
    // live filter keeps, most frequent first; Enter narrows the filter to one.
    struct FreqEntry { std::string value; bool is_null; int64_t count; };
    static constexpr size_t    kFreqMaxDistinct = 200000;
    bool                       freq_open_   = false;
    int                        freq_col_    = -1;    // virtual column index
    std::vector<FreqEntry>     freq_rows_;
    int64_t                    freq_total_  = 0;     // rows counted
    int64_t                    freq_other_  = 0;     // rows holding a value past the cap
    int                        freq_cursor_ = 0;
    int                        freq_top_    = 0;
    std::string                freq_note_;           // why Enter did nothing

    // ── Column show/hide picker (`c`) ────────────────────────────────────────
    bool                       col_picker_open_     = false;
    int                        col_picker_cursor_   = 0;
    std::vector<int>           start_select_;       // --select for the first file
    TuiStart                   start_;              // --filter / --sort, until run()

    // ── Theme picker (`T`) ───────────────────────────────────────────────────
    bool                       theme_picker_open_   = false;
    int                        theme_picker_cursor_ = 0;

    // ── Marks ────────────────────────────────────────────────────────────────
    int                        mark_pending_ = 0;   // 'm' or '\'' awaiting its letter

    // `m{a-z}`: mark the cursor's row and column in this tab.
    void set_mark(char c) {
        const int64_t sr = source_row(tab_->cur_row);
        if (sr < 0) return;
        tab_->marks[c] = {sr, tab_->cur_col};
        copy_status_ = std::string("mark ") + c + ": row " + digits_with_sep(std::to_string(sr));
    }
    // `'{a-z}`: back to mark c; `''`: back to where the last jump started.
    void jump_mark(char c) {
        TabState& t = *tab_;
        std::pair<int64_t, int> to;
        if (c == '\'') {
            if (t.before_jump.first < 0) { copy_status_ = "no jump to return from"; return; }
            to = t.before_jump;
        } else {
            auto it = t.marks.find(c);
            if (it == t.marks.end()) { copy_status_ = std::string("mark ") + c + " is not set"; return; }
            to = it->second;
        }
        // The display row of that source row (the same one unless sorted or
        // filtered).
        int64_t row = to.first;
        if (tab_->order_materialized) {
            auto f = std::find(tab_->sort_order.begin(), tab_->sort_order.end(), to.first);
            if (f == tab_->sort_order.end()) {
                copy_status_ = c == '\'' ? std::string("that row is hidden by the filter")
                                         : std::string("mark ") + c + ": row hidden by the filter";
                return;
            }
            row = (int64_t)(f - tab_->sort_order.begin());
        }
        t.before_jump = {source_row(tab_->cur_row), tab_->cur_col};
        const int64_t tr = total_rows();
        const int dl = data_lines();
        const int64_t mt = (tr >= 0) ? std::max<int64_t>(0, tr - dl) : row;
        tab_->top_row = std::min(row, mt);
        tab_->cur_row = row;
        if (!tab_->text_view && tab_->num_cols > 0) tab_->cur_col = std::clamp(to.second, 0, tab_->num_cols - 1);
        tab_->search_row = -1;
        if (c != '\'') copy_status_ = std::string("mark ") + c;
    }

    // ── Sort by column (`s`) + Live filter (`&`) ─────────────────────────────
    //
    // Both features funnel through the same display→source indirection.
    // `sort_order[display_row] = source_row` when materialized, including
    // an empty result. An unmaterialized order means identity. This also flips
    // total_rows() over to the filtered/sorted count so the status bar,
    // scroll clamping, and search loops all see the user's view-of-the-data.

    // Live filter state (`&`).
    enum class FilterMode { None, Input };
    FilterMode                 filter_mode_   = FilterMode::None;  // input bar state
    std::string                filter_input_;        // text being typed
    size_t                     filter_cur_ = std::string::npos;  // edit point (npos = end)
    std::string                filter_err_;          // last compile error, if any

    // Copy-cell (`y`): transient status shown on the bottom bar after a copy.
    // Cleared automatically on the next non-`y` keypress.
    std::string                copy_status_;

    // Command-line (`:`): vim-style typed-command prompt at the bottom.
    //   :<N>              jump to row N (0-based, matches the index column)
    //   :q  / :quit       quit
    //   :theme NAME       switch theme (same names as --theme / T overlay)
    // Parse errors stay in the bar so the user can edit + retry.
    enum class CmdMode { None, Input };
    CmdMode                    cmd_mode_   = CmdMode::None;
    std::string                cmd_input_;          // text being typed
    size_t                     cmd_cur_ = std::string::npos;
    std::string                cmd_err_;            // last parse error

    // Translate a display-row index to the underlying source-row when a
    // sort or filter is active. All cache lookups, search row scans, and
    // load_full_row calls go through this helper so the rest of the TUI
    // can stay row-indexing-agnostic.
    int64_t source_row(int64_t display) const {
        if (!tab_->order_materialized) return display;
        if (display < 0 || display >= (int64_t)tab_->sort_order.size()) return -1;
        return tab_->sort_order[display];
    }

    // The number a source row is shown under: its own, not the display
    // position. Tables keep vv's 0-based row index, the identifier exports
    // round-trip; text files count from 1, like less -N / grep -n and the
    // status bar's "Line 1-19/29".
    std::string row_number(int64_t srow) const {
        return digits_with_sep(std::to_string(tab_->text_view ? srow + 1 : srow));
    }

    // ── Search state ─────────────────────────────────────────────────────────
    std::string search_input_;   // text being typed in the search bar
    size_t      search_cur_ = std::string::npos;

    // Compile the active search query as a case-insensitive ECMAScript regex.
    // Falls back to literal substring matching if the pattern is invalid.
    void compile_search() {
        tab_->search_regex.reset();
        if (tab_->search_query.empty()) return;
        try {
            tab_->search_regex.emplace(tab_->search_query,
                std::regex_constants::ECMAScript |
                std::regex_constants::icase      |
                std::regex_constants::optimize);
        } catch (const std::regex_error&) {
            // Leave search_regex unset — find_next() falls back to literal.
        }
    }

    // True if `val` matches the active search (regex or literal substring).
    bool cell_matches(const std::string& val,
                      const std::string& lowered_query) const {
        if (tab_->search_regex) {
            // libc++ throws when a search backtracks too far.
            try { return std::regex_search(val, *tab_->search_regex); }
            catch (const std::regex_error&) { return false; }
        }
        std::string lo = val;
        for (auto& c : lo) c = (char)std::tolower((unsigned char)c);
        return lo.find(lowered_query) != std::string::npos;
    }

    // ── Detail pane state ────────────────────────────────────────────────────
    int64_t     detail_row_   = -1;  // -1 = pane closed
    int         detail_scroll_ = 0;  // vertical scroll offset within the pane

    // Column-oriented keys that a text tab has nothing to do with. Answering
    // on the status bar rather than silently ignoring the press is the same
    // rule as #86's exit codes: never let a key look like it worked.
    static std::string TEXT_NA(const char* key) {
        return std::string(key) + ": not available for a text file "
               "(it has one column of lines)";
    }
    static constexpr int HDR_H = 3;   // column-name row + type row + rule
    static constexpr int FTR_H = 1;   // status bar
    // Banner row (row 0) + tab-bar row, both above the column header and
    // recomputed at the top of draw(). The banner is the active source's
    // top_banner() (LociSSD assembly/species/count); the tab bar appears only
    // with more than one tab. Vertical layout stacks: banner, tabs, header, data.
    int                  banner_h_ = 0;
    int                  tabbar_h_ = 0;
    // A text tab has no column-name / type / rule rows: `line / string` is
    // meaningless furniture over a document, and the three rows are three
    // fewer lines of the file.
    int hdr_h()         const { return tab_->text_view ? 0 : HDR_H; }
    // Horizontal scroll step for a text tab: half the text area, so `l` moves
    // by a useful amount on a 200-column log line without overshooting.
    int text_hstep()    const {
        int avail = scr_c_ - (no_index_ ? 0 : tab_->idx_w + 2);
        return std::max(1, avail / 2);
    }
    int data_top_y()    const { return banner_h_ + tabbar_h_ + hdr_h(); }
    int data_lines() const {
        return std::max(0, scr_r_ - hdr_h() - tabbar_h_ - banner_h_ - FTR_H);
    }

    // When a sort or filter is active the visible row count is the size of
    // sort_order, not the underlying source size. Search wrap-around, the
    // status bar's row range, and scroll clamping all depend on this.
    int64_t total_rows() const {
        if (tab_->order_materialized) return (int64_t)tab_->sort_order.size();
        return src_->total_rows();
    }
    int     num_chunks()  const { return src_->num_chunks(); }

    void note_read_status(const arrow::Status& status) {
        if (status.ok()) return;
        if (tab_->read_error.empty()) tab_->read_error = status.ToString();
        tab_->partial_pass = true;
    }

    // A known row count is not EOF: SQLite can count before reading any rows.
    // Stop only when ensure(next) makes no progress, or all random-access
    // chunks have been visited.
    bool ensure_source_chunk(int c) {
        tui_poll_signals();
        if (c < 0) return false;
        while (c >= src_->num_chunks()) {
            if (src_->random_access()) return false;
            int n = src_->num_chunks();
            {
                TuiReading reading;
                src_->ensure(n);
            }
            note_read_status(src_->read_status());
            tui_poll_signals();
            if (src_->num_chunks() <= n) return false;
        }
        return true;
    }

    void ensure_source_row(int64_t row) {
        if (row < 0 || src_->random_access()) return;
        for (;;) {
            int n = src_->num_chunks();
            if (n > 0) {
                auto last = src_->chunk_meta(n - 1);
                if (last.first_row + last.num_rows > row) return;
            }
            if (!ensure_source_chunk(n)) return;
        }
    }

    bool read_pass_chunk(int c, const std::vector<int>& cols, std::shared_ptr<arrow::Table>* out) {
        arrow::Status status;
        {
            TuiReading reading;
            status = src_->read_chunk(c, cols, out);
        }
        note_read_status(status);
        note_read_status(src_->read_status());
        tui_poll_signals();
        return status.ok() && *out;
    }

    struct PassRetention {
        TableTUI& view;
        explicit PassRetention(TableTUI& v) : view(v) {
            view.src_->set_retain_all(true);
            view.note_full_pass();
        }
        ~PassRetention() { view.src_->set_retain_all(view.tab_->order_materialized); }
    };

    // ── Search ───────────────────────────────────────────────────────────────

    // The source columns a row search reads: every column, or on a matrix
    // tab only its row-label column (the cells are numbers; gene names are
    // searched as column names by find_column_name).
    std::vector<int> search_src_cols() const {
        std::vector<int> cols;
        if (src_->is_matrix_tab()) {
            auto sch = src_->schema();
            if (sch->num_fields() > 0) {
                const auto id = sch->field(0)->type()->id();
                if (id == arrow::Type::STRING || id == arrow::Type::LARGE_STRING ||
                    id == arrow::Type::STRING_VIEW || id == arrow::Type::DICTIONARY)
                    cols.push_back(0);
            }
            return cols;
        }
        // The shown columns: a match in a hidden one could not be seen.
        std::vector<bool> shown((size_t)tab_->src_num_cols, false);
        for (size_t v = 0; v < tab_->virt_src_col.size(); ++v)
            if (const int sc = tab_->virt_src_col[v]; is_shown((int)v) && sc >= 0 && sc < tab_->src_num_cols)
                shown[(size_t)sc] = true;
        for (int i = 0; i < tab_->src_num_cols; ++i)
            if (shown[(size_t)i]) cols.push_back(i);
        return cols;
    }
    bool is_shown(int vc) const { return vc >= (int)tab_->col_visible.size() || tab_->col_visible[(size_t)vc]; }

    // Matrix tab: the next shown column whose name matches the search, from
    // `from` (inclusive) in the search direction, wrapping once; -1 if none.
    int find_column_name(int from, bool forward) const {
        if (tab_->num_cols <= 0) return -1;
        for (int k = 0; k < tab_->num_cols; ++k) {
            int vc = ((from + (forward ? k : -k)) % tab_->num_cols + tab_->num_cols) % tab_->num_cols;
            if (!is_shown(vc)) continue;
            if (cell_matches(tab_->col_names[vc], tab_->search_query_lc)) return vc;
        }
        return -1;
    }

    // Search forward (forward=true) or backward through all loaded chunks.
    // Returns absolute row index of first match >= from_row (forward) or
    // <= from_row (backward), or -1 if not found.
    // Shows "Searching…" in the status line while scanning large files.
    int64_t find_next(int64_t from_row, bool forward) {
        if (tab_->search_query.empty()) return -1;
        if (total_rows() == 0) return -1;
        const std::string& q = tab_->search_query_lc;

        std::vector<int> all_cols = search_src_cols();
        if (all_cols.empty()) return -1;

        // Check one row: returns true if any column matches the active search.
        auto row_matches = [&](const std::shared_ptr<arrow::Table>& tbl, int64_t local) -> bool {
            for (int col = 0; col < tab_->src_num_cols && col < tbl->num_columns(); ++col) {
                int64_t off = local;
                for (auto& arr : tbl->column(col)->chunks()) {
                    if (off < arr->length()) {
                        if (cell_matches(cell_to_string(*arr, off), q)) return true;
                        break;
                    }
                    off -= arr->length();
                }
            }
            return false;
        };

        // Sort active: scan display rows one at a time, translating each to
        // its source row via sort_order. Consecutive display rows can land in
        // any chunk, so a chunk is scanned whole the first time a row of it
        // comes up and its matching rows are recorded; every later row of
        // that chunk is a bit lookup. Each chunk is decoded at most once per
        // search, however the sort interleaves them, and a match near the
        // cursor still stops the scan early.
        if (tab_->order_materialized) {
            int     nc       = src_->num_chunks();
            int64_t N = (int64_t)tab_->sort_order.size();
            int64_t src_rows = 0;
            if (nc > 0) {
                auto last = src_->chunk_meta(nc - 1);
                src_rows = last.first_row + last.num_rows;
            }
            std::vector<uint8_t> scanned((size_t)nc, 0);
            std::vector<bool>    hit((size_t)src_rows, false);
            int64_t r = from_row;
            int64_t end = forward ? N : -1;
            int64_t step = forward ? +1 : -1;
            int64_t scanned_rows = 0;
            for (; r != end; r += step) {
                if (r < 0 || r >= N) break;
                if ((scanned_rows++ & 8191) == 0) {
                    tui_poll_signals();
                    mvprintw(scr_r_-1, 0, " Searching (sorted)… row %lld ",
                             (long long)r);
                    clrtoeol(); refresh();
                }
                int64_t srow = tab_->sort_order[r];
                if (srow < 0 || srow >= src_rows) continue;
                int c = chunk_for_row(srow);
                if (c < 0 || c >= nc) continue;
                if (!scanned[(size_t)c]) {
                    scanned[(size_t)c] = 1;
                    auto meta = src_->chunk_meta(c);
                    std::shared_ptr<arrow::Table> tbl;
                    if (read_pass_chunk(c, all_cols, &tbl))
                        for (int64_t l = 0; l < tbl->num_rows(); ++l)
                            if (meta.first_row + l < src_rows && row_matches(tbl, l))
                                hit[(size_t)(meta.first_row + l)] = true;
                }
                if (hit[(size_t)srow]) return r;
            }
            return -1;
        }

        if (forward) {
            for (int c = 0; ensure_source_chunk(c); ++c) {
                auto meta = src_->chunk_meta(c);
                if (meta.first_row + meta.num_rows <= from_row) continue;
                // Show progress for slow sources
                mvprintw(scr_r_ - 1, 0, " Searching… chunk %d ", c + 1);
                clrtoeol(); refresh();
                std::shared_ptr<arrow::Table> tbl;
                if (!read_pass_chunk(c, all_cols, &tbl)) continue;
                int64_t start = std::max<int64_t>(0, from_row - meta.first_row);
                for (int64_t r = start; r < tbl->num_rows(); ++r)
                    if (row_matches(tbl, r)) return meta.first_row + r;
            }
        } else {
            ensure_source_row(from_row);
            for (int c = src_->num_chunks() - 1; c >= 0; --c) {
                tui_poll_signals();
                auto meta = src_->chunk_meta(c);
                if (meta.first_row > from_row) continue;
                mvprintw(scr_r_ - 1, 0, " Searching… chunk %d ", c + 1);
                clrtoeol(); refresh();
                std::shared_ptr<arrow::Table> tbl;
                if (!read_pass_chunk(c, all_cols, &tbl)) continue;
                int64_t end = std::min(tbl->num_rows() - 1, from_row - meta.first_row);
                for (int64_t r = end; r >= 0; --r)
                    if (row_matches(tbl, r)) return meta.first_row + r;
            }
        }
        return -1;
    }

    // Commit a search: find the next match from the cursor, and move the cell
    // cursor onto it (ensure_cursor_visible() then scrolls the view). Moving
    // only the viewport did nothing: the next draw scrolled back to the cursor.
    void do_search(bool forward) {
        if (tab_->search_query.empty()) return;
        // A matrix tab matches gene names (its column names) first: the
        // cursor moves to the column. Its row labels are searched only when
        // no column name matches.
        if (src_->is_matrix_tab()) {
            const int from = tab_->search_row >= 0 ? tab_->cur_col + (forward ? 1 : -1) : tab_->cur_col;
            const int vc = find_column_name(from, forward);
            if (vc >= 0) {
                tab_->search_wrap = tab_->search_row >= 0 && (forward ? vc < from : vc > from);
                tab_->search_fail = false;
                tab_->search_row  = tab_->cur_row;
                tab_->cur_col     = vc;
                return;
            }
        }
        PassRetention retention(*this);
        // A fresh search includes the cursor's row; n / N step past it. The
        // cursor, not the last match, is the anchor, so moving it between
        // searches continues from where the user is.
        int64_t start = (tab_->search_row >= 0) ? (forward ? tab_->cur_row + 1 : tab_->cur_row - 1)
                                           : tab_->cur_row;
        int64_t found = find_next(start, forward);
        // Wrap around if not found
        if (found < 0) {
            if (!forward && !tab_->order_materialized) drain_to_eof();
            int64_t wrap_start = forward ? 0 : total_rows() - 1;
            if (!forward && total_rows() < 0 && num_chunks() > 0) {
                auto last  = src_->chunk_meta(num_chunks() - 1);
                wrap_start = last.first_row + last.num_rows - 1;
            }
            found = find_next(wrap_start, forward);
            tab_->search_wrap = (found >= 0);
        } else {
            tab_->search_wrap = false;
        }
        if (found >= 0) {
            tab_->search_row  = found;
            tab_->search_fail = false;
            tab_->cur_row     = found;
            // Put the cursor on a matching cell: keep its column if that cell
            // matches, else the first column that does. A matrix tab keeps
            // the cursor's column (the match is the row label). Columns are
            // read a window at a time, so a wide row is not read whole.
            const std::string& q = tab_->search_query_lc;
            if (!src_->is_matrix_tab() &&
                (tab_->cur_col < 0 || tab_->cur_col >= tab_->num_cols ||
                 !cell_matches(load_row_range(found, tab_->cur_col, tab_->cur_col + 1, true)[tab_->cur_col], q)))
                for (int lo = 0; lo < tab_->num_cols; lo += kRowWindowCols) {
                    const int hi = std::min(tab_->num_cols, lo + kRowWindowCols);
                    auto vals = load_row_range(found, lo, hi, true);
                    int hit = -1;
                    for (int c = lo; c < hi && hit < 0; ++c)
                        if (is_shown(c) && cell_matches(vals[c], q)) hit = c;
                    if (hit >= 0) { tab_->cur_col = hit; break; }
                }
            // Bring a match that is off screen to the top of the view.
            int dl = data_lines();
            if (found < tab_->top_row || found >= tab_->top_row + dl) {
                int64_t tr = total_rows();
                int64_t mt = (tr >= 0) ? std::max<int64_t>(0, tr - dl) : found;
                tab_->top_row = std::min(found, mt);
            }
        } else {
            tab_->search_fail = true;
        }
    }

    // True if any column of cached chunk `cr` matches the lowercased query `q`
    // at row offset `local` (the highlight check; consults decoded row groups
    // only).
    bool cached_row_matches(const CachedRG& cr, int64_t local,
                            const std::string& q) const {
        const bool matrix = src_->is_matrix_tab();
        for (size_t sc = 0; sc < cr.cols.size(); ++sc) {
            if (matrix && sc > 0) break;            // only the row label is searched
            const auto& arr = cr.cols[sc];
            if (!arr) continue;
            int64_t off = local;
            for (auto& chunk : arr->chunks()) {
                if (off < chunk->length()) {
                    if (cell_matches(cell_to_string(*chunk, off), q)) return true;
                    break;
                }
                off -= chunk->length();
            }
        }
        return false;
    }

    // True if `row` matches the active search, *without* loading new chunks.
    // Used by draw_data_row to highlight every visible match — only consults
    // already-cached cells. Returns false if the row's chunk isn't loaded.
    bool row_matches_search(int64_t row) const {
        if (tab_->search_mode != SearchMode::Active || tab_->search_query.empty()) return false;
        if (src_->num_chunks() == 0) return false;
        int64_t srow = source_row(row);
        int c = chunk_for_row(srow);
        auto it = tab_->cache.find(c);
        if (it == tab_->cache.end() || !it->second.ok) return false;
        const CachedRG& cr = it->second;
        int64_t local = srow - cr.first_row;
        if (local < 0 || local >= cr.num_rows) return false;
        return cached_row_matches(cr, local, tab_->search_query_lc);
    }

    // ── Cache ────────────────────────────────────────────────────────────────

    // Ensure cache entry for chunk `c` exists and has all requested source
    // columns loaded.  A single read_chunk() call fetches whatever's missing.
    // Ensure cache entry for chunk `c` exists and has all requested source
    // columns loaded. A single read_chunk() call fetches whatever's missing.
    //
    // `need_rows = -1` (default) means "decode the entire chunk". A positive
    // value caps the decode at the first N rows from the start of the chunk
    // — only useful for chunk 0, where `ParquetSource::read_first()` has a
    // fast `GetRecordBatchReader`-based path that skips decoding the rest of
    // the row group. The TUI passes the visible-window size plus a buffer
    // for its first paint, so opening a multi-GB parquet with ~64K rows in
    // its first row group draws in ~100 ms instead of the ~10 s the full
    // row-group decode used to take. When the user later scrolls past the
    // partial window, ensure_cols upgrades the entry by re-decoding every
    // previously-loaded column at the full row-group size.
    void ensure_cols(int c, const std::vector<int>& src_cols,
                      int64_t need_rows = -1) {
        if (c < 0 || c >= src_->num_chunks()) return;
        const int64_t chunk_total = src_->chunk_meta(c).num_rows;
        auto it = tab_->cache.find(c);
        const int64_t have = it == tab_->cache.end() ? 0 : it->second.num_rows;
        int64_t target = chunk_total;
        if (need_rows >= 0 && need_rows < chunk_total) {
            // A partial read grows geometrically: each step re-reads from the
            // top, so growing by the rows scrolled re-decoded the chunk's head
            // on every keystroke. Read it whole once half of it is wanted, and
            // never fewer rows than are loaded (the columns stay one length).
            int64_t want = std::max(need_rows, have > 0 && need_rows > have ? 2 * have : need_rows);
            target = want * 2 >= chunk_total ? chunk_total : std::max(want, have);
        }

        if (it == tab_->cache.end()) {
            while (tab_->cache.size() >= cache_limit_) {
                // The least recently used chunk the frame does not draw from.
                auto victim = std::find_if(tab_->lru.rbegin(), tab_->lru.rend(), [&](int v) {
                    return std::find(frame_pin_.begin(), frame_pin_.end(), v) == frame_pin_.end();
                });
                if (victim == tab_->lru.rend()) break;
                tab_->cache.erase(*victim);
                tab_->lru.erase(std::next(victim).base());
            }
            CachedRG cr;
            cr.first_row = src_->chunk_meta(c).first_row;
            cr.num_rows  = 0;        // nothing loaded yet
            cr.cols.assign(tab_->src_num_cols, nullptr);
            it = tab_->cache.emplace(c, std::move(cr)).first;
            tab_->lru.push_front(c);
        } else {
            tab_->lru.remove(c); tab_->lru.push_front(c);
        }
        CachedRG& cr = it->second;

        // Columns to (re)load: never-loaded, OR previously loaded but with
        // fewer rows than the new target. When target > cr.num_rows we have
        // to also re-decode every column that's already in the cache, or we'd
        // end up with a chunk whose columns have mismatched row counts.
        std::vector<int> need;
        for (int sc : src_cols) {
            if (sc < 0 || sc >= tab_->src_num_cols) continue;
            if (!cr.cols[sc] ||
                (int64_t)cr.cols[sc]->length() < target)
                need.push_back(sc);
        }
        if (target > cr.num_rows) {
            for (int sc = 0; sc < tab_->src_num_cols; ++sc) {
                if (!cr.cols[sc]) continue;
                if ((int64_t)cr.cols[sc]->length() >= target) continue;
                if (std::find(need.begin(), need.end(), sc) == need.end())
                    need.push_back(sc);
            }
        }
        if (need.empty()) return;

        std::shared_ptr<arrow::Table> tbl;
        arrow::Status status;
        {
            TuiReading reading;
            src_->ensure(c);
            // Fast path: for chunk 0 we have a slice-read that decodes only the
            // first N rows of the row group. read_first falls back to read_chunk
            // for non-Parquet sources, so this is safe regardless of format.
            status = (c == 0 && target < chunk_total) ? src_->read_first(target, need, &tbl)
                                                      : src_->read_chunk(c, need, &tbl);
        }
        note_read_status(status);
        note_read_status(src_->read_status());
        tui_poll_signals();
        if (!status.ok() || !tbl) return;
        cr.ok       = true;
        cr.num_rows = std::max<int64_t>(cr.num_rows,
                                          tbl ? tbl->num_rows() : 0);
        for (size_t i = 0; i < need.size() && (int)i < tbl->num_columns(); ++i) {
            int sc = need[i];
            auto ca = tbl->column((int)i);
            cr.cols[sc] = ca;
        }
    }

    // Extract a single cell as a formatted string (respects VCF INFO expansion,
    // per-format format_cell(), and max_col_w_ truncation).  `parsed_cache`
    // memoizes the parsed INFO map for the current row across virtual columns.
    std::string cell_at(const CachedRG& cr, int64_t local,
                        int vc,
                        std::unordered_map<std::string, std::string>* parsed_cache,
                        int* parsed_row_slot, int64_t this_row_slot) const {
        int sc = tab_->virt_src_col[vc];
        auto arr = (sc >= 0 && sc < (int)cr.cols.size()) ? cr.cols[sc] : nullptr;
        if (!arr) return "";
        int64_t off = local;
        for (auto& chunk : arr->chunks()) {
            if (off < chunk->length()) {
                std::string val;
                const std::string& key = tab_->virt_info_key[vc];
                if (!key.empty()) {
                    std::string raw = cell_to_string(*chunk, off);  // INFO: raw VCF text
                    if (parsed_cache) {
                        if (*parsed_row_slot != (int)this_row_slot) {
                            parsed_cache->clear();
                            for (auto& kv : parse_kv_list(raw))
                                parsed_cache->emplace(std::move(kv.first),
                                                      std::move(kv.second));
                            *parsed_row_slot = (int)this_row_slot;
                        }
                        auto fit = parsed_cache->find(key);
                        val = (fit != parsed_cache->end())
                                ? (fit->second.empty() ? "true" : fit->second)
                                : NULL_SYMBOL;
                    } else {
                        std::unordered_map<std::string, std::string> m;
                        for (auto& kv : parse_kv_list(raw))
                            m.emplace(std::move(kv.first), std::move(kv.second));
                        auto fit = m.find(key);
                        val = (fit != m.end())
                                ? (fit->second.empty() ? "true" : fit->second)
                                : NULL_SYMBOL;
                    }
                } else {
                    // A list / map / struct only as far as the cap shows.
                    val = cell_text_for_width(*chunk, off, cell_cap());
                }
                std::string formatted = src_->format_cell(sc, std::move(val));
                // Never truncate integer values — digits must stay readable.
                if (is_integer_type(chunk->type_id())) return formatted;
                return truncate(std::move(formatted), cell_cap());
            }
            off -= chunk->length();
        }
        return "";
    }

    // Collect the unique source columns referenced by a set of virtual cols.
    std::vector<int> src_cols_for_virt(const std::vector<int>& virt_cols) const {
        std::vector<bool> seen(tab_->src_num_cols, false);
        std::vector<int> out;
        for (int vc : virt_cols) {
            int sc = tab_->virt_src_col[vc];
            if (sc >= 0 && sc < tab_->src_num_cols && !seen[sc]) {
                seen[sc] = true; out.push_back(sc);
            }
        }
        return out;
    }

    int chunk_for_row(int64_t r) const {
        if (r < 0 || src_->num_chunks() == 0) return -1;
        // Binary search in known chunks
        int lo = 0, hi = src_->num_chunks() - 1;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            if (src_->chunk_meta(mid).first_row <= r) lo = mid; else hi = mid - 1;
        }
        return lo;
    }

    // Prefetch the source columns the visible virtual columns need, for the
    // chunks that currently intersect the viewport.  Cheap when already cached.
    // Fit each visible virtual column's width to the rows currently on screen.
    // Called after prefetch so cached chunks are available; columns whose data
    // is not yet loaded keep their previous width.
    //
    // Integer columns are fitted without an upper bound — digits must stay
    // readable, and cell_at() returns them untruncated. Every other type is
    // clamped to max_col_w_ (`-w`, default 32), because a long string does
    // legitimately need truncating; cell_at() has already applied that, so the
    // measurement can't exceed it anyway. The floor is the source's own
    // min_col_width(), so formats that ask for a minimum (LociSSD) still get
    // it and a column never collapses below its header.
    //
    // Before this, non-integer columns kept the type-based guess made at
    // setup time (string -> 12, float -> 8, list -> 14) forever, so a `name`
    // column holding 2-character values sat at 12 and a `val` column of `0.5`
    // at 8 — on a wide table that is most of the screen.
    void fit_widths_to_visible(const std::vector<int>& visible_virt_cols) {
        if (src_->num_chunks() == 0) return;
        int64_t bot = tab_->top_row + (int64_t)data_lines() - 1;
        if (total_rows() >= 0) bot = std::min(bot, total_rows() - 1);
        if (bot < tab_->top_row) return;
        for (int vc : visible_virt_cols) {
            if (vc < 0 || vc >= tab_->num_cols) continue;
            // Only integer columns are re-fitted per frame — their width tracks
            // the digits actually on screen, unbounded, so a huge value that is
            // not visible doesn't reserve space. String / list / other columns
            // are sized once to their content by autosize_columns() and
            // then left stable; a column the user resized (`,`/`.`) is pinned.
            if (!tab_->is_integer[vc] || (vc < (int)tab_->width_manual.size() && tab_->width_manual[vc]))
                continue;
            // The header block is three rows — name, type, rule — and the type
            // row is drawn at the same width, so the header and (capped) type
            // string are a floor.
            int w = (int)display_width(tab_->col_names[vc]);
            if (vc < (int)tab_->col_types_str.size())
                w = std::max(w, std::min(14, (int)display_width(tab_->col_types_str[vc])));
            for (int64_t r = tab_->top_row; r <= bot; ++r) {
                int64_t srow = source_row(r);
                int c = chunk_for_row(srow);
                auto it = tab_->cache.find(c);
                if (it == tab_->cache.end() || !it->second.ok) continue;
                const CachedRG& cr = it->second;
                int64_t local = srow - cr.first_row;
                if (local < 0 || local >= cr.num_rows) continue;
                // Format through the same path draw_data_row uses and memoize it
                // for the render pass — cell_at returns integers untruncated, so
                // this is the true display width.
                std::string val = cell_at(cr, local, vc, nullptr, nullptr, 0);
                frame_cells_[frame_key(srow, vc)] = val;
                if (val != NULL_SYMBOL) {
                    int ww = display_width(val);
                    if (ww > w) w = ww;
                }
            }
            tab_->col_widths[vc] = w;
        }
    }

    // Size each non-integer column once, the first time it is on screen with its
    // data loaded, to the 95th percentile of a sample of its rendered cells
    // (capped at tui_cap_), so the common value shows in full and the occasional
    // long one elides. Integer columns keep the per-frame fit above; a manually
    // resized column is left alone.
    void autosize_columns(const std::vector<int>& visible_virt_cols) {
        std::vector<int> todo;
        for (int vc : visible_virt_cols)
            if (!tab_->sized[vc] && !tab_->is_integer[vc] && !tab_->width_manual[vc] &&
                tab_->virt_src_col[vc] >= 0)
                todo.push_back(vc);
        const int64_t nrows = total_rows();
        if (todo.empty() || nrows == 0) return;

        // 2,000 rows from the top of the screen: a column scrolled into view
        // is loaded for the chunks on screen only.
        constexpr int64_t kSample = 2000;
        const int64_t lo = nrows < 0 ? tab_->top_row
                                     : std::max<int64_t>(0, std::min(tab_->top_row, nrows - kSample));
        const int64_t hi = nrows < 0 ? lo + kSample : std::min(nrows, lo + kSample);
        std::vector<std::vector<int>> samples(todo.size());
        std::vector<bool>             loaded(todo.size(), false);
        for (int64_t r = lo; r < hi; ++r) {
            const int64_t srow = source_row(r);
            auto it = tab_->cache.find(chunk_for_row(srow));
            if (it == tab_->cache.end() || !it->second.ok) continue;
            const CachedRG& cr = it->second;
            const int64_t local = srow - cr.first_row;
            if (local < 0 || local >= cr.num_rows) continue;
            for (size_t k = 0; k < todo.size(); ++k) {
                const int sc = tab_->virt_src_col[todo[k]];
                if (sc >= (int)cr.cols.size() || !cr.cols[sc]) continue;
                loaded[k] = true;
                const std::string val = cell_at(cr, local, todo[k], nullptr, nullptr, 0);
                if (val != NULL_SYMBOL) samples[k].push_back((int)display_width(val));
            }
        }

        std::vector<int> floors;
        for (int vc : todo)
            floors.push_back(std::max({(int)display_width(tab_->col_names[vc]),
                                       std::min(14, (int)display_width(tab_->col_types_str[vc])),
                                       src_->min_col_width(tab_->virt_src_col[vc])}));
        WidthPlanOptions opt;
        opt.percentile = cell_cap() > tui_cap_ ? 100 : 95;
        opt.c_max      = cell_cap();
        opt.slack      = 2;
        opt.min_floor  = 4;
        const std::vector<int> w = plan_column_widths(samples, floors, 0, opt);
        for (size_t k = 0; k < todo.size() && k < w.size(); ++k) {
            if (!loaded[k]) continue;      // not read yet: the next frame
            tab_->col_widths[todo[k]] = w[k];
            tab_->sized[todo[k]]      = true;
        }
    }

    void prefetch_visible(const std::vector<int>& visible_virt_cols) {
        frame_pin_.clear();
        cache_limit_ = MAX_CACHE;
        if (total_rows() == 0) return;
        // A source that reads nothing until asked (JSON) has no chunk on the
        // first paint: read one, then load its columns like any other.
        if (src_->num_chunks() == 0) {
            if (!ensure_source_chunk(0)) return;
        }
        std::vector<int> src_cols = src_cols_for_virt(visible_virt_cols);
        if (tab_->order_materialized) {
            // A sorted or filtered view draws source rows from anywhere in the
            // file (rebuild_display_order has read it to the end): load every
            // chunk the visible rows come from, whole, and keep them all for
            // this frame. Memory: the visible columns of those chunks.
            const int64_t bot = std::min<int64_t>(tab_->top_row + (int64_t)data_lines() - 1,
                                                  (int64_t)tab_->sort_order.size() - 1);
            for (int64_t r = std::max<int64_t>(tab_->top_row, 0); r <= bot; ++r) {
                const int c = chunk_for_row(tab_->sort_order[(size_t)r]);
                if (c >= 0 && std::find(frame_pin_.begin(), frame_pin_.end(), c) == frame_pin_.end())
                    frame_pin_.push_back(c);
            }
            cache_limit_ = std::max<size_t>(MAX_CACHE, frame_pin_.size());
            for (int c : frame_pin_) ensure_cols(c, src_cols);
            return;
        }
        int64_t bot = tab_->top_row + (int64_t)data_lines() - 1;
        if (total_rows() >= 0) bot = std::min(bot, total_rows() - 1);
        ensure_source_row(tab_->top_row);
        int top_chunk = chunk_for_row(tab_->top_row);
        if (top_chunk < 0) return;
        // First paint of a Parquet file: only need rows within (and just
        // past) the visible window. ensure_cols's read_first fast path
        // skips decoding the rest of the row group. The +256 gives the
        // user some scrolling headroom before we have to upgrade to a
        // full row-group decode.
        int64_t top_local = tab_->top_row -
            src_->chunk_meta(top_chunk).first_row;
        int64_t need = top_local + (int64_t)data_lines() + 256;
        ensure_cols(top_chunk, src_cols, need);
        ensure_source_row(std::max(bot, tab_->top_row));
        if (bot > tab_->top_row) {
            const int bot_chunk = chunk_for_row(bot);
            for (int c = top_chunk + 1; c <= bot_chunk; ++c) ensure_cols(c, src_cols);
        }
    }

    // ── Layout ───────────────────────────────────────────────────────────────

    // full_w > 0: the column is clipped at the screen edge — shown `w` wide of
    // its full `full_w`, so the reader sees there is more to the right.
    struct ColVis { int col, x, w; int full_w = 0; };
    // The narrowest clipped column worth drawing; below it the header shows a
    // "›" in the space left instead.
    static constexpr int kMinClipW = 3;
    static constexpr int kMinOverlayCols = 24, kMinOverlayRows = 6;   // draw()

    bool col_is_visible(int c) const {
        return c >= 0 && c < (int)tab_->col_visible.size() ? tab_->col_visible[c] : true;
    }

    bool frozen_pinned() const { return tab_->frozen > 0 && tab_->left_col >= tab_->frozen; }

    std::vector<ColVis> visible_cols() const {
        std::vector<ColVis> v;
        int x = no_index_ ? 0 : (tab_->idx_w + 2);
        // Frozen columns: pin columns 0 .. frozen-1 at the left edge and
        // scroll the rest from left_col. While left_col is inside the
        // frozen block the table draws from column 0, which shows them in
        // place. Frozen columns after the first stop at two thirds of the
        // screen, so the scrolled part keeps room for the cursor's column.
        const bool pinned = frozen_pinned();
        int start = tab_->frozen > 0 && !pinned ? 0 : tab_->left_col;
        if (pinned) {
            for (int c = 0; c < tab_->frozen && c < tab_->num_cols; ++c) {
                if (!col_is_visible(c)) continue;
                const int w = tab_->col_widths[c];
                const int limit = v.empty() ? scr_c_ : scr_c_ * 2 / 3;
                if (x + w + 2 > limit) break;
                v.push_back({c, x, w});
                x += w + 2;
            }
        }
        for (int c = start; c < tab_->num_cols; ++c) {
            if (pinned && c < tab_->frozen) continue;         // already shown
            if (!col_is_visible(c)) continue;            // hidden by user (`c` picker)
            int w = tab_->col_widths[c];
            if (x + w + 2 > scr_c_) {
                // A full-cell tab's last column (the summary's values) shows
                // clipped at the screen edge rather than not at all; Enter
                // opens the whole row. Any other table shows the first
                // column that does not fit cut at the edge, its cells ending
                // in "…", so it does not look as if the table ended there;
                // the cursor scrolls it fully into view.
                const int cw = scr_c_ - x - 2;
                if (cell_cap() > tui_cap_ && !v.empty() && cw >= 8)
                    v.push_back({c, x, cw});
                else if (!v.empty() && cw >= kMinClipW)
                    v.push_back({c, x, cw, w});
                break;
            }
            v.push_back({c, x, w});
            x += w + 2;
        }
        // A single column wider than the screen makes the loop break on its first
        // candidate, leaving `v` empty → a completely blank table. Force-emit that
        // first column, clamped to the remaining width, so there's always content.
        if (v.empty()) {
            for (int c = start; c < tab_->num_cols; ++c) {
                if (pinned && c < tab_->frozen) continue;
                if (!col_is_visible(c)) continue;
                int avail = scr_c_ - x - 2;
                if (avail < 1) avail = 1;
                v.push_back({c, x, std::min(tab_->col_widths[c], avail)});
                break;
            }
        }
        return v;
    }

    // Nearest column at or after `c` that the user hasn't hidden; falls back
    // to searching backwards, then to c itself.
    int next_visible_col(int c, int dir) const {
        if (tab_->num_cols <= 0) return 0;
        for (int i = c; i >= 0 && i < tab_->num_cols; i += dir)
            if (col_is_visible(i)) return i;
        for (int i = c; i >= 0 && i < tab_->num_cols; i -= dir)
            if (col_is_visible(i)) return i;
        return c;
    }

    // Move the viewport so the cursor is on screen. Called from draw() AFTER
    // top_row has been clamped and BEFORE the first visible_cols(), so the
    // frame that gets painted already reflects the cursor.
    void ensure_cursor_visible() {
        // ── Rows ────────────────────────────────────────────────────────────
        int64_t tr = total_rows();
        if (tab_->cur_row < 0) tab_->cur_row = 0;
        if (tr >= 0 && tab_->cur_row > tr - 1) tab_->cur_row = std::max<int64_t>(0, tr - 1);
        int dl = data_lines();
        if (dl > 0) {
            // Clamp scrolloff so it can't exceed half the viewport (otherwise
            // the two bounds cross and the row oscillates).
            // None after the wheel moved wrapped rows, a few of which can fill
            // the screen.
            int so = wheel_wrapped_ ? 0 : std::max(0, std::min(scrolloff_, (dl - 1) / 2));
            if (tab_->cur_row < tab_->top_row + so)          tab_->top_row = tab_->cur_row - so;
            if (tab_->cur_row > tab_->top_row + dl - 1 - so) tab_->top_row = tab_->cur_row - dl + 1 + so;
            if (tab_->top_row < 0) tab_->top_row = 0;
            if (tr >= 0) {
                int64_t mt = std::max<int64_t>(0, tr - dl);
                if (tab_->top_row > mt) tab_->top_row = mt;
            }
        }

        ensure_cursor_col_visible();
    }

    void ensure_cursor_col_visible() {
        if (tab_->num_cols <= 0) return;
        if (tab_->cur_col < 0) tab_->cur_col = 0;
        if (tab_->cur_col >= tab_->num_cols) tab_->cur_col = tab_->num_cols - 1;
        if (!col_is_visible(tab_->cur_col)) tab_->cur_col = next_visible_col(tab_->cur_col, +1);
        // A frozen column stays on screen however far the view scrolls, so
        // the cursor moving onto one does not scroll back to it.
        if (tab_->cur_col < tab_->left_col && tab_->cur_col >= tab_->frozen) tab_->left_col = tab_->cur_col;
        // Scroll right until the cursor column is in the rendered set. The
        // bound is what makes this safe: visible_cols() special-cases the
        // frozen column and can force-emit a single clamped column when
        // nothing fits, so "is it visible yet?" is not guaranteed monotonic —
        // without the counter this loop could spin forever and hang the TUI.
        for (int guard = 0; guard <= tab_->num_cols; ++guard) {
            bool on_screen = false;
            for (const auto& cv : visible_cols())
                if (cv.col == tab_->cur_col && cv.full_w == 0) { on_screen = true; break; }
            if (on_screen || tab_->left_col >= tab_->cur_col) break;
            ++tab_->left_col;
        }
        // A frozen column past the two-thirds cut is drawn only in place.
        if (tab_->cur_col < tab_->frozen && frozen_pinned()) {
            bool on_screen = false;
            for (const auto& cv : visible_cols())
                if (cv.col == tab_->cur_col) { on_screen = true; break; }
            if (!on_screen) tab_->left_col = 0;
        }
    }

    // ── Wrapped rows ─────────────────────────────────────────────────────────
    bool wrap_active() const { return tab_->wrap && !tab_->text_view; }
    // The lines of cell (source row, column) in wrap mode; empty when it is
    // drawn as one line: a number, a boolean, a colour, a clipped column, or
    // text that fits. The text is the cell's own, up to what the lines hold.
    const std::vector<std::string>& wrap_lines(int64_t srow, const ColVis& col, const CachedRG& cr,
                                               int64_t local) {
        auto [it, fresh] = wrap_memo_.try_emplace(frame_key(srow, col.col));
        if (!fresh) return it->second;
        if (col.full_w > 0 || col.w < 4 || tab_->right_align[col.col] || tab_->is_bool[col.col] || tab_->is_rgb[col.col])
            return it->second;
        cap_override_ = col.w * kWrapMaxLines;
        std::string text = cell_at(cr, local, col.col, nullptr, nullptr, local);
        cap_override_ = 0;
        if (display_width(text) > col.w) it->second = wrap_cell(text, col.w, kWrapMaxLines);
        return it->second;
    }
    // Screen lines of a row: its tallest cell (1 when its chunk is not loaded).
    int row_height(int64_t row, const std::vector<ColVis>& vc) {
        if (!src_ || src_->num_chunks() == 0) return 1;
        const int64_t srow = source_row(row);
        auto it = tab_->cache.find(chunk_for_row(srow));
        if (it == tab_->cache.end() || !it->second.ok) return 1;
        const int64_t local = srow - it->second.first_row;
        if (local < 0 || local >= it->second.num_rows) return 1;
        int h = 1;
        for (const auto& col : vc) h = std::max(h, (int)wrap_lines(srow, col, it->second, local).size());
        return h;
    }
    // The frame's rows from top_row down, until the data area is full (the
    // last may be cut by its lower edge).
    void layout_rows(const std::vector<ColVis>& vc) {
        row_boxes_.clear();
        const int     dl = data_lines();
        const int64_t tr = total_rows();
        int y = 0;
        for (int64_t row = tab_->top_row; y < dl && (tr < 0 || row < tr); ++row) {
            const int h = row_height(row, vc);
            row_boxes_.push_back({row, y, h});
            y += h;
        }
    }
    // Move the view by `by` rows. The cursor stays on its row until that would
    // leave the screen, then goes with the edge.
    void scroll_view(int64_t by) {
        const int     dl = data_lines();
        const int64_t tr = total_rows();
        if (dl <= 0) return;
        const int64_t before = tab_->top_row;
        int64_t top = std::max<int64_t>(0, before + by);
        if (tr >= 0 && by > 0) top = std::min(top, std::max<int64_t>(before, tr - dl));
        tab_->top_row = top;
        if (top == before) {
            // At the last page. In wrap mode its rows may run past the lower
            // edge; moving the cursor brings them up.
            if (by > 0 && wrap_active() && tr > 0) tab_->cur_row = std::min(tab_->cur_row + by, tr - 1);
            return;
        }
        int64_t last = top + dl - 1;
        if (wrap_active()) {
            const auto vc = visible_cols();
            int used = 0;
            for (last = top; last < top + dl - 1; ++last) {
                used += row_height(last, vc);
                if (used + row_height(last + 1, vc) > dl) break;
            }
        }
        wheel_wrapped_ = wrap_active();
        const int64_t so = wheel_wrapped_ ? 0 : std::clamp<int64_t>(scrolloff_, 0, (last - top) / 2);
        if (top > 0) tab_->cur_row = std::max(tab_->cur_row, top + so);
        tab_->cur_row = std::min(tab_->cur_row, last - so);
    }

    // Rows a page step moves: the data lines, or in wrap mode the rows the
    // last frame showed whole.
    int page_rows() const {
        const int dl = data_lines();
        if (!wrap_active() || row_boxes_.empty()) return dl;
        int n = 0;
        for (const auto& b : row_boxes_) n += b.y + b.h <= dl;
        return std::max(1, n);
    }
    // The row drawn on data line `line` (0 = the first below the header).
    int64_t row_at_line(int line) const {
        if (!wrap_active()) return tab_->top_row + line;
        for (const auto& b : row_boxes_)
            if (line >= b.y && line < b.y + b.h) return b.row;
        return row_boxes_.empty() ? tab_->top_row : row_boxes_.back().row + 1;
    }

    // `val` in exactly `w` columns, right-aligned for `ra`. A value that does
    // not fit keeps its beginning and ends in the ellipsis: a number shown by
    // its last digits would read as another number.
    static std::string fit(const std::string& val, int w, bool ra) {
        w = std::max(0, w);
        const int dw = display_width(val);
        if (dw <= w) {
            const std::string pad((size_t)(w - dw), ' ');
            return ra ? pad + val : val + pad;
        }
        const int ew = display_width(g_box->ell);
        if (w < ew) return std::string((size_t)w, '.');
        std::string base = val;
        if (base.ends_with(g_box->ell)) base.resize(base.size() - std::strlen(g_box->ell));
        base.resize(utf8_prefix_for_width(base, w - ew));
        base += g_box->ell;
        base.append((size_t)std::max(0, w - display_width(base)), ' ');   // half of a wide character
        return base;
    }

    // A cell of `col`: fitted to its width, or, for a clipped column, laid out
    // at its full width and cut at the screen edge with "…" — its true left
    // part (a right-aligned number is not shown by its last digits).
    static std::string cell_fit(const std::string& val, const ColVis& col, bool ra) {
        if (col.full_w <= 0) return fit(val, col.w, ra);
        const int ew = display_width(g_box->ell);
        return sub_display(fit(val, col.full_w, ra), 0, std::max(0, col.w - ew)) + g_box->ell;
    }
    // Whether a column the user has not hidden lies right of the last one
    // drawn whole or clipped (a "›" marks it when no part of it fits).
    bool more_cols_right(const std::vector<ColVis>& vc) const {
        if (vc.empty() || vc.back().full_w > 0) return false;
        for (int c = vc.back().col + 1; c < tab_->num_cols; ++c)
            if (col_is_visible(c) && !(c < tab_->frozen && frozen_pinned())) return true;
        return false;
    }
    // The right edge of the drawn table: where a row's background ends.
    int table_right(const std::vector<ColVis>& vc) const {
        if (vc.empty()) return scr_c_;
        return std::min(scr_c_, vc.back().x + vc.back().w + 2);
    }

    // ── Drawing ──────────────────────────────────────────────────────────────

    // Hit zones for the multi-tab tab bar; rebuilt every draw() so that
    // mouse clicks land on the correct tab even after window resizes.
    struct TabHit { int x0; int x1; int idx; };
    std::vector<TabHit>        tab_hit_zones_;

    // Browser-style tab bar on row 0 (only when more than one tab is open).
    // The active tab is rendered in reverse video so it "pops" out of the
    // bar; inactive tabs are dimmed. If the bar overflows, we scroll so
    // the active tab is always visible and append "›" / "‹" markers.
    // Row 0: the active source's top banner (LociSSD assembly/species/count),
    // bold and padded across the width. banner_h_ reserves the row in draw().
    void draw_banner() {
        if (banner_h_ == 0) return;
        std::string b = src_ ? src_->top_banner() : "";
        if ((int)display_width(b) > scr_c_) b = truncate(b, scr_c_);
        int pad = scr_c_ - (int)display_width(b);
        if (pad > 0) b += std::string(pad, ' ');
        nc_str(0, 0, b, A_BOLD, NCP_HEADER);
    }

    void draw_tabbar() {
        tab_hit_zones_.clear();
        if (tabbar_h_ == 0) return;

        const int row = banner_h_;   // sits just below the banner row (if any)
        const std::string hint = " [Tab] next  [⇧Tab] prev ";
        const int hint_w = (int)display_width(hint);

        // Available width for the tabs themselves (leave room for the hint
        // on the right if it fits; otherwise drop the hint and use the full width).
        int max_tabs_w = scr_c_ - 1 - (hint_w + 1);
        if (max_tabs_w < 12) max_tabs_w = scr_c_;  // hint hidden — too narrow

        // Render each tab as " label " with a thin separator between.
        // Build the full string first so we can scroll horizontally.
        struct Rendered { std::string text; int idx; bool active; };
        std::vector<Rendered> rendered;
        rendered.reserve(tabs_.size());
        for (int i = 0; i < (int)tabs_.size(); ++i) {
            std::string lab = tabs_[i]->label.empty()
                ? "(unnamed)" : tabs_[i]->label;
            // Cap individual tab labels so a single very long sheet name
            // doesn't push every other tab off-screen.
            if ((int)display_width(lab) > 24) {
                while ((int)display_width(lab) > 21) lab.pop_back();
                lab += "…";
            }
            std::string txt = " " + lab + " ";
            rendered.push_back({std::move(txt), i, i == active_tab_});
        }

        // Compute each tab's x range in an imaginary infinite-width bar.
        std::vector<int> starts(rendered.size()+1, 0);
        for (size_t i = 0; i < rendered.size(); ++i) {
            starts[i+1] = starts[i] + (int)display_width(rendered[i].text);
            if (i + 1 < rendered.size()) starts[i+1] += 1;  // separator
        }
        int total_w = starts.back();

        // Scroll so the active tab is fully visible.
        int scroll = 0;
        if (total_w > max_tabs_w) {
            int aL = starts[active_tab_];
            int aR = starts[active_tab_+1];
            // Push left edge so active tab fits in [scroll, scroll+max_tabs_w].
            if (aR - scroll > max_tabs_w) scroll = aR - max_tabs_w;
            if (aL < scroll)               scroll = aL;
            if (scroll < 0) scroll = 0;
        }

        // Paint background of the bar so unfilled space picks up theme bg.
        nc_str(row, 0, std::string(scr_c_, ' '), A_NORMAL, NCP_INDEX);

        // Emit each tab, clipped to the visible window.
        int win_x0 = scroll;
        int win_x1 = scroll + max_tabs_w;
        for (size_t i = 0; i < rendered.size(); ++i) {
            int tab_L = starts[i];
            int tab_R = starts[i+1];
            if (tab_R <= win_x0 || tab_L >= win_x1) continue;  // off-screen
            // Translate to screen x.
            int sx = tab_L - scroll;
            // Clip on the right if the tab is partially visible.
            std::string txt = rendered[i].text;
            int vis_w = std::min(tab_R, win_x1) - std::max(tab_L, win_x0);
            // If clipped at the start, drop leading chars.
            if (tab_L < win_x0) {
                int drop = win_x0 - tab_L;
                while (drop-- > 0 && !txt.empty()) txt.erase(txt.begin());
                sx = 0;
            }
            // If clipped at the right, drop trailing chars.
            if ((int)display_width(txt) > vis_w) {
                while ((int)display_width(txt) > vis_w && !txt.empty())
                    txt.pop_back();
            }
            attr_t a; int cp;
            if (rendered[i].active) {
                a  = (attr_t)(A_BOLD | A_REVERSE);
                cp = NCP_HEADER;
            } else {
                a  = A_DIM;
                cp = NCP_HEADER;
            }
            nc_str(row, sx, txt, a, cp);
            tab_hit_zones_.push_back({sx, sx + (int)display_width(txt),
                                       rendered[i].idx});
            // Separator between tabs.
            int sep_x = sx + (int)display_width(txt);
            if (i + 1 < rendered.size() && sep_x < max_tabs_w) {
                nc_str(row, sep_x, "│", A_DIM, NCP_SEP);
            }
        }

        // Scroll arrows when the bar overflows.
        if (scroll > 0)
            nc_str(row, 0, "‹", A_DIM, NCP_SEP);
        if (total_w - scroll > max_tabs_w && max_tabs_w >= 1)
            nc_str(row, max_tabs_w - 1, "›", A_DIM, NCP_SEP);

        // Hint on the right.
        if (max_tabs_w < scr_c_) {
            nc_str(row, scr_c_ - hint_w, hint, A_DIM, NCP_INDEX);
        }
    }

    void draw_header(const std::vector<ColVis>& vc) {
        const int y_names = banner_h_ + tabbar_h_;
        const int y_types = banner_h_ + tabbar_h_ + 1;
        const int y_rule  = banner_h_ + tabbar_h_ + 2;
        if (!no_index_) {
            std::string idx_pad = " " + std::string(tab_->idx_w, ' ') + " ";
            nc_str(y_names, 0, idx_pad, A_BOLD, NCP_INDEX);
            nc_str(y_types, 0, idx_pad, A_NORMAL, NCP_INDEX);
            nc_str(y_rule,  0, " " + repeat_utf8(BOX_HLINE, tab_->idx_w) + " ", A_NORMAL, NCP_SEP);
        }
        for (auto& col : vc) {
            const int fw = col.full_w > 0 ? col.full_w : col.w;
            std::string nm = truncate(tab_->col_names[col.col], fw);
            nc_str(y_names, col.x, " " + cell_fit(nm, col, tab_->right_align[col.col]) + " ",
                   A_BOLD, NCP_HEADER);
            std::string ty = (col.col < (int)tab_->col_types_str.size())
                             ? tab_->col_types_str[col.col] : std::string();
            ty = truncate(ty, fw);
            nc_str(y_types, col.x, " " + cell_fit(ty, col, tab_->right_align[col.col]) + " ",
                   A_DIM, NCP_HEADER);
            nc_str(y_rule, col.x, " " + repeat_utf8(BOX_HLINE, col.w) + " ",
                   A_NORMAL, NCP_SEP);
        }
        // Too little room left for even a clipped column: a "›" at the edge
        // says the table goes on.
        if (more_cols_right(vc) && table_right(vc) < scr_c_)
            nc_str(y_names, scr_c_ - 1, "\xe2\x80\xba", A_BOLD, NCP_HEADER);
    }

    // Paint one line of a text tab. `hscroll` is a horizontal offset in
    // DISPLAY COLUMNS, not bytes, so a line of CJK scrolls by what the user
    // sees; sub_display() does the UTF-8 walk.
    //
    // Control bytes are stripped rather than passed through: a .log can carry
    // an OSC title sequence or a raw ESC, and ncurses would hand those to the
    // terminal. The pipe path (emit_text_stream) is verbatim; the screen path
    // is sanitised. Tabs expand to the next multiple of 8, like less.
    void draw_text_row(int sy, const CachedRG& cr, int64_t local,
                       bool is_match, bool is_focused, bool cursor_row, int zo) {
        std::string line;
        auto arr = (!cr.cols.empty()) ? cr.cols[0] : nullptr;
        if (arr) {
            int64_t off = local;
            for (auto& chunk : arr->chunks()) {
                if (off < chunk->length()) { line = cell_to_string(*chunk, off); break; }
                off -= chunk->length();
            }
        }
        int x0 = no_index_ ? 0 : tab_->idx_w + 2;
        int avail = scr_c_ - x0;
        if (avail <= 0) return;

        // A highlighted row (search hit / cursor) overrides the line's own
        // colours: the highlight has to stay legible over whatever the log
        // asked for, and a half-honoured highlight reads as a rendering bug.
        attr_t row_attr = A_NORMAL; int row_cp = zo ? NCP_PLAIN + zo : 0;
        bool   override_style = false;
        if (is_match) {
            row_attr = is_focused ? (attr_t)(A_BOLD | A_REVERSE) : A_BOLD;
            row_cp = NCP_SEARCH; override_style = true;
        } else if (cursor_row) {
            row_attr = A_REVERSE; override_style = true;
        }

        for (const AnsiRun& r : ansi_runs(line)) {
            // Intersect [r.col0, r.col0+r.width) with the visible window.
            int vis_start = std::max(r.col0, tab_->hscroll);
            int vis_end   = std::min(r.col0 + r.width, tab_->hscroll + avail);
            if (vis_end <= vis_start) continue;
            std::string piece =
                sub_display(r.text, vis_start - r.col0, vis_end - vis_start);
            if (piece.empty()) continue;
            attr_t at = override_style ? row_attr : (attr_t)(r.attr);
            int    cp = override_style ? row_cp
                                       : ((r.fg >= 0 || r.bg >= 0)
                                          ? get_fg_pair(r.fg, r.bg)
                                          : (zo ? NCP_PLAIN + zo : 0));
            nc_str(sy, x0 + (vis_start - tab_->hscroll), piece, at, cp);
        }
    }

    // Line `sub` of a row (0 unless rows are wrapped) on screen line sy.
    void draw_data_row(int sy, int64_t row, const std::vector<ColVis>& vc, int sub = 0) {
        int64_t tr = total_rows();
        if (tr >= 0 && row >= tr) return;
        // When a sort is active, `row` is a display index — translate to the
        // underlying source row for all cache / search lookups below.
        int64_t srow = source_row(row);

        bool is_focused = (row == tab_->search_row);                        // n/N target
        bool is_match   = is_focused || row_matches_search(row);       // any visible hit
        int  zo = (zebra_enabled_ && !is_match && ((row - tab_->top_row) % 2 == 1))
                  ? ZEBRA_OFFSET : 0;
        auto zpair = [&](int cp) {
            return cp ? cp + zo : (zo ? NCP_PLAIN + zo : 0);
        };

        // Paint the row background first so gaps between cells pick up the zebra bg.
        if (zo) {
            int p = NCP_PLAIN + zo;
            attron(COLOR_PAIR(p));
            mvhline(sy, 0, ' ', tab_->text_view ? scr_c_ : table_right(vc));
            attroff(COLOR_PAIR(p));
        }

        if (!no_index_) {
            std::string idx_s = " " + fit(sub ? std::string() : row_number(srow), tab_->idx_w, true) + " ";
            if (is_match) nc_str(sy, 0, idx_s,
                                 is_focused ? (attr_t)(A_BOLD | A_REVERSE) : A_NORMAL,
                                 NCP_SEARCH);
            else          nc_str(sy, 0, idx_s, A_NORMAL, NCP_INDEX + zo);
        }

        if (src_->num_chunks() == 0) return;
        int  c  = chunk_for_row(srow);
        auto it = tab_->cache.find(c);
        if (it == tab_->cache.end() || !it->second.ok) return;

        int64_t local = srow - it->second.first_row;
        // Guard: row may be beyond the loaded portion of the last chunk
        // (happens while streaming and the user scrolled ahead of loaded data).
        if (local < 0 || local >= it->second.num_rows) return;

        // Text: one line, painted across the whole width from hscroll and
        // chopped at the screen edge. Deliberately bypasses cell_at() (which
        // truncates at max_col_w_, 32 by default) and fit() (which ellipsises
        // to the column width) — a document is not a cell.
        if (tab_->text_view) {
            draw_text_row(sy, it->second, local, is_match, is_focused,
                          row == tab_->cur_row, zo);
            return;
        }

        std::unordered_map<std::string, std::string> parsed;
        int parsed_row = -1;
        const bool cursor_row = (row == tab_->cur_row);
        for (auto& col : vc) {
            // Plain A_REVERSE on the cursor cell: no new colour pair, so it
            // needs no entry in any of the five Theme structs, and it layers
            // under the search-focused row's A_BOLD|A_REVERSE below.
            const attr_t cur_attr =
                (cursor_row && col.col == tab_->cur_col) ? A_REVERSE : A_NORMAL;
            // Reuse the string the width-fitting pass already formatted for
            // this cell (integer columns); otherwise format it now. Keyed by
            // source row, so it hits in the common unsorted case and falls
            // back cleanly under an active sort.
            auto mit = frame_cells_.find(frame_key(srow, col.col));
            std::string val;
            if (const auto* lines = wrap_active() ? &wrap_lines(srow, col, it->second, local) : nullptr;
                lines && !lines->empty()) {
                if (sub < (int)lines->size()) val = (*lines)[(size_t)sub];
            } else if (sub == 0) {
                val = (mit != frame_cells_.end())
                    ? mit->second
                    : cell_at(it->second, local, col.col,
                              &parsed, &parsed_row, local);
            }

            // A line of a wrapped row below this cell's last is blank (not the
            // "…" a clipped column would put there).
            auto cell_fit = [&](const std::string& v, const ColVis& cv, bool ra) {
                return sub > 0 && v.empty() ? std::string((size_t)std::max(0, cv.w), ' ')
                                            : TableTUI::cell_fit(v, cv, ra);
            };
            if (is_match) {
                // Whole row rendered with NCP_SEARCH highlight; the n/N
                // focused row gets reverse video so it stands out among the
                // other visible matches.
                nc_str(sy, col.x, " " + cell_fit(val, col, tab_->right_align[col.col]) + " ",
                       is_focused ? (attr_t)(A_BOLD | A_REVERSE)
                                  : (attr_t)(A_BOLD | cur_attr),
                       NCP_SEARCH);
                continue;
            }

            if (tab_->is_rgb[col.col]) {
                int r = 0, gv = 0, bv = 0;
                int pair = (val != NULL_SYMBOL && parse_rgb(val, &r, &gv, &bv))
                           ? get_rgb_pair(r, gv, bv) : 0;
                if (pair > 0)
                    nc_str(sy, col.x, " " + std::string(col.w, ' ') + " ", cur_attr, pair);
                else
                    nc_str(sy, col.x, " " + cell_fit(val, col, false) + " ",
                           (attr_t)((val == NULL_SYMBOL ? A_DIM : A_NORMAL) | cur_attr),
                           zpair(val == NULL_SYMBOL ? NCP_NULL : 0));
                continue;
            }

            attr_t extra = A_NORMAL; int cp = 0;
            if (val == NULL_SYMBOL)         { extra = A_DIM; cp = NCP_NULL; }
            else if (tab_->is_bool[col.col])     { cp = (val=="true")?NCP_BOOL_T:NCP_BOOL_F; }
            else if (tab_->right_align[col.col]) { cp = NCP_NUMBER; }
            nc_str(sy, col.x, " " + cell_fit(val, col, tab_->right_align[col.col]) + " ",
                   (attr_t)(extra | cur_attr), zpair(cp));
        }
    }

    // An input bar on the bottom line: `prefix`, the text, then `err`, with
    // the terminal cursor at the edit point. Widths are display columns, and
    // text wider than the line scrolls so the cursor stays on screen.
    void draw_input_bar(char prefix, const std::string& text, size_t cur,
                        const std::string& err) {
        if (cur > text.size()) cur = text.size();
        const int avail = std::max(1, scr_c_ - 2);          // prefix + cursor cell
        size_t from = 0;                                     // first byte shown
        while ((int)display_width(text.substr(from, cur - from)) > avail) {
            ++from;
            while (from < text.size() && ((unsigned char)text[from] & 0xC0) == 0x80) ++from;
        }
        std::string shown = text.substr(from);
        if (!err.empty()) shown += "    !! " + err;
        std::string bar = std::string(1, prefix) + truncate(shown, scr_c_ - 1);
        int w = (int)display_width(bar);
        if (w < scr_c_) bar += std::string((size_t)(scr_c_ - w), ' ');
        move(scr_r_ - 1, 0);
        addstr(bar.c_str());
        curs_set(1);
        move(scr_r_ - 1, 1 + (int)display_width(text.substr(from, cur - from)));
    }

    void draw_status(const std::vector<ColVis>& vc) {
        // ── Search-input mode: show a vim-style search bar ───────────────────
        if (tab_->search_mode == SearchMode::Input) {
            draw_input_bar(tab_->search_dir_forward ? '/' : '?', search_input_, search_cur_, "");
            return;
        }
        // ── Filter-input mode: `&<expression>`; show parse error if any ─────
        if (filter_mode_ == FilterMode::Input) {
            draw_input_bar('&', filter_input_, filter_cur_, filter_err_);
            return;
        }
        // ── Command-line input: `:command`; show parse error if any ─────────
        if (cmd_mode_ == CmdMode::Input) {
            draw_input_bar(':', cmd_input_, cmd_cur_, cmd_err_);
            return;
        }
        curs_set(0);

        // ── Normal status bar ────────────────────────────────────────────────
        int64_t tr  = total_rows();
        int64_t bot = tab_->top_row + (int64_t)page_rows();
        if (tr >= 0) {
            bot = std::min(bot, tr);
        } else if (src_ && src_->num_chunks() > 0 && !tab_->order_materialized) {
            // Not fully read yet: end the range at the rows loaded so far, not
            // at the bottom of the viewport ("Row 1-40/?" over 30 rows).
            const auto last = src_->chunk_meta(src_->num_chunks() - 1);
            bot = std::min(bot, last.first_row + last.num_rows);
        }

        std::string s = tab_->text_view ? " Line " : " Row ";
        s += digits_with_sep(std::to_string(tr == 0 ? 0 : tab_->top_row + 1)) + "-" +
             digits_with_sep(std::to_string(bot)) + "/";
        s += (tr >= 0) ? digits_with_sep(std::to_string(tr)) : "?";

        note_read_status(src_->read_status());
        if (!tab_->read_error.empty())
            s += "  [READ ERROR: " + truncate(tab_->read_error, 48) + "] [PARTIAL]";
        const auto limit = src_->preview_limit();
        if (limit.capped()) {
            s += "  [CAPPED";
            if (limit.rows_capped())
                s += " rows " + digits_with_sep(std::to_string(limit.shown_rows)) + "/" +
                     digits_with_sep(std::to_string(limit.full_rows));
            if (limit.cols_capped())
                s += " cols " + digits_with_sep(std::to_string(limit.shown_cols)) + "/" +
                     digits_with_sep(std::to_string(limit.full_cols));
            s += "]";
        }

        if (tab_->text_view) {
            // "Col 1-5/5" is meaningless over one column. Report the
            // horizontal scroll offset instead, and only once it is non-zero
            // so the common case stays uncluttered.
            if (tab_->hscroll > 0) s += "  +" + std::to_string(tab_->hscroll) + "c";
        } else if (!vc.empty()) {
            s += "  Col ";
            // The range counts columns shown whole, not a clipped last one.
            const int last = (vc.back().full_w > 0 && vc.size() > 1)
                ? vc[vc.size() - 2].col : vc.back().col;
            s += std::to_string(vc.front().col+1) + "-";
            s += std::to_string(last+1)  + "/";
            s += std::to_string(tab_->num_cols);
        }
        // Tab indicator: just the numeric position. The browser-style
        // tab bar above the column header carries the labels.
        if (tabs_.size() > 1) {
            s += "  tab ";
            s += std::to_string(active_tab_ + 1);
            s += "/";
            s += std::to_string(tabs_.size());
        }
        // Filter indicator (truncate the expression so the bar stays one line).
        if (tab_->filter_active) {
            std::string expr = tab_->filter_expr_str;
            if ((int)display_width(expr) > 28) {
                expr.resize(25);
                expr += "...";
            }
            s += "  filter:";
            s += expr;
            int64_t src_n = src_->total_rows();
            if (src_n >= 0) {
                s += "  ";
                s += digits_with_sep(std::to_string(tab_->filter_total));
                s += "/";
                s += digits_with_sep(std::to_string(src_n));
            }
        }
        // Sort indicator
        if (tab_->order_materialized && tab_->sort_col >= 0 && tab_->sort_col < (int)tab_->col_names.size()) {
            s += "  sort:";
            s += tab_->col_names[tab_->sort_col];
            s += tab_->sort_desc ? " ↓" : " ↑";
        }
        // Hidden-column indicator
        if (!tab_->col_visible.empty()) {
            int hidden = 0;
            for (auto v : tab_->col_visible) if (!v) ++hidden;
            if (hidden > 0) {
                s += "  hidden:";
                s += std::to_string(hidden);
            }
        }
        // A search / sort / filter / stats pass ran over a stream that had
        // already released batches — say so rather than present a partial
        // answer as complete.
        if (tab_->partial_pass && tab_->read_error.empty()) s += "  [PARTIAL]";
        // Show search state
        if (tab_->search_mode == SearchMode::Active && !tab_->search_query.empty()) {
            s += tab_->search_dir_forward ? "  /" : "  ?";
            s += tab_->search_query;
            if (!tab_->search_regex && !tab_->search_query.empty())
                s += " (literal)";
            if (tab_->search_fail)         s += " (not found)";
            else if (tab_->search_wrap)    s += " (wrapped)";
            s += "  [n/N]:next/prev  [Esc]:clear";
        } else if (!copy_status_.empty()) {
            s += "  " + copy_status_;
        } else {
            if (tab_->text_view) {
                // No column keys to advertise: h/l scroll the line, and
                // sort / column-picker / stats do not apply to one column
                // of prose.
                s += "  [h/l]:←→scroll  [0]:home  [j/k]:lines  /:search  "
                     "&:filter  ::cmd  Enter:detail  y:copy  T:theme  H:help  q:quit";
            } else {
            bool need_lr = tab_->left_col > 0 || (!vc.empty() && vc.back().col < tab_->num_cols-1);
            if (need_lr) s += "  [h/l]:←→col  [,/.]:narrow/widen";
            s += "  [j/k]:rows  /:search  &:filter  ::cmd  Enter:detail  S:stats  s:sort  c:cols  y:copy  T:theme  H:help  q:quit";
            }
        }
        if ((int)s.size() < scr_c_) s += std::string(scr_c_ - (int)s.size(), ' ');
        attron(A_REVERSE);
        mvaddnstr(scr_r_ - 1, 0, s.c_str(), scr_c_);
        attroff(A_REVERSE);
    }

    // ── Detail pane ──────────────────────────────────────────────────────────

    // Fetch all (virtual) columns of one row with FULL (untruncated) values.
    // Loads any columns not already in cache (only once: subsequent openings
    // of the detail pane on other rows in the same chunk are free).
    std::vector<std::string> load_full_row(int64_t row) { return load_row_range(row, 0, tab_->num_cols); }

    // The text a search compares for one cell: cell_to_string of the source
    // column (no digit grouping), as cached_row_matches sees it. False when
    // the cell cannot be read; *null is set for a null cell.
    bool search_text_at(int64_t row, int vc, std::string* out, bool* null) {
        *null = false;
        if (vc < 0 || vc >= tab_->num_cols || src_->num_chunks() == 0) return false;
        if (row < 0 || (total_rows() >= 0 && row >= total_rows())) return false;
        const int sc = tab_->virt_src_col[vc];
        if (sc < 0) return false;
        const int64_t srow = source_row(row);
        const int c = chunk_for_row(srow);
        ensure_cols(c, {sc});
        auto it = tab_->cache.find(c);
        if (it == tab_->cache.end() || !it->second.ok) return false;
        const CachedRG& cr = it->second;
        int64_t off = srow - cr.first_row;
        if (off < 0 || off >= cr.num_rows || sc >= (int)cr.cols.size() || !cr.cols[sc]) return false;
        for (auto& chunk : cr.cols[sc]->chunks()) {
            if (off < chunk->length()) {
                *null = chunk->IsNull(off);
                *out = cell_to_string(*chunk, off);
                return true;
            }
            off -= chunk->length();
        }
        return false;
    }

    static std::string regex_escape(const std::string& s) {
        std::string o;
        for (char ch : s) {
            if (std::strchr("\\^$.|?*+()[]{}/", ch) && ch != '\0') o += '\\';
            o += ch;
        }
        return o;
    }

    // Exchange virtual columns a and b: every per-column array, and the
    // indices that name a column (cursor, sort, overlays, marks).
    void swap_cols(int a, int b) {
        if (a == b || a < 0 || b < 0 || a >= tab_->num_cols || b >= tab_->num_cols) return;
        auto sw = [&](auto& v) {
            if (a >= (int)v.size() || b >= (int)v.size()) return;
            // The value type, not auto: vector<bool>'s element is a proxy.
            typename std::decay_t<decltype(v)>::value_type t = v[(size_t)a];
            v[(size_t)a] = v[(size_t)b];
            v[(size_t)b] = t;
        };
        sw(tab_->col_names); sw(tab_->col_types_str); sw(tab_->col_widths); sw(tab_->width_manual); sw(tab_->sized);
        sw(tab_->right_align); sw(tab_->is_bool); sw(tab_->is_rgb); sw(tab_->is_integer);
        sw(tab_->virt_src_col); sw(tab_->virt_info_key); sw(tab_->col_visible);
        auto remap = [&](int& c) { if (c == a) c = b; else if (c == b) c = a; };
        remap(tab_->cur_col); remap(tab_->sort_col); remap(stats_col_); remap(freq_col_);
        for (auto& [k, m] : tab_->marks) remap(m.second);
    }

    // Columns read at a time when a wide row is read in parts (the detail
    // pane of a tab past this many columns, the search landing).
    static constexpr int kRowWindowCols = 256;

    // Virtual columns [lo, hi) of one row, untruncated; the other entries of
    // the returned vector (num_cols long) stay empty. Reads only the source
    // columns behind [lo, hi) that are not cached yet. `raw`: the values as an
    // export writes them, without digit grouping.
    std::vector<std::string> load_row_range(int64_t row, int lo, int hi, bool raw = false) {
        std::vector<std::string> out(tab_->num_cols);
        lo = std::max(0, lo);
        hi = std::min(tab_->num_cols, hi);
        if (lo >= hi) return out;
        if (row < 0 || (total_rows() >= 0 && row >= total_rows())) return out;
        if (src_->num_chunks() == 0) return out;
        int64_t srow = source_row(row);
        int c = chunk_for_row(srow);
        std::vector<int> want;
        for (int vc = lo; vc < hi; ++vc)
            if (tab_->virt_src_col[vc] >= 0) want.push_back(tab_->virt_src_col[vc]);
        std::sort(want.begin(), want.end());
        want.erase(std::unique(want.begin(), want.end()), want.end());
        ensure_cols(c, want);
        auto it = tab_->cache.find(c);
        if (it == tab_->cache.end() || !it->second.ok) return out;
        const CachedRG& cr = it->second;
        int64_t local = srow - cr.first_row;
        if (local < 0 || local >= cr.num_rows) return out;

        // We want untruncated values here; cell_at() applies max_col_w_.
        // Temporarily bypass via a local unwrap.
        std::unordered_map<std::string, std::string> parsed;
        int parsed_row = -1;
        for (int vc = lo; vc < hi; ++vc) {
            int sc = tab_->virt_src_col[vc];
            auto arr = (sc >= 0 && sc < (int)cr.cols.size()) ? cr.cols[sc] : nullptr;
            if (!arr) continue;
            int64_t off = local;
            for (auto& chunk : arr->chunks()) {
                if (off < chunk->length()) {
                    std::string val;
                    const std::string& key = tab_->virt_info_key[vc];
                    if (!key.empty()) {
                        if (parsed_row != (int)local) {
                            parsed.clear();
                            for (auto& kv : parse_kv_list(cell_to_string(*chunk, off)))
                                parsed.emplace(std::move(kv.first),
                                               std::move(kv.second));
                            parsed_row = (int)local;
                        }
                        auto fit = parsed.find(key);
                        val = (fit != parsed.end())
                                ? (fit->second.empty() ? "true" : fit->second)
                                : NULL_SYMBOL;
                    } else {
                        val = raw ? cell_to_string(*chunk, off) : cell_to_display_string(*chunk, off);
                    }
                    out[vc] = raw ? std::move(val) : src_->format_cell(sc, std::move(val));
                    break;
                }
                off -= chunk->length();
            }
        }
        return out;
    }

    // Build the list of (label, value) lines shown in the detail pane.
    // Columns whose value looks like a k=v list are followed by indented sub-entries.
    std::vector<std::pair<std::string,std::string>>
    build_detail_lines(const std::vector<std::string>& vals, int lo = 0, int hi = -1) const {
        std::vector<std::pair<std::string,std::string>> L;
        if (hi < 0) hi = tab_->num_cols;
        for (int ci = lo; ci < hi; ++ci) {
            L.emplace_back(tab_->col_names[ci], vals[ci]);
            if (looks_like_kv_list(vals[ci])) {
                for (auto& [k, v] : parse_kv_list(vals[ci]))
                    L.emplace_back("  " + k, v);
            }
        }
        return L;
    }

    // Centred help overlay listing every TUI keybinding. Toggle with `?` /
    // F1 / `H`. Exits on any keystroke (including the toggle keys).
    // ── Stats popup helpers ──────────────────────────────────────────────────
    //
    // Computes per-column count / nulls / min / max / mean / distinct on
    // demand. Same shape as print_describe, just for a single virtual column.
    void compute_stats_for(int virt_col) {
        TuiColStat cs;
        int sc = (virt_col >= 0 && virt_col < (int)tab_->virt_src_col.size())
                  ? tab_->virt_src_col[virt_col] : -1;
        if (sc < 0) { stats_data_ = std::move(cs); return; }
        PassRetention retention(*this);
        auto field = src_->schema()->field(sc);
        cs.name = tab_->col_names[virt_col];
        cs.type = type_label(*field->type());
        cs.is_num = is_numeric_type(field->type()->id());
        const std::string& info_key = tab_->virt_info_key[virt_col];
        std::vector<int> need = {sc};
        for (int c = 0; ensure_source_chunk(c); ++c) {
            mvprintw(scr_r_ - 1, 0, " Computing stats… chunk %d ", c + 1);
            clrtoeol(); refresh();
            std::shared_ptr<arrow::Table> tbl;
            if (!read_pass_chunk(c, need, &tbl)) continue;
            auto col = tbl->column(0);
            for (auto& ch : col->chunks()) {
                int64_t n = ch->length();
                for (int64_t r = 0; r < n; ++r) {
                    std::string raw;
                    if (ch->IsNull(r)) { cs.nulls++; continue; }
                    if (!info_key.empty()) {
                        // VCF INFO expansion: parse the key=value list, look
                        // up our key; absence counts as null.
                        std::string blob = cell_to_string(*ch, r);
                        auto kvs = parse_kv_list(blob);
                        bool found = false;
                        for (auto& kv : kvs) {
                            if (kv.first == info_key) {
                                raw = kv.second.empty() ? "true" : kv.second;
                                found = true; break;
                            }
                        }
                        if (!found) { cs.nulls++; continue; }
                    } else {
                        raw = cell_to_string(*ch, r);
                    }
                    cs.count++;
                    if (cs.is_num) {
                        double d;
                        if (!array_value_as_double(*ch, r, &d)) {
                            // Last resort for an is_numeric type the extractor
                            // somehow can't read: parse the string repr.
                            try { d = std::stod(raw); } catch (...) { continue; }
                        }
                        if (d < cs.d_min) cs.d_min = d;
                        if (d > cs.d_max) cs.d_max = d;
                        cs.sum += d;
                        if (!std::isnan(d)) {
                            constexpr size_t kSampleCap = size_t{1} << 20;
                            if (cs.sample.size() < kSampleCap) {
                                cs.sample.push_back(d);
                            } else {
                                const uint64_t j = splitmix64(cs.rng) % (uint64_t)(cs.seen + 1);
                                if (j < kSampleCap) cs.sample[j] = d;
                            }
                            ++cs.seen;
                        }
                    } else {
                        if (cs.count == 1 || raw < cs.s_min) cs.s_min = raw;
                        if (cs.count == 1 || raw > cs.s_max) cs.s_max = raw;
                        if (!cs.distinct_overflow) {
                            cs.distinct.insert(raw);
                            if (cs.distinct.size() > 16) {
                                cs.distinct_overflow = true;
                                cs.distinct.clear();
                            }
                        }
                    }
                }
            }
        }
        if (cs.is_num) {
            cs.hist = histogram_bins(cs.sample, cs.d_min, cs.d_max, kStatsHistBins);
            std::vector<double>().swap(cs.sample);
        }
        stats_data_ = std::move(cs);
    }
    static constexpr int kStatsHistBins = 32;

    // Count the values of virtual column `virt_col` over the rows the live
    // filter keeps. Values are the text a filter literal would need (floats
    // in their exact form), so Enter can filter to one. Past kFreqMaxDistinct
    // distinct values, rows holding a new value are only counted in total.
    void compute_freq_for(int virt_col) {
        freq_rows_.clear(); freq_total_ = freq_other_ = 0;
        freq_cursor_ = freq_top_ = 0; freq_note_.clear();
        int sc = (virt_col >= 0 && virt_col < (int)tab_->virt_src_col.size())
                  ? tab_->virt_src_col[virt_col] : -1;
        if (sc < 0) return;
        PassRetention      retention(*this);
        ExactFloats exact;
        const std::string& info_key = tab_->virt_info_key[virt_col];
        std::vector<int> need = {sc};
        if (tab_->filter_active)
            for (int fc : union_with_filter({}, tab_->filter_fx))
                if (std::find(need.begin(), need.end(), fc) == need.end())
                    need.push_back(fc);
        std::unordered_map<std::string, int64_t> counts;
        int64_t nulls = 0;
        for (int c = 0; ensure_source_chunk(c); ++c) {
            mvprintw(scr_r_ - 1, 0, " Counting values… chunk %d ", c + 1);
            clrtoeol(); refresh();
            if (tab_->filter_active && !chunk_may_match(*src_, c, tab_->filter_fx)) continue;   // bounds rule it out
            std::shared_ptr<arrow::Table> tbl;
            if (!read_pass_chunk(c, need, &tbl)) continue;
            auto col = tbl->column(0);
            int64_t row = 0;
            for (auto& ch : col->chunks()) {
                for (int64_t r = 0; r < ch->length(); ++r, ++row) {
                    if (tab_->filter_active) {
                        bool keep = false;
                        for (const auto& clause : tab_->filter_fx.groups) {
                            bool all = true;
                            for (const auto& a : clause)
                                if (!eval_atom(*tbl, row, a, need)) { all = false; break; }
                            if (all) { keep = true; break; }
                        }
                        if (!keep) continue;
                    }
                    ++freq_total_;
                    if (ch->IsNull(r)) { ++nulls; continue; }
                    std::string v = cell_to_string(*ch, r);
                    if (!info_key.empty()) {
                        bool found = false;
                        for (auto& kv : parse_kv_list(v))
                            if (kv.first == info_key) {
                                v = kv.second.empty() ? "true" : kv.second;
                                found = true; break;
                            }
                        if (!found) { ++nulls; continue; }
                    }
                    auto it = counts.find(v);
                    if (it != counts.end())                  ++it->second;
                    else if (counts.size() < kFreqMaxDistinct) counts.emplace(std::move(v), 1);
                    else                                      ++freq_other_;
                }
            }
        }
        freq_rows_.reserve(counts.size() + 1);
        for (auto& [v, n] : counts) freq_rows_.push_back({v, false, n});
        if (nulls) freq_rows_.push_back({"(null)", true, nulls});
        std::sort(freq_rows_.begin(), freq_rows_.end(),
                  [](const FreqEntry& a, const FreqEntry& b) {
                      if (a.count != b.count) return a.count > b.count;
                      if (a.is_null != b.is_null) return b.is_null;   // null last among ties
                      return a.value < b.value;
                  });
    }

    int freq_visible_lines() const { return std::max(1, std::min(scr_r_ - 2, 30) - 6); }

    void draw_freq_overlay() {
        const int lines = freq_visible_lines();
        auto with_sep = [](int64_t v) { return digits_with_sep(std::to_string(v)); };
        std::string summary = with_sep(freq_total_) + " rows" +
                              (tab_->filter_active ? " (filtered)" : "") + ", " +
                              with_sep((int64_t)freq_rows_.size()) + " values";
        if (freq_other_)
            summary += "; " + with_sep(freq_other_) + " rows hold values past the first " +
                       with_sep((int64_t)kFreqMaxDistinct);
        if (tab_->partial_pass) summary += "; PARTIAL";
        if (src_->preview_limit().capped()) summary += "; CAPPED";
        const std::string hint = freq_note_.empty()
            ? std::string("Enter: filter to value   Esc: close") : freq_note_;
        int w_n = 5;
        for (const auto& e : freq_rows_) w_n = std::max(w_n, (int)with_sep(e.count).size());
        const std::string title = " value counts: " + tab_->col_names[freq_col_] + " ";
        int w_v = 0;
        for (int i = 0; i < (int)freq_rows_.size() && i < 500; ++i)
            w_v = std::max(w_v, (int)display_width(freq_rows_[i].value));
        int inner = std::max({w_n + 2 + 6 + 2 + w_v, (int)display_width(title),
                              (int)display_width(summary), (int)display_width(hint)});
        int panel_w = std::min(inner + 4, scr_c_);
        const int shown = std::min(lines, std::max(1, (int)freq_rows_.size()));
        int panel_h = std::min(shown + 5, scr_r_);   // borders, summary, header, hint
        int y0 = std::max(0, (scr_r_ - panel_h) / 2);
        int x0 = std::max(0, (scr_c_ - panel_w) / 2);
        {
            int title_w = (int)display_width(title);
            int rest = std::max(0, panel_w - 2 - title_w);
            std::string top = BOX_TL;
            for (int i = 0; i < rest / 2; ++i) top += BOX_HLINE;
            top += title;
            for (int i = 0; i < rest - rest / 2; ++i) top += BOX_HLINE;
            top += BOX_TR;
            nc_str(y0, x0, top, A_BOLD);
        }
        for (int i = 1; i < panel_h - 1; ++i) {
            mvaddstr(y0 + i, x0, BOX_VLINE);
            mvhline(y0 + i, x0 + 1, ' ', panel_w - 2);
            mvaddstr(y0 + i, x0 + panel_w - 1, BOX_VLINE);
        }
        const int avail = panel_w - 4;
        auto put = [&](int yy, std::string text, attr_t attr) {
            if ((int)display_width(text) > avail) text = truncate(text, avail);
            nc_str(yy, x0 + 2, text, attr);
        };
        put(y0 + 1, summary, A_NORMAL);
        char head[64];
        std::snprintf(head, sizeof(head), "%*s  %6s  ", w_n, "count", "%");
        put(y0 + 2, std::string(head) + "value", A_BOLD);
        for (int i = 0; i < shown && freq_top_ + i < (int)freq_rows_.size(); ++i) {
            const auto& e = freq_rows_[freq_top_ + i];
            char buf[64];
            double pct = freq_total_ ? 100.0 * (double)e.count / (double)freq_total_ : 0.0;
            std::snprintf(buf, sizeof(buf), "%*s  %5.1f%%  ", w_n, with_sep(e.count).c_str(), pct);
            std::string line = std::string(buf) + e.value;
            const bool cur = freq_top_ + i == freq_cursor_;
            if (cur) mvhline(y0 + 3 + i, x0 + 1, ' ', panel_w - 2);
            put(y0 + 3 + i, line, cur ? A_REVERSE : (e.is_null ? A_DIM : A_NORMAL));
        }
        put(y0 + panel_h - 2, hint, A_DIM);
        std::string bot = BOX_BL;
        for (int i = 0; i < panel_w - 2; ++i) bot += BOX_HLINE;
        bot += BOX_BR;
        nc_str(y0 + panel_h - 1, x0, bot, A_BOLD);
    }

    // Narrow the live filter to the value under the sheet's cursor: `col ==
    // value` (or `col is null`), ANDed to the current filter. Returns false, with freq_note_ saying why, when it cannot.
    bool apply_freq_filter() {
        if (freq_cursor_ < 0 || freq_cursor_ >= (int)freq_rows_.size()) return false;
        const FreqEntry& e = freq_rows_[freq_cursor_];
        if (!tab_->virt_info_key[freq_col_].empty()) {
            freq_note_ = "an INFO key is filtered with --expand INFO";
            return false;
        }
        std::string expr, why;
        if (!narrow_filter_to_value(tab_->filter_active ? tab_->filter_expr_str : std::string(),
                                    *src_->schema(), tab_->virt_src_col[freq_col_],
                                    ValueCount{e.value, e.count, e.is_null}, &expr, &why)) {
            freq_note_ = why == "could not combine with the current filter"
                       ? why + "; edit it with &" : why;
            return false;
        }
        FilterExpr fx;
        std::string err;
        if (!parse_filter_expr(expr, *src_->schema(), &fx, &err)) {
            freq_note_ = err;
            return false;
        }
        tab_->filter_fx       = std::move(fx);
        tab_->filter_expr_str = expr;
        tab_->filter_active   = true;
        filter_err_.clear();
        rebuild_display_order();
        to_first_row();
        return true;
    }

    void draw_stats_overlay() {
        if (!stats_data_) return;
        const auto& cs = *stats_data_;
        auto fmt_num = [](double v) -> std::string {
            char buf[32]; std::snprintf(buf, sizeof(buf), "%.6g", v); return buf;
        };
        auto with_sep = [](int64_t v) {
            return digits_with_sep(std::to_string(v));
        };
        std::vector<std::pair<std::string,std::string>> rows;
        rows.emplace_back("Column", cs.name);
        rows.emplace_back("Type",   cs.type);
        rows.emplace_back("Count",  with_sep(cs.count));
        rows.emplace_back("Nulls",  with_sep(cs.nulls));
        if (cs.count == 0) {
            rows.emplace_back("Min", "-");
            rows.emplace_back("Max", "-");
        } else if (cs.is_num) {
            rows.emplace_back("Min",  fmt_num(cs.d_min));
            rows.emplace_back("Max",  fmt_num(cs.d_max));
            rows.emplace_back("Mean", fmt_num((double)(cs.sum / (long double)cs.count)));
            // The distribution over [Min, Max], one glyph per equal-width
            // bin, with the range under it.
            if (!cs.hist.empty()) {
                rows.emplace_back("Hist", sparkline(cs.hist));
                const std::string lo = fmt_num(cs.d_min), hi = fmt_num(cs.d_max);
                const int w = (int)cs.hist.size();
                const int gap = w - (int)(lo.size() + hi.size());
                rows.emplace_back("", gap >= 1 ? lo + std::string((size_t)gap, ' ') + hi
                                               : lo + " .. " + hi);
                if (cs.seen > (int64_t)(size_t{1} << 20))
                    rows.emplace_back("", "(from a sample of " + with_sep(int64_t{1} << 20) + ")");
            }
        } else {
            rows.emplace_back("Min", cs.s_min);
            rows.emplace_back("Max", cs.s_max);
            rows.emplace_back("Distinct", cs.distinct_overflow
                ? std::string(">16")
                : std::to_string(cs.distinct.size()));
        }
        // These numbers were computed over a stream that had already released
        // batches — mark them rather than let them read as whole-file stats.
        if (tab_->partial_pass)
            rows.emplace_back("Scope", tab_->read_error.empty() ? "PARTIAL (batches released)"
                                                           : "PARTIAL (read error)");
        if (src_->preview_limit().capped()) rows.emplace_back("Scope", "CAPPED preview");

        int w_l = 8, w_r = 0;
        for (auto& [l, v] : rows) {
            w_l = std::max(w_l, (int)display_width(l));
            w_r = std::max(w_r, (int)display_width(v));
        }
        const std::string title = " column stats ";
        int inner = std::max(w_l + 2 + w_r, (int)display_width(title));
        int panel_w = inner + 4;            // │ label␣␣value │
        int panel_h = (int)rows.size() + 2;  // borders + one line per row
        if (panel_w > scr_c_) panel_w = scr_c_;
        if (panel_h > scr_r_) panel_h = scr_r_;
        int y0 = std::max(0, (scr_r_ - panel_h) / 2);
        int x0 = std::max(0, (scr_c_ - panel_w) / 2);

        // Top border with title.
        {
            int title_w = (int)display_width(title);
            int rest = std::max(0, panel_w - 2 - title_w);
            int pad_l = rest / 2;
            int pad_r = rest - pad_l;
            std::string top = BOX_TL;
            for (int i = 0; i < pad_l; ++i) top += BOX_HLINE;
            top += title;
            for (int i = 0; i < pad_r; ++i) top += BOX_HLINE;
            top += BOX_TR;
            nc_str(y0, x0, top, A_BOLD);
        }
        for (int i = 1; i < panel_h - 1; ++i) {
            mvaddstr(y0 + i, x0, BOX_VLINE);
            mvhline(y0 + i, x0 + 1, ' ', panel_w - 2);
            mvaddstr(y0 + i, x0 + panel_w - 1, BOX_VLINE);
        }
        for (int i = 0; i < (int)rows.size() && i + 1 < panel_h - 1; ++i) {
            int yy = y0 + 1 + i;
            int xx = x0 + 2;
            attron(A_BOLD); mvaddstr(yy, xx, rows[i].first.c_str()); attroff(A_BOLD);
            // Columns from the value's start to the space before the border.
            int avail = (x0 + panel_w - 2) - (xx + w_l + 2);
            std::string v = rows[i].second;
            if ((int)display_width(v) > avail && avail > 3)
                v = truncate(v, avail);
            mvaddstr(yy, xx + w_l + 2, v.c_str());
        }
        std::string bot = std::string(BOX_BL);
        for (int i = 0; i < panel_w - 2; ++i) bot += BOX_HLINE;
        bot += BOX_BR;
        nc_str(y0 + panel_h - 1, x0, bot, A_BOLD);
    }

    // ── Column show/hide picker ─────────────────────────────────────────────
    void draw_col_picker() {
        if (tab_->col_visible.empty()) return;
        int n = (int)tab_->col_visible.size();
        int w_name = 0;
        for (int i = 0; i < n; ++i)
            w_name = std::max(w_name, (int)display_width(tab_->col_names[i]));
        const std::string title = " show / hide columns ";
        int inner = std::max(4 + w_name, (int)display_width(title));
        int panel_w = inner + 4;
        int visible_lines = std::min(n + 1, scr_r_ - 4);   // +1 for footer hint
        int panel_h = visible_lines + 2;
        if (panel_w > scr_c_) panel_w = scr_c_;
        if (panel_h > scr_r_) panel_h = scr_r_;
        int y0 = std::max(0, (scr_r_ - panel_h) / 2);
        int x0 = std::max(0, (scr_c_ - panel_w) / 2);

        // Borders
        {
            int title_w = (int)display_width(title);
            int rest = std::max(0, panel_w - 2 - title_w);
            int pad_l = rest / 2;
            int pad_r = rest - pad_l;
            std::string top = BOX_TL;
            for (int i = 0; i < pad_l; ++i) top += BOX_HLINE;
            top += title;
            for (int i = 0; i < pad_r; ++i) top += BOX_HLINE;
            top += BOX_TR;
            nc_str(y0, x0, top, A_BOLD);
        }
        for (int i = 1; i < panel_h - 1; ++i) {
            mvaddstr(y0 + i, x0, BOX_VLINE);
            mvhline(y0 + i, x0 + 1, ' ', panel_w - 2);
            mvaddstr(y0 + i, x0 + panel_w - 1, BOX_VLINE);
        }

        // Scroll the list so the cursor stays visible.
        int rows_visible = panel_h - 3;  // 1 top + 1 bottom border + 1 footer line
        int scroll = 0;
        if (col_picker_cursor_ >= rows_visible)
            scroll = col_picker_cursor_ - rows_visible + 1;
        if (col_picker_cursor_ < scroll) scroll = col_picker_cursor_;

        for (int i = 0; i < rows_visible; ++i) {
            int idx = i + scroll;
            if (idx >= n) break;
            int yy = y0 + 1 + i;
            int xx = x0 + 2;
            std::string line = (tab_->col_visible[idx] ? "[x] " : "[ ] ") + tab_->col_names[idx];
            if ((int)display_width(line) > panel_w - 4)
                line.resize(panel_w - 4);
            attr_t a = (idx == col_picker_cursor_) ? (attr_t)(A_BOLD | A_REVERSE) : A_NORMAL;
            mvaddstr(yy, xx, "");
            attron(a);
            mvaddstr(yy, xx, line.c_str());
            attroff(a);
        }
        // Footer hint
        int yy = y0 + panel_h - 2;
        std::string hint = " j/k:move  space:toggle  c/Esc:close ";
        if ((int)display_width(hint) > panel_w - 4)
            hint.resize(panel_w - 4);
        nc_str(yy, x0 + 2, hint, A_DIM);

        std::string bot = std::string(BOX_BL);
        for (int i = 0; i < panel_w - 2; ++i) bot += BOX_HLINE;
        bot += BOX_BR;
        nc_str(y0 + panel_h - 1, x0, bot, A_BOLD);
    }

    // ── Theme picker (`T`) ──────────────────────────────────────────────────
    //
    // Centered overlay listing every built-in theme. `[*]` marks the
    // currently-active theme, the cursor row is highlighted with
    // reverse video. Enter applies and saves (XDG config); Esc closes
    // without changing.
    void draw_theme_picker() {
        int w_name = 0;
        for (int i = 0; i < kNumThemes; ++i)
            w_name = std::max(w_name, (int)display_width(kAllThemes[i]->name));
        const std::string title = " choose a theme ";
        int inner = std::max(4 + w_name, (int)display_width(title));
        int panel_w = inner + 4;
        int panel_h = kNumThemes + 4;       // top + rows + footer + bottom + 1 pad
        if (panel_w > scr_c_) panel_w = scr_c_;
        if (panel_h > scr_r_) panel_h = scr_r_;
        int y0 = std::max(0, (scr_r_ - panel_h) / 2);
        int x0 = std::max(0, (scr_c_ - panel_w) / 2);

        // Top border with centered title.
        {
            int title_w = (int)display_width(title);
            int rest = std::max(0, panel_w - 2 - title_w);
            int pad_l = rest / 2;
            int pad_r = rest - pad_l;
            std::string top = BOX_TL;
            for (int i = 0; i < pad_l; ++i) top += BOX_HLINE;
            top += title;
            for (int i = 0; i < pad_r; ++i) top += BOX_HLINE;
            top += BOX_TR;
            nc_str(y0, x0, top, A_BOLD);
        }
        for (int i = 1; i < panel_h - 1; ++i) {
            mvaddstr(y0 + i, x0, BOX_VLINE);
            mvhline(y0 + i, x0 + 1, ' ', panel_w - 2);
            mvaddstr(y0 + i, x0 + panel_w - 1, BOX_VLINE);
        }

        for (int i = 0; i < kNumThemes; ++i) {
            int yy = y0 + 1 + i;
            int xx = x0 + 2;
            const bool active = (kAllThemes[i] == g_theme);
            std::string line = (active ? "[*] " : "[ ] ") + std::string(kAllThemes[i]->name);
            if ((int)display_width(line) > panel_w - 4)
                line.resize(panel_w - 4);
            attr_t a = (i == theme_picker_cursor_) ? (attr_t)(A_BOLD | A_REVERSE) : A_NORMAL;
            attron(a);
            mvaddstr(yy, xx, line.c_str());
            attroff(a);
        }
        int yy = y0 + panel_h - 2;
        std::string hint = " j/k:move  Enter:select+save  T/Esc:close ";
        if ((int)display_width(hint) > panel_w - 4)
            hint.resize(panel_w - 4);
        nc_str(yy, x0 + 2, hint, A_DIM);

        std::string bot = std::string(BOX_BL);
        for (int i = 0; i < panel_w - 2; ++i) bot += BOX_HLINE;
        bot += BOX_BR;
        nc_str(y0 + panel_h - 1, x0, bot, A_BOLD);
    }

    // Apply the theme at kAllThemes[idx], re-init ncurses color pairs,
    // and persist the choice to ~/.config/vv/config. The next draw()
    // re-paints automatically.
    void apply_theme(int idx) {
        if (idx < 0 || idx >= kNumThemes) return;
        g_theme = themed(kAllThemes[idx]);
        // Wipe any RGB pairs allocated dynamically for BED itemRgb — those
        // were sized to fit between the static pairs and the zebra range,
        // which both shift on theme change.
        rgb_pair_.clear();
        zebra_enabled_ = false;
        setup_colors();
        bool saved = save_user_setting("theme", g_theme->name);
        copy_status_ = std::string("theme: ") + g_theme->name +
                       (saved ? "" : "  (couldn't save)");
        // Force a full repaint so already-drawn cells pick up the new palette.
        clearok(stdscr, TRUE);
    }

    // Put tab `i` on screen; its columns are set up the first time.
    void activate(int i) {
        active_tab_ = i;
        tab_ = tabs_[(size_t)i].get();
        src_ = tab_->source.get();
        if (!tab_->initialised) setup_for_active_source();
    }

public:
    // Return ownership of tab 0's source to the caller. Used by main() to
    // reclaim it if the TUI failed to start so the non-interactive
    // fall-through paths can still render the table.
    std::unique_ptr<TabularSource> take_first_source() {
        if (tabs_.empty()) return {};
        return std::move(tabs_[0]->source);
    }
private:

    // Cycle to the next (delta=+1) or previous (delta=-1) tab. Closes any
    // open overlay first so the new tab starts in a clean view.
    void switch_tab(int delta) {
        if (tabs_.size() <= 1) return;
        // Close transient overlays — they were positioned for the old tab.
        help_open_ = stats_open_ = col_picker_open_ = theme_picker_open_ = false;
        freq_open_ = false;
        detail_row_ = -1;
        copy_status_.clear();
        cmd_mode_ = CmdMode::None; cmd_input_.clear(); cmd_err_.clear();
        filter_mode_ = FilterMode::None; filter_input_.clear(); filter_err_.clear();

        activate((active_tab_ + delta + (int)tabs_.size()) % (int)tabs_.size());
    }

    // Execute a `:`-prefixed command (without the leading colon). Returns
    // true on quit, false otherwise. Sets cmd_err_ on a parse failure so
    // the input bar can keep the bad text visible for the user to edit.
    // Step the slice axis of a 3-D+ source (NPZ today). Returns true if
    // the underlying table was rebuilt — caller drops cached chunks and
    // resets the viewport so the user sees the new slice from the top.
    bool apply_slice_change(int delta, bool absolute, int64_t target) {
        if (!src_->change_slice(delta, absolute, target)) return false;
        // Source's underlying arrow::Table has been swapped. Re-derive
        // per-tab metadata and drop caches so the next draw reads from
        // the new slice.
        tab_->cache.clear(); tab_->lru.clear();
        tab_->sort_order.clear(); tab_->sort_col = -1; tab_->sort_desc = false;
        tab_->order_materialized                             = false;
        src_->set_retain_all(false);
        tab_->filter_active = false; tab_->filter_expr_str.clear(); tab_->filter_total = 0;
        tab_->top_row = 0; tab_->left_col = 0;
        tab_->cur_row = 0; tab_->cur_col = 0;
        tab_->search_row = -1;
        setup_for_active_source();
        return true;
    }

    // The filter, sort and shown columns of the active tab as options on
    // src_. `note` names a part of the view that is left out.
    void live_view(Config* e, std::string* note) const {
        const TabState& t = *tab_;
        e->filter_expr = t.filter_active ? t.filter_expr_str : std::string();
        e->sort_col.clear();
        e->sort_then.clear();
        e->sort_desc = false;
        const auto sch = src_->schema();
        // By position where a name is not enough (field_term).
        if (t.sort_col >= 0) {
            const size_t v = (size_t)t.sort_col;
            const int sc = v < t.virt_src_col.size() && t.virt_info_key[v].empty() ? t.virt_src_col[v] : -1;
            if (sc >= 0 && sc < sch->num_fields()) e->sort_col = field_term(*sch, sc);
            e->sort_desc = t.sort_desc;
            if (e->sort_col.empty()) *note = "the sort by an INFO key is left out";
        }
        // The shown columns in their on-screen order (moved with < / >);
        // --select is written unless they are the file's columns in its order.
        std::vector<int> shown;
        for (size_t v = 0; v < t.col_visible.size() && v < t.virt_src_col.size(); ++v) {
            // An INFO key's column stands for the INFO column.
            const int sc = t.virt_src_col[v];
            if (t.col_visible[v] && sc >= 0 && sc < sch->num_fields() &&
                std::find(shown.begin(), shown.end(), sc) == shown.end())
                shown.push_back(sc);
        }
        const auto hidden_v = src_->hidden_for_display();
        std::vector<int> full;
        for (int sc = 0; sc < sch->num_fields(); ++sc)
            if (std::find(hidden_v.begin(), hidden_v.end(), sch->field(sc)->name()) == hidden_v.end())
                full.push_back(sc);
        e->select_cols.clear();
        if (shown != full)
            for (int sc : shown) e->select_cols += (e->select_cols.empty() ? "" : ",") + field_term(*sch, sc);
    }

    // The active tab's view as a Config: its file (and tab, for a sheet or
    // table of a file of several), the committed filter, the sort and the
    // shown columns. "" or why it cannot be (a stream read once); `note`
    // names a part of the view that is left out.
    std::string view_config(Config* out, std::string* note) const {
        const TabState& t = *tab_;
        if (t.path.empty() || t.path == "-" || path_is_pipe(t.path))
            return "standard input was read once; save it to a file first";
        Config e = t.made ? *t.made : base_cfg_;
        e.path  = t.path;
        e.paths = {t.path};
        // main applied --regions-file and --slop to the region already.
        e.regions_file.clear();
        e.slop = 0;
        e.coords_one_based = false;
        if (t.has_region) e.region = t.region;
        if (!t.made) {
            e.distinct = e.tail_rows_set = false;
            e.sample_n = e.tail_rows = 0;
            e.slice = src_->has_slices() ? src_->slice() : -1;
            e.tab.clear();
            // Named unless it is the file's first tab: a later one on screen,
            // or the one --tab opened.
            bool named = !base_cfg_.tab.empty() && t.path == base_cfg_.path;
            for (int i = 0; i < active_tab_ && !named; ++i) named = tabs_[(size_t)i]->path == t.path;
            if (named) e.tab = t.label;
            live_view(&e, note);
        } else {
            // The options its rows were built with, then the view of them.
            const Config& m = *t.made;
            if (t.filter_active && (m.sample_n > 0 || m.tail_rows > 0))
                return std::string("a filter on the rows of ") + (m.sample_n > 0 ? "--sample" : "--tail") +
                       " has no vv command; :w writes them";
            live_view(&e, note);
            e.filter_expr = filter_both(m.filter_expr, e.filter_expr);
            // Rows built sorted keep that order among the ties of a sort here.
            std::vector<Config::SortKey> keys;
            if (!e.sort_col.empty()) keys.push_back({e.sort_col, e.sort_desc});
            if (!m.sort_col.empty()) keys.push_back({m.sort_col, m.sort_desc});
            keys.insert(keys.end(), m.sort_then.begin(), m.sort_then.end());
            if (!keys.empty()) {
                e.sort_col  = keys[0].col;
                e.sort_desc = keys[0].desc;
                e.sort_then.assign(keys.begin() + 1, keys.end());
            }
            // --distinct compares the columns of --select: fewer of them would
            // keep other rows.
            if (m.distinct) {
                const bool hidden = std::find(t.col_visible.begin(), t.col_visible.end(), false) != t.col_visible.end();
                if (hidden) *note = "with the hidden columns, which --distinct compared";
                if (hidden || e.select_cols.empty()) e.select_cols = m.select_cols;
            }
        }
        *out = std::move(e);
        return "";
    }

    bool execute_cmd(const std::string& raw) {
        std::string c = raw;
        strip_ws_inplace(c);
        if (c.empty()) return false;

        if (c == "q" || c == "quit") return true;

        // region R — open the tab's file again for region R, in the
        // convention -r took (UCSC, or NCBI after --coords NCBI); `:region`
        // alone shows the whole file. The view starts afresh; on an error
        // the tab stays as it was.
        if (c == "region" || c.rfind("region ", 0) == 0 || c.rfind("region\t", 0) == 0) {
            std::string r = c.size() > 7 ? c.substr(7) : std::string();
            strip_ws_inplace(r);
            const TabState& t = *tab_;
            if (t.path.empty() || t.path == "-" || path_is_pipe(t.path)) {
                cmd_err_ = "standard input was read once; :region needs a file";
                return false;
            }
            for (size_t i = 0; i < tabs_.size(); ++i)
                if ((int)i != active_tab_ && tabs_[i]->path == t.path) {
                    cmd_err_ = "a file of several tabs keeps the region it was opened with";
                    return false;
                }
            Config e = base_cfg_;
            e.path = t.path;
            e.paths = {t.path};
            e.region = r;
            e.regions_file.clear();
            e.slop = 0;
            e.coords_one_based = base_cfg_.coords_ncbi_given;
            e.tab.clear();
            e.filter_expr.clear();
            e.sort_col.clear();
            e.select_cols.clear();
            if (auto err = apply_region_modifiers(e); !err.empty()) { cmd_err_ = err; return false; }
            std::unique_ptr<TabularSource> ns;
            std::string err;
            {
                TuiReading reading;
                err = open_source(e.path, e, &ns);
            }
            if (!err.empty() || !ns) {
                cmd_err_ = shorten_reader_error(err.empty() ? "cannot open the file" : err);
                return false;
            }
            if (!r.empty() && !ns->region_applied()) {
                cmd_err_ = "this format has no region index";
                return false;
            }
            auto fresh = std::make_unique<TabState>();
            fresh->path   = t.path;
            fresh->label  = ns->tab_label();
            fresh->source = std::move(ns);
            fresh->region = e.region;
            fresh->has_region = true;
            tabs_[(size_t)active_tab_] = std::move(fresh);   // `t` is gone
            detail_row_ = -1;
            activate(active_tab_);
            const int64_t n = src_->total_rows();
            copy_status_ = (r.empty() ? std::string("whole file")
                            : "region " + r + (base_cfg_.coords_ncbi_given ? " (NCBI)" : "")) +
                           (n >= 0 ? ": " + digits_with_sep(std::to_string(n)) + " rows" : std::string());
            if (const std::string note = take_region_note(e.path); !note.empty()) copy_status_ += "; " + note;
            return false;
        }

        // w FILE / w! FILE — write the view (filter, sort, shown columns) to
        // FILE, its format from the extension, as vvg's Export does.
        if (c.rfind("w ", 0) == 0 || c.rfind("w! ", 0) == 0 || c == "w" || c == "w!") {
            const bool force = c.size() > 1 && c[1] == '!';
            std::string out = c.substr(std::min(c.size(), (size_t)(force ? 2 : 1)));
            strip_ws_inplace(out);
            ExportFormat fmt;
            if (out.empty() || !export_format_for_path(out, &fmt)) {
                cmd_err_ = "usage: :w FILE.parquet | .arrow | .tsv | .csv | .json | .ndjson";
                return false;
            }
            std::error_code ec;
            if (!force && std::filesystem::exists(out, ec)) {
                cmd_err_ = "'" + out + "' exists; :w! " + out + " replaces it";
                return false;
            }
            Config e;
            std::string note;
            std::unique_ptr<TabularSource> rows;
            if (const auto* mem = tab_->made ? dynamic_cast<const MemoryTableSource*>(src_) : nullptr) {
                // Rows built before the viewer opened: written from memory.
                Config as;
                if (view_config(&as, &note).empty()) fill_provenance(as);
                live_view(&e, &note);
                e.path = tab_->path;
                e.provenance = std::move(as.provenance);
                rows = std::make_unique<MemoryTableSource>(*mem);
            } else if (auto err = view_config(&e, &note); !err.empty()) { cmd_err_ = err; return false; }
            mvprintw(scr_r_ - 1, 0, " Writing %s… ", out.c_str());
            clrtoeol(); refresh();
            ExportProgress prog;
            std::string err;
            {
                TuiReading reading;
                err = export_view(e, out, fmt, &prog, std::move(rows));
            }
            if (!err.empty()) {
                cmd_err_ = err;
                return false;
            }
            copy_status_ = "wrote " + std::to_string((long long)prog.rows.load()) + " rows to " + out +
                           (note.empty() ? "" : " (" + note + ")");
            return false;
        }

        // slice N — jump to a specific slice index in NPZ 3-D+ arrays.
        if (c.rfind("slice ", 0) == 0 || c.rfind("slice\t", 0) == 0) {
            std::string arg = c.substr(6);
            strip_ws_inplace(arg);
            try {
                int64_t n = std::stoll(arg);
                if (!src_->has_slices())
                    cmd_err_ = "no slice axis here";
                else if (n < 0 || n >= src_->slice_count())
                    cmd_err_ = "slices 0 to " + std::to_string(src_->slice_count() - 1);
                else
                    apply_slice_change(0, /*absolute=*/true, n);
            } catch (...) {
                cmd_err_ = "bad slice index: " + arg;
            }
            return false;
        }

        // theme NAME — text equivalent of the `T` overlay.
        if (c.rfind("theme ", 0) == 0 || c.rfind("theme\t", 0) == 0) {
            std::string name = c.substr(6);
            strip_ws_inplace(name);
            for (int i = 0; i < kNumThemes; ++i) {
                if (name == kAllThemes[i]->name) { apply_theme(i); return false; }
            }
            if (name == "solarized") {
                for (int i = 0; i < kNumThemes; ++i)
                    if (kAllThemes[i] == &kThemeSolarizedDark) {
                        apply_theme(i); return false;
                    }
            }
            cmd_err_ = "unknown theme: " + name;
            return false;
        }

        // Pure number → jump to that row (matches the row-index column).
        if (c.find_first_not_of("0123456789") == std::string::npos) {
            try {
                int64_t r = std::stoll(c);
                int64_t tr = total_rows();
                if (tab_->order_materialized) {
                    // The row shown under this number: a sort moved it, a
                    // filter may hide it.
                    const auto& order = tab_->sort_order;
                    const int64_t srow = tab_->text_view ? r - 1 : r;
                    const auto at = std::find(order.begin(), order.end(), srow);
                    if (at == order.end()) {
                        cmd_err_ = "row " + c + (tab_->filter_active ? " is hidden by the filter, or past the last row"
                                                                     : " is past the last row");
                        return false;
                    }
                    r = at - order.begin();
                }
                if (tr >= 0 && r >= tr) r = tr - 1;
                if (r < 0) r = 0;
                int dl = data_lines();
                int64_t mt = (tr >= 0) ? std::max<int64_t>(0, tr - dl) : r;
                tab_->top_row     = std::min(r, mt);
                tab_->cur_row     = r;   // the cursor, or the next draw scrolls back to it
                tab_->search_row  = -1;
                copy_status_.clear();
            } catch (...) {
                cmd_err_ = "bad row number: " + c;
            }
            return false;
        }

        cmd_err_ = "unknown command: :" + c;
        return false;
    }

    // G and a backward search that wraps need the last source row. Other
    // full-file operations consume chunks incrementally via ensure_source_chunk.
    void drain_to_eof() {
        if (src_->random_access()) return;
        while (ensure_source_chunk(src_->num_chunks())) {
            mvprintw(scr_r_ - 1, 0, " Loading to end of file… chunk %d ", src_->num_chunks());
            clrtoeol();
            refresh();
        }
    }

    // Call at the head of every operation that re-reads the whole file
    // (search / sort / filter / column stats), right after retention has been
    // pinned. Forward-only streaming sources keep only
    // a bounded trailing window of decoded batches, so if any batch was
    // released before we pinned, those rows are gone and the pass cannot see
    // them. That used to produce a confidently wrong answer with no marker —
    // evicted_any() existed for exactly this and had no callers.
    void note_full_pass() {
        if (src_->evicted_any()) tab_->partial_pass = true;
    }

    // ── Rebuild display→source mapping (sort + filter) ──────────────────────
    //
    // Combines the two view-of-the-data features into one full-file pass:
    //   • If filter is active, each row is run through filter_fx; only
    //     matching rows are kept.
    //   • If sort is active, kept rows are sorted by the chosen column
    //     (stable_sort_positions, as --sort).
    //
    // The result is stored in sort_order, whose presence flips
    // total_rows(), search wrap-around, and the source_row() indirection
    // used by every read path. order_materialized distinguishes no matches
    // from identity (display row N = source row N).
    // The first row again, after the sort or the filter changed: the cursor's
    // display row now holds another record.
    void to_first_row() {
        tab_->top_row = tab_->cur_row = 0;
        tab_->search_row = -1;
    }

    void rebuild_display_order() {
        tab_->sort_order.clear();
        tab_->filter_total = 0;
        tab_->order_materialized = tab_->sort_col >= 0 || tab_->filter_active;
        if (!tab_->order_materialized) {
            src_->set_retain_all(false);
            return;
        }
        PassRetention retention(*this);

        // Resolve sort column (if any).
        int  sc = -1;
        std::string info_key;
        std::vector<int> need;
        if (tab_->sort_col >= 0 && tab_->sort_col < (int)tab_->virt_src_col.size()) {
            sc = tab_->virt_src_col[tab_->sort_col];
            if (sc >= 0) {
                info_key = tab_->virt_info_key[tab_->sort_col];
                need.push_back(sc);
            } else {
                tab_->sort_col = -1;
            }
        }
        // Add the filter's referenced columns to the read projection.
        std::vector<int> filt_cols;
        if (tab_->filter_active) {
            filt_cols = union_with_filter({}, tab_->filter_fx);
            for (int fc : filt_cols)
                if (std::find(need.begin(), need.end(), fc) == need.end())
                    need.push_back(fc);
        }

        // Predicate: row matches the active filter, or always true when off.
        auto eval_row = [&](const arrow::Table& tbl, int64_t r) -> bool {
            if (!tab_->filter_active) return true;
            for (const auto& clause : tab_->filter_fx.groups) {
                bool all = true;
                for (const auto& a : clause)
                    if (!eval_atom(tbl, r, a, need)) { all = false; break; }
                if (all) return true;
            }
            return false;
        };

        arrow::ArrayVector    key;        // the sort column's chunks
        std::vector<int64_t>  key_row;    // the source row of each position in them
        std::vector<int64_t>  rows;       // the rows kept: positions in `key`, or source rows
        arrow::StringBuilder  info;       // the sort key of an expanded INFO column

        const char* what = (tab_->sort_col >= 0 && tab_->filter_active) ? "Filter+sort"
                         : (tab_->sort_col >= 0)                   ? "Sorting"
                                                              : "Filtering";
        for (int c = 0; ensure_source_chunk(c); ++c) {
            mvprintw(scr_r_ - 1, 0, " %s… chunk %d ", what, c + 1);
            clrtoeol(); refresh();
            if (tab_->filter_active && !chunk_may_match(*src_, c, tab_->filter_fx)) continue;   // bounds rule it out
            std::shared_ptr<arrow::Table> tbl;
            if (!read_pass_chunk(c, need, &tbl)) continue;
            auto meta = src_->chunk_meta(c);
            // Locate the sort column within the projected table.
            int p_sort = -1;
            if (sc >= 0) {
                for (size_t k = 0; k < need.size(); ++k)
                    if (need[k] == sc) { p_sort = (int)k; break; }
            }
            const int64_t n = tbl->num_rows(), base = (int64_t)key_row.size();
            if (tab_->sort_col >= 0) {
                for (const auto& ch : tbl->column(p_sort)->chunks()) {
                    if (info_key.empty()) { key.push_back(ch); continue; }
                    for (int64_t r = 0; r < ch->length(); ++r) {
                        const std::string* found = nullptr;
                        std::string value;
                        if (!ch->IsNull(r))
                            for (auto& kv : parse_kv_list(cell_to_string(*ch, r)))
                                if (kv.first == info_key) {
                                    value = kv.second.empty() ? "true" : kv.second;
                                    found = &value;
                                    break;
                                }
                        (void)(found ? info.Append(value) : info.AppendNull());
                    }
                }
                for (int64_t r = 0; r < n; ++r) key_row.push_back(meta.first_row + r);
            }
            for (int64_t r = 0; r < n; ++r)
                if (eval_row(*tbl, r)) rows.push_back(tab_->sort_col >= 0 ? base + r : meta.first_row + r);
        }

        if (tab_->sort_col >= 0) {
            tui_poll_signals();
            TuiReading reading;
            if (!info_key.empty()) {
                std::shared_ptr<arrow::Array> a;
                if (info.Finish(&a).ok()) key.push_back(std::move(a));
            }
            stable_sort_positions(key, tab_->sort_desc, rows);
            for (int64_t& r : rows) r = key_row[(size_t)r];
        }
        tab_->sort_order = std::move(rows);
        tab_->filter_total = (int64_t)tab_->sort_order.size();
        tui_poll_signals();
    }

    void draw_help_overlay() {
        struct Row { const char* keys; const char* desc; };
        static const Row rows[] = {
            {"q  Esc",       "quit  (Esc clears search / closes overlays)"},
            {"↑↓  j k",      "move the cell cursor one row"},
            {"PgUp PgDn  ␣ b","move the cell cursor one page"},
            {"^D  ^U",        "half a page down / up"},
            {"N then j k h l","a count repeats a move: 12j, 5l, 3␣; 100G goes to row 100"},
            {"g  G  Home End","first / last row"},
            {"←→  h l",      "move the cell cursor one column"},
            {",  .",          "narrow / widen the cursor's column"},
            {"z  Z",          "freeze the first column / the columns through the cursor"},
            {"<  >",          "move the cursor's column left / right"},
            {"N%",            "go to N percent of the rows (50% = half way)"},
            {"*",             "search the cursor's value (the whole cell); n / N repeat"},
            {"/  ?",          "search forward / backward (regex, icase; matrix: genes, row labels)"},
            {"n  N",          "next / previous match (direction-aware)"},
            {"S",             "per-column stats (count/min/max/mean/distinct)"},
            {"F",             "value counts of the cursor's column; Enter filters to one"},
            {"s",             "sort by the cursor's column (toggle asc/desc; u to clear)"},
            {"&",             "live filter: hide non-matching rows; empty input clears"},
            {"c",             "show / hide columns (overlay)"},
            {"w",             "wrap long cells onto up to 8 lines (lists at their elements)"},
            {"y",             "copy the cursor's cell to the clipboard (OSC52)"},
            {"Y",             "copy the vv command that reproduces this view"},
            {"T",             "pick a color theme (saved to ~/.config/vv/config)"},
            {"t",             "JSON: the tree view of the file (t there comes back)"},
            {":",             "command line: :N (jump), :q, :theme NAME, :slice N,"},
            {"",              "  :w FILE (write the view; :w! replaces), :region R (re-query)"},
            {"m{a-z}  '{a-z}","mark the cursor's row / jump to a mark ('' jumps back)"},
            {"in / & : bars", "←→ ^B ^F  Home End ^A ^E  Del ^D  ^U ^K ^W (word); UTF-8"},
            {"",              "↑ ↓ earlier / later lines entered in that bar"},
            {"Tab  Shift-Tab","next / previous tab (with multiple files)"},
            {"[  ]",          "step slice axis (NPZ 3-D+ arrays only)"},
            {"Enter",         "open detail pane for the cursor's row (J / K: next / previous row)"},
            {"mouse wheel",   "scroll rows"},
            {"mouse click",   "header → sort by column; cell → move the cursor there"},
            {"mouse 2-click", "row → open detail pane"},
            {"Shift+drag",    "select text for OS clipboard (terminal-side)"},
            {"H  F1",         "toggle this help"},
        };
        const int n = (int)(sizeof(rows) / sizeof(rows[0]));
        // Compute panel size.
        int w_keys = 0, w_desc = 0;
        for (auto& r : rows) {
            w_keys = std::max(w_keys, (int)display_width(r.keys));
            w_desc = std::max(w_desc, (int)display_width(r.desc));
        }
        const std::string title = " vv — keys ";
        int inner = std::max(w_keys + 2 + w_desc, (int)display_width(title));
        int panel_w = inner + 4;        // 2-space pad on each side
        int panel_h = n + 4;            // top border + title + sep + rows + bottom
        if (panel_w > scr_c_)  panel_w = scr_c_;
        if (panel_h > scr_r_)  panel_h = scr_r_;
        int y0 = std::max(0, (scr_r_ - panel_h) / 2);
        int x0 = std::max(0, (scr_c_ - panel_w) / 2);

        auto hbar = [&](const char* l, const char* m, const char* r,
                        int n_inner) {
            std::string s = l;
            for (int i = 0; i < n_inner; ++i) s += BOX_HLINE;
            s += r;
            return s;
        };

        // Top border with embedded title.
        {
            int title_w = (int)display_width(title);
            int rest = std::max(0, panel_w - 2 - title_w);
            int pad_l = rest / 2;
            int pad_r = rest - pad_l;
            std::string top = BOX_TL;
            for (int i = 0; i < pad_l; ++i) top += BOX_HLINE;
            top += title;
            for (int i = 0; i < pad_r; ++i) top += BOX_HLINE;
            top += BOX_TR;
            attron(A_BOLD);
            mvaddstr(y0, x0, top.c_str());
            attroff(A_BOLD);
        }
        // Body lines: paint inner area with spaces, then add side borders.
        for (int i = 1; i < panel_h - 1; ++i) {
            mvaddstr(y0 + i, x0, BOX_VLINE);
            mvhline(y0 + i, x0 + 1, ' ', panel_w - 2);
            mvaddstr(y0 + i, x0 + panel_w - 1, BOX_VLINE);
        }
        // Rows.
        for (int i = 0; i < n && i + 1 < panel_h - 1; ++i) {
            int yy = y0 + 1 + i;
            int xx = x0 + 2;
            attron(A_BOLD);
            mvaddstr(yy, xx, rows[i].keys);
            attroff(A_BOLD);
            mvaddstr(yy, xx + w_keys + 2, rows[i].desc);
        }
        // Footer hint inside the bottom border.
        std::string bottom = hbar(BOX_BL, "", BOX_BR, panel_w - 2);
        mvaddstr(y0 + panel_h - 1, x0, bottom.c_str());
    }

    void draw_detail_pane() {
        if (detail_row_ < 0) return;
        // A tab past kRowWindowCols columns reads only the columns on screen:
        // the scroll offset counts columns, and the pane lists the columns
        // from it down (a 62,710-gene row is not read whole per frame).
        const bool wide = tab_->num_cols > kRowWindowCols;
        int wlo = 0, whi = tab_->num_cols;
        if (wide) {
            detail_scroll_ = std::clamp(detail_scroll_, 0, std::max(0, tab_->num_cols - 1));
            wlo = detail_scroll_;
            whi = std::min(tab_->num_cols, wlo + std::max(1, scr_r_ - 5));
        }
        auto vals = load_row_range(detail_row_, wlo, whi);
        auto lines = build_detail_lines(vals, wlo, whi);

        // Compute widths
        int label_w = 0, val_w = 0;
        for (auto& [l, v] : lines) {
            label_w = std::max(label_w, (int)display_width(l));
            val_w   = std::max(val_w,   (int)display_width(v));
        }
        int max_inner_w = scr_c_ - 4;                  // leave 2-char margin each side
        int inner_w     = std::min(max_inner_w, label_w + 2 + val_w);
        if (inner_w < 20) inner_w = std::min(max_inner_w, 20);
        // A value wider than the pane wraps onto continuation lines (under
        // the value, label blank), at a space where there is one, so every
        // value can be read whole.
        std::vector<bool> cont(lines.size(), false);
        {
            const int avail_v = std::max(1, inner_w - label_w - 2);
            std::vector<std::pair<std::string, std::string>> wrapped;
            std::vector<bool> wcont;
            for (auto& [l, v] : lines) {
                if ((int)display_width(v) <= avail_v) {
                    wrapped.emplace_back(l, v); wcont.push_back(false); continue;
                }
                std::string rest = v;
                bool first = true;
                while (!rest.empty()) {
                    size_t cut = utf8_prefix_for_width(rest, avail_v);
                    if (cut < rest.size()) {
                        size_t sp = rest.rfind(' ', cut);
                        if (sp != std::string::npos && sp > cut / 2) cut = sp + 1;
                    }
                    if (cut == 0) cut = 1;
                    std::string piece = rest.substr(0, cut);
                    while (!piece.empty() && piece.back() == ' ') piece.pop_back();
                    // A continuation keeps the label (for the sub-entry
                    // attribute below) but does not print it.
                    wrapped.emplace_back(l, piece);
                    wcont.push_back(!first);
                    first = false;
                    rest.erase(0, cut);
                    while (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
                }
            }
            lines = std::move(wrapped);
            cont  = std::move(wcont);
        }
        int pane_w = inner_w + 4;                      // +4: " | " + content + " | "
        int max_inner_h = scr_r_ - 4;
        int inner_h     = wide ? max_inner_h
                               : std::min((int)lines.size() + 1, max_inner_h);  // +1 for footer hint
        int pane_h      = inner_h + 2;                 // +2 for top/bottom border
        int y0 = (scr_r_ - pane_h) / 2;
        int x0 = (scr_c_ - pane_w) / 2;
        if (y0 < 0) y0 = 0;
        if (x0 < 0) x0 = 0;

        // Clamp scroll
        int visible_rows = inner_h - 1;  // -1 for footer hint line
        int scroll       = 0;            // lines skipped (a wide pane starts at its first column)
        if (!wide) {
            int max_scroll = std::max(0, (int)lines.size() - visible_rows);
            if (detail_scroll_ > max_scroll) detail_scroll_ = max_scroll;
            if (detail_scroll_ < 0) detail_scroll_ = 0;
            scroll = detail_scroll_;
        }

        // Borders (rounded, Unicode box-drawing)
        std::string title = " Row " + row_number(source_row(detail_row_)) + " ";
        if (wide)
            title += "\xc2\xb7 columns " + digits_with_sep(std::to_string(wlo + 1)) + "\xe2\x80\x93" +
                     digits_with_sep(std::to_string(whi)) + " of " + digits_with_sep(std::to_string(tab_->num_cols)) + " ";
        int title_cols = (int)display_width(title);
        int title_pad  = std::max(0, inner_w - title_cols);
        // Layout: ╭ ── title ─*pad ╮   (total = 1 + 2 + title + pad + 1 = pane_w)
        std::string top_border = std::string(BOX_TL)
                                 + repeat_utf8(BOX_HLINE, 2)
                                 + title
                                 + repeat_utf8(BOX_HLINE, title_pad)
                                 + BOX_TR;
        nc_str(y0, x0, top_border, A_BOLD);

        for (int r = 0; r < inner_h; ++r) {
            int sy = y0 + 1 + r;
            std::string line = std::string(BOX_VLINE) + " ";
            int idx = r + scroll;
            if (r == inner_h - 1) {
                // Footer hint line
                std::string hint = " [j/k]:scroll  [Esc/Enter]:close ";
                if ((int)hint.size() > inner_w) hint.resize(inner_w);
                line += hint + std::string(inner_w - (int)hint.size(), ' ');
            } else if (idx < (int)lines.size()) {
                const auto& [l, v] = lines[idx];
                // Fit label
                std::string L = cont[idx] ? std::string() : l;
                if ((int)display_width(L) > label_w) L.resize(utf8_prefix_for_width(L, label_w));
                L += std::string(std::max(0, label_w - (int)display_width(L)), ' ');
                std::string V = v;
                int avail_v = inner_w - label_w - 2;  // "label: value"
                if (avail_v < 1) avail_v = 1;
                if ((int)display_width(V) > avail_v) V.resize(utf8_prefix_for_width(V, avail_v));
                V += std::string(std::max(0, avail_v - (int)display_width(V)), ' ');
                line += L + (cont[idx] ? "  " : ": ") + V;
            } else {
                line += std::string(inner_w, ' ');
            }
            line += std::string(" ") + BOX_VLINE;
            // Highlight sub-entries (labels starting with two spaces) dimly
            bool is_sub = idx < (int)lines.size() && !lines[idx].first.empty() &&
                          lines[idx].first[0] == ' ';
            nc_str(sy, x0, line, (r == inner_h - 1) ? A_DIM :
                                 (is_sub ? A_NORMAL : A_BOLD));
            // The frame keeps the weight of its top and bottom edges on
            // every row, whatever attribute the row's text has.
            nc_str(sy, x0, BOX_VLINE, A_BOLD);
            nc_str(sy, x0 + pane_w - 1, BOX_VLINE, A_BOLD);
        }
        std::string bot_border = std::string(BOX_BL)
                                 + repeat_utf8(BOX_HLINE, pane_w - 2)
                                 + BOX_BR;
        nc_str(y0 + pane_h - 1, x0, bot_border, A_BOLD);
    }

    void draw() {
        getmaxyx(stdscr, scr_r_, scr_c_);
        erase();
        // Reserve one screen row for the browser-style tab bar when more
        // than one tab is open. data_lines() picks this up automatically.
        tabbar_h_ = (tabs_.size() > 1) ? 1 : 0;
        // Reserve row 0 for the active source's top banner (LociSSD only).
        banner_h_ = (src_ && !src_->top_banner().empty()) ? 1 : 0;
        // Once total is known, clamp top_row so the last page stays filled.
        // This handles the case where the user scrolled past EOF while streaming.
        {
            int64_t tr = total_rows();
            int dl2 = data_lines();
            if (tr >= 0) {
                int64_t mt = std::max<int64_t>(0, tr - dl2);
                if (tab_->top_row > mt) tab_->top_row = mt;
            }
        }
        // Scroll the viewport to the cursor before anything measures the
        // window — the width-fit pass and both visible_cols() calls below
        // must see the columns we are about to paint.
        ensure_cursor_visible();
        auto vc = visible_cols();
        // Prefetch just the source columns that are on screen right now,
        // then fit integer column widths to the rows currently visible.
        // Recompute visible_cols afterwards: width changes may add or drop
        // columns at the right edge, and a column that just came into view
        // has to be loaded too, or it paints blank until the next frame —
        // so repeat until the set is stable (narrowing converges fast).
        auto settle = [&] {
            for (int pass = 0; pass < 3; ++pass) {
                std::vector<int> virt;
                virt.reserve(vc.size());
                for (auto& c : vc) virt.push_back(c.col);
                prefetch_visible(virt);
                frame_cells_.clear();   // per-frame; populated by the fit pass below
                autosize_columns(virt);
                fit_widths_to_visible(virt);
                // Wider columns can push the cursor's off the right edge.
                ensure_cursor_col_visible();
                auto next = visible_cols();
                bool same = next.size() == vc.size();
                for (size_t i = 0; same && i < next.size(); ++i)
                    same = next[i].col == vc[i].col;
                vc = std::move(next);
                if (same) break;
            }
            wrap_memo_.clear();     // wrapped to the widths just fitted
        };
        settle();
        int dl = data_lines();
        if (wrap_active()) {
            // Rows differ in height, so the top row that puts the cursor's
            // row whole on screen follows from the rows above it: as many as
            // fit with it. ensure_cursor_visible() has placed it within dl
            // rows of the top; moving the top changes the rows the widths
            // are fitted to, hence the second settle.
            for (int pass = 0; pass < 3; ++pass) {
                layout_rows(vc);
                bool whole = tab_->cur_row < tab_->top_row;
                for (const auto& b : row_boxes_)
                    if (b.row == tab_->cur_row) whole = b.y + b.h <= dl || b.row == tab_->top_row;
                if (whole) break;
                int64_t top  = tab_->cur_row;
                int     used = row_height(tab_->cur_row, vc);
                while (top - 1 > tab_->top_row) {
                    const int h = row_height(top - 1, vc);
                    if (used + h > dl) break;
                    used += h;
                    --top;
                }
                tab_->top_row = top;
                settle();
            }
            layout_rows(vc);
        }
        draw_banner();
        draw_tabbar();
        if (!tab_->text_view) draw_header(vc);
        if (wrap_active()) {
            for (const auto& b : row_boxes_)
                for (int l = 0; l < b.h && b.y + l < dl; ++l)
                    draw_data_row(data_top_y() + b.y + l, b.row, vc, l);
        } else {
            for (int y = 0; y < dl; ++y)
                draw_data_row(data_top_y() + y, tab_->top_row + y, vc);
        }
        draw_status(vc);
        // An overlay's frame and padding need some room; without it the
        // window shows the table alone (the overlay's keys still work).
        if (scr_c_ >= kMinOverlayCols && scr_r_ >= kMinOverlayRows) {
            draw_detail_pane();  // overlay if detail_row_ >= 0
            if (stats_open_)      draw_stats_overlay();
            if (freq_open_)       draw_freq_overlay();
            if (col_picker_open_)   draw_col_picker();
            if (theme_picker_open_) draw_theme_picker();
            if (help_open_)       draw_help_overlay();
        }
        refresh();
    }

    void setup_colors() {
        if (!has_colors()) return;
        start_color(); use_default_colors();

        const bool c256 = COLORS >= 256;
        const Theme& t  = *g_theme;

        // Pick from the theme's 256-color palette when available; otherwise
        // fall back to its 16-color twins (every theme provides both).
        const int fg_header = c256 ? t.nc_fg_header : t.nc16_fg_header;
        const int fg_index  = c256 ? t.nc_fg_index  : t.nc16_fg_index;
        const int fg_null   = c256 ? t.nc_fg_null   : t.nc16_fg_null;
        const int fg_number = c256 ? t.nc_fg_number : t.nc16_fg_number;
        const int fg_boolt  = c256 ? t.nc_fg_boolt  : t.nc16_fg_boolt;
        const int fg_boolf  = c256 ? t.nc_fg_boolf  : t.nc16_fg_boolf;
        const int fg_sep    = c256 ? t.nc_fg_sep    : t.nc16_fg_sep;
        tui_init_base_pairs();

        // Zebra twins (256-color only). Each theme picks its own bg shade;
        // -1 disables zebra altogether (e.g. for the light theme on bright
        // backgrounds where any tint over the default looks muddy).
        if (c256 && t.nc_bg_zebra >= 0) {
            int bg_zebra = t.nc_bg_zebra;
            // A dark near-black stripe (default/dark themes) is unreadable on a
            // detected light terminal — the default-foreground text goes dark on
            // dark. Swap it for a subtle light grey (what the light themes use),
            // so the stripe stays "only a little" off the background.
            if (g_term_bg == TermBg::Light && bg_zebra < 244)
                bg_zebra = 254;
            init_pair(NCP_HEADER + ZEBRA_OFFSET, fg_header, bg_zebra);
            init_pair(NCP_INDEX  + ZEBRA_OFFSET, fg_index,  bg_zebra);
            init_pair(NCP_NULL   + ZEBRA_OFFSET, fg_null,   bg_zebra);
            init_pair(NCP_NUMBER + ZEBRA_OFFSET, fg_number, bg_zebra);
            init_pair(NCP_BOOL_T + ZEBRA_OFFSET, fg_boolt,  bg_zebra);
            init_pair(NCP_BOOL_F + ZEBRA_OFFSET, fg_boolf,  bg_zebra);
            init_pair(NCP_SEP    + ZEBRA_OFFSET, fg_sep,    bg_zebra);
            init_pair(NCP_PLAIN  + ZEBRA_OFFSET, -1,        bg_zebra);
            zebra_enabled_ = true;
            next_rgb_pair_ = NCP_PLAIN + ZEBRA_OFFSET + 1;
        }
    }

public:
    TableTUI(std::vector<std::unique_ptr<TabularSource>> sources, const Config& cfg,
             const TuiStart& start = {})
        : max_col_w_(cfg.max_col_w),
          tui_cap_(cfg.max_col_w_set ? cfg.max_col_w : std::max(cfg.max_col_w, 50)),
          w_set_(cfg.max_col_w_set),
          no_index_(cfg.no_index),
          max_cols_cfg_(cfg.max_cols),
          base_cfg_(cfg)
    {
        if (cfg.scrolloff >= 0) scrolloff_ = cfg.scrolloff;
        for (auto& s : sources) {
            auto t = std::make_unique<TabState>();
            t->path   = s->path();
            if (start.made && tabs_.empty()) {
                t->made = start.made;
                t->path = start.made->path;
            }
            t->label  = s->tab_label();
            t->source = std::move(s);
            tabs_.push_back(std::move(t));
        }
        // The other tabs' columns are set up when they are first shown.
        start_select_ = start.select;
        if (!tabs_.empty()) activate(0);
        start_select_.clear();   // the first file only
        start_ = start;          // filter / sort: applied in run(), with curses up
    }

    // --filter / --sort as the live filter and sort, so `&` shows the
    // expression and Esc / u clear them. main() has validated both. Runs once
    // the screen exists: the full-file pass draws its progress line.
    void apply_start_view() {
        if (tabs_.empty()) return;
        FilterExpr fx;
        std::string ferr;
        if (!start_.filter.empty() &&
            parse_filter_expr(start_.filter, *src_->schema(), &fx, &ferr)) {
            tab_->filter_fx       = std::move(fx);
            tab_->filter_expr_str = start_.filter;
            tab_->filter_active   = true;
        }
        if (start_.sort_col >= 0)
            for (int vc = 0; vc < tab_->num_cols; ++vc)
                if (tab_->virt_src_col[(size_t)vc] == start_.sort_col && tab_->virt_info_key[vc].empty()) {
                    tab_->sort_col  = vc;
                    tab_->sort_desc = start_.sort_desc;
                    break;
                }
        if (tab_->filter_active || tab_->sort_col >= 0) rebuild_display_order();
        start_ = TuiStart{};
    }

    // (Re)compute every per-tab field from the currently-active source.
    // Used by the constructor and by the lazy-init path when switching to
    // a tab that hasn't been visited yet.
    void setup_for_active_source() {
        auto& src = *src_;
        tab_->text_view = src.is_text();
        tab_->num_cols = (max_cols_cfg_ > 0 && start_select_.empty())
                    ? std::min(max_cols_cfg_, src.schema()->num_fields())
                    : src.schema()->num_fields();

        // Compute index column width from total rows (or a guess if unknown).
        // Account for digit-grouping underscores in the rendered row number.
        int64_t tr = src.total_rows();
        int64_t tr_for_width = (tr >= 0) ? tr : 999999;
        tab_->idx_w = (int)display_width(digits_with_sep(
            std::to_string(std::max<int64_t>(tr_for_width - 1, 0))));

        tab_->src_num_cols = tab_->num_cols;

        // Detect VCF INFO expansion: need both an INFO source column and
        // ##INFO=<...> declarations in the preamble.
        //
        // Stand down entirely when the source is already an ExpandedSource:
        // --expand did this at the schema level, so the keys are real columns
        // now and building display-only virtual ones on top would show every
        // key twice.
        const bool pre_expanded = is_expanded_source(src);
        int info_col_idx = -1;
        if (!pre_expanded) {
            for (int ci = 0; ci < tab_->src_num_cols; ++ci)
                if (src.schema()->field(ci)->name() == "INFO") { info_col_idx = ci; break; }
        }
        std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> info_fields;
        if (info_col_idx >= 0)
            info_fields = parse_vcf_info_headers(src.preamble_below());

        // Build the virtual column layout. `hidden_for_display` entries
        // (e.g. LociSSD's `MaxEndSoFar`) are skipped here so they don't
        // appear in the TUI; they remain accessible to the underlying
        // cache loader.
        auto hidden_v = src.hidden_for_display();
        std::set<std::string> hidden(hidden_v.begin(), hidden_v.end());
        std::vector<std::string>        v_names;
        std::vector<int>                v_src;
        std::vector<std::string>        v_info;
        std::vector<arrow::Type::type>  v_types;
        std::vector<bool>               v_is_bool;
        // --select (first file): its columns, in its order; a column hidden
        // for display is shown when named. Otherwise every column.
        std::vector<int> order = start_select_;
        if (order.empty())
            for (int sc = 0; sc < tab_->src_num_cols; ++sc) order.push_back(sc);
        for (int sc : order) {
            if (start_select_.empty() && hidden.count(src.schema()->field(sc)->name())) continue;
            if (sc == info_col_idx && !info_fields.empty()) {
                for (auto& [k, t] : info_fields) {
                    v_names.push_back(k);
                    v_src.push_back(sc);
                    v_info.push_back(k);
                    v_types.push_back(t->id());
                    v_is_bool.push_back(t->id() == arrow::Type::BOOL);
                }
            } else {
                auto f = src.schema()->field(sc);
                v_names.push_back(f->name());
                v_src.push_back(sc);
                v_info.push_back("");
                v_types.push_back(f->type()->id());
                v_is_bool.push_back(display_type(*f) == arrow::Type::BOOL);
            }
        }

        tab_->num_cols      = (int)v_names.size();
        tab_->col_names     = std::move(v_names);
        tab_->virt_src_col  = std::move(v_src);
        tab_->virt_info_key = std::move(v_info);

        // Short type label rendered between the column name and the rule.
        // VCF INFO virtuals don't have a real Arrow field — synthesise one
        // from the declared INFO type so the row stays consistent.
        tab_->col_types_str.assign(tab_->num_cols, "");
        for (int vc = 0; vc < tab_->num_cols; ++vc) {
            if (tab_->virt_info_key[vc].empty()) {
                tab_->col_types_str[vc] = type_label(*src.schema()->field(tab_->virt_src_col[vc])
                                                    ->type());
            } else {
                for (const auto& [k, t] : info_fields)
                    if (k == tab_->virt_info_key[vc])
                        tab_->col_types_str[vc] = t->id() == arrow::Type::LIST   // fits the 16 columns below
                            ? "list<" + type_label(*t->field(0)->type()) + ">" : type_label(*t);
            }
        }

        tab_->col_widths.assign(tab_->num_cols, 0);
        tab_->width_manual.assign(tab_->num_cols, false);
        tab_->sized.assign(tab_->num_cols, false);
        tab_->right_align.assign(tab_->num_cols, false);
        tab_->is_bool.assign(tab_->num_cols, false);
        tab_->is_rgb.assign(tab_->num_cols, false);
        tab_->is_integer.assign(tab_->num_cols, false);
        tab_->col_visible.assign(tab_->num_cols, true);
        for (int vc = 0; vc < tab_->num_cols; ++vc) {
            auto t = v_types[vc];
            int min_w;
            if (tab_->virt_info_key[vc].empty()) {
                min_w = src.min_col_width(tab_->virt_src_col[vc]);
            } else {
                // Heuristic width for INFO key columns based on declared type.
                min_w = (t == arrow::Type::INT64 || t == arrow::Type::DOUBLE) ? 8
                      : (t == arrow::Type::BOOL) ? 5
                      : 16;
            }
            tab_->is_integer[vc] = tab_->virt_info_key[vc].empty() && is_integer_type(t);
            int base = std::max((int)display_width(tab_->col_names[vc]), min_w);
            if (t == arrow::Type::FLOAT || t == arrow::Type::DOUBLE)
                base = std::max(base, 8);
            if (t == arrow::Type::LIST || t == arrow::Type::LARGE_LIST
             || t == arrow::Type::FIXED_SIZE_LIST || t == arrow::Type::MAP)
                base = std::max(base, 14);
            if (t == arrow::Type::STRING || t == arrow::Type::LARGE_STRING)
                base = std::max(base, 12);
            tab_->col_widths[vc]  = tab_->is_integer[vc] ? base : std::min(base, cell_cap());
            tab_->right_align[vc] = is_numeric_type(t);
            tab_->is_bool[vc]     = v_is_bool[vc];
            tab_->is_rgb[vc]      = (tab_->col_names[vc] == "RGB");
        }
        tab_->initialised = true;
    }

    // Returns false if the terminal type is not supported (missing terminfo).
    // Opened from the JSON tree viewer: `t` closes the table and goes back.
    void set_tree_return(bool on) { tree_return_ = on; }
    bool back_to_tree() const { return back_to_tree_; }
    // After run_in() returns: the JSON file whose tree `t` asked for, or "".
    const std::string& tree_request() const { return tree_request_; }
    // A message for the status line of the next frame.
    void flash(const std::string& m) { copy_status_ = m; }

    // Run in a session of its own; false: the terminal could not start.
    bool run() {
        TuiSession session;
        if (!session.open()) return false;
        run_in(session);
        return true;
    }

    // Run inside an open session (which outlives this call).
    void run_in(TuiSession& session) {
        // Colour pairs are set up afresh: another viewer may have used the
        // session's pairs, so the on-demand pair caches start empty.
        fg_pair_.clear();
        rgb_pair_.clear();
        next_rgb_pair_ = NCP_PLAIN + 1;
        setup_colors();
        if (!start_applied_) { apply_start_view(); start_applied_ = true; }
        clearok(stdscr, TRUE);
        back_to_tree_ = false;
        tree_request_.clear();

        bool quit = false;
        while (!quit) {
            draw();
            int ch = session.read_key();
            if (ch != KEY_MOUSE && ch != KEY_RESIZE) wheel_wrapped_ = false;
            int dl = data_lines();

            // ── Help overlay: any key dismisses it (and is consumed) ─────────
            if (help_open_) {
                help_open_ = false;
                continue;
            }

            // ── Stats overlay: any key dismisses it ──────────────────────────
            if (stats_open_) {
                stats_open_ = false;
                stats_data_.reset();
                continue;
            }

            // ── Value-count sheet: move, Enter filters, Esc / q / F close ─────
            if (freq_open_) {
                const int n = (int)freq_rows_.size(), page = freq_visible_lines();
                switch (ch) {
                    case 27: case 'q': case 'Q': case 'F':
                        freq_open_ = false; freq_rows_.clear(); break;
                    case KEY_DOWN: case 'j': freq_cursor_ = std::min(n - 1, freq_cursor_ + 1); break;
                    case KEY_UP:   case 'k': freq_cursor_ = std::max(0, freq_cursor_ - 1); break;
                    case KEY_NPAGE: case ' ': freq_cursor_ = std::min(n - 1, freq_cursor_ + page); break;
                    case KEY_PPAGE: case 'b': freq_cursor_ = std::max(0, freq_cursor_ - page); break;
                    case 'g': case KEY_HOME: freq_cursor_ = 0; break;
                    case 'G': case KEY_END:  freq_cursor_ = std::max(0, n - 1); break;
                    case '\n': case '\r': case KEY_ENTER:
                        if (apply_freq_filter()) { freq_open_ = false; freq_rows_.clear(); }
                        break;
                    default: break;
                }
                if (freq_cursor_ < freq_top_) freq_top_ = freq_cursor_;
                if (freq_cursor_ >= freq_top_ + page) freq_top_ = freq_cursor_ - page + 1;
                continue;
            }

            // ── Theme picker overlay: dedicated input handling ───────────────
            if (theme_picker_open_) {
                switch (ch) {
                    case 'q': case 'Q': case 'T': case 27:  // Esc
                        theme_picker_open_ = false;
                        break;
                    case KEY_DOWN: case 'j':
                        if (theme_picker_cursor_ + 1 < kNumThemes)
                            ++theme_picker_cursor_;
                        break;
                    case KEY_UP: case 'k':
                        if (theme_picker_cursor_ > 0) --theme_picker_cursor_;
                        break;
                    case 'g': case KEY_HOME: theme_picker_cursor_ = 0; break;
                    case 'G': case KEY_END:  theme_picker_cursor_ = kNumThemes - 1; break;
                    case ' ': case '\n': case '\r': case KEY_ENTER:
                        apply_theme(theme_picker_cursor_);
                        theme_picker_open_ = false;
                        break;
                    default: break;
                }
                continue;
            }

            // ── Column picker overlay: dedicated input handling ──────────────
            if (col_picker_open_) {
                int n = (int)tab_->col_visible.size();
                switch (ch) {
                    case 'q': case 'Q': case 'c': case 27:  // Esc
                        col_picker_open_ = false;
                        break;
                    case KEY_DOWN: case 'j':
                        if (col_picker_cursor_ + 1 < n) ++col_picker_cursor_;
                        break;
                    case KEY_UP: case 'k':
                        if (col_picker_cursor_ > 0) --col_picker_cursor_;
                        break;
                    case 'g': case KEY_HOME: col_picker_cursor_ = 0; break;
                    case 'G': case KEY_END:  col_picker_cursor_ = std::max(0, n - 1); break;
                    case ' ': case '\n': case '\r': case KEY_ENTER:
                        if (col_picker_cursor_ >= 0 && col_picker_cursor_ < n) {
                            tab_->col_visible[col_picker_cursor_] = !tab_->col_visible[col_picker_cursor_];
                            // Ensure at least one column stays visible to avoid an
                            // empty header line.
                            bool any = false;
                            for (auto v : tab_->col_visible) if (v) { any = true; break; }
                            if (!any) tab_->col_visible[col_picker_cursor_] = true;
                        }
                        break;
                    default: break;
                }
                continue;
            }

            // ── Mouse ───────────────────────────────────────────────────────
            // Wheel scrolls; click on a column header sorts by that column;
            // click on a data row scrolls it to the top of the viewport;
            // double-click on a data row opens the detail pane.
            if (ch == KEY_MOUSE) {
                MEVENT me;
                if (getmouse(&me) != ERR) {
                    constexpr int kWheelStep = 3;
                    if (me.bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED)) {
                        const int by = (me.bstate & BUTTON4_PRESSED) ? -kWheelStep : kWheelStep;
                        if (detail_row_ >= 0) detail_scroll_ = std::max(0, detail_scroll_ + by);
                        else scroll_view(by);
                    } else if (me.bstate & (BUTTON1_CLICKED |
                                            BUTTON1_DOUBLE_CLICKED)) {
                        auto vc = visible_cols();
                        // Hit-test (y, x) against the current layout. y=0
                        // is the multi-tab bar (when visible); next two
                        // rows are the column-name row + rule; rows below
                        // are data; y = scr_r_-1 is the status bar.
                        int  hit_col = -1;            // virt col, -1 if none
                        for (const auto& v : vc) {
                            if (me.x >= v.x && me.x < v.x + v.w + 2) {
                                hit_col = v.col; break;
                            }
                        }
                        const int  data_y0   = data_top_y();
                        // Rows stack as: [banner_h_] [tabbar_h_] [header] [data].
                        const bool in_tabbar = (tabbar_h_ > 0 && me.y == banner_h_);
                        const bool in_header = (me.y >= banner_h_ + tabbar_h_ &&
                                                me.y < data_y0);
                        const bool in_data   = (me.y >= data_y0 &&
                                                me.y < scr_r_ - 1);

                        // Tab-bar click: switch to that tab.
                        if (in_tabbar) {
                            for (const auto& z : tab_hit_zones_) {
                                if (me.x >= z.x0 && me.x < z.x1) {
                                    int delta = z.idx - active_tab_;
                                    if (delta) switch_tab(delta);
                                    break;
                                }
                            }
                        } else if (me.bstate & BUTTON1_DOUBLE_CLICKED) {
                            // Drill in: open detail pane on the clicked row.
                            if (in_data) {
                                int64_t r = row_at_line(me.y - data_y0);
                                int64_t tr = total_rows();
                                if (tr < 0 || r < tr) {
                                    detail_row_    = r;
                                    detail_scroll_ = 0;
                                }
                            }
                        } else if (in_header && hit_col >= 0) {
                            // Sort by the clicked column. Repeat-clicking
                            // the same header toggles ascending → descending.
                            if (tab_->sort_col == hit_col && tab_->order_materialized)
                                tab_->sort_desc = !tab_->sort_desc;
                            else { tab_->sort_col = hit_col; tab_->sort_desc = false; }
                            tab_->cur_col = hit_col;   // the column S / y act on
                            rebuild_display_order();
                            to_first_row();
                        } else if (in_data) {
                            // Single click puts the cursor on the clicked cell.
                            // (It used to scroll that row to the top and set
                            // left_col, because there was no cursor to move —
                            // the comment here shipped as the workaround.)
                            int64_t r = row_at_line(me.y - data_y0);
                            int64_t tr = total_rows();
                            if (tr < 0 || r < tr) {
                                tab_->cur_row = r;
                                if (hit_col >= 0) tab_->cur_col = hit_col;
                                copy_status_.clear();
                            }
                        }
                    }
                }
                continue;
            }

            // ── Search input mode ────────────────────────────────────────────
            if (tab_->search_mode == SearchMode::Input) {
                if (ch == '\n' || ch == KEY_ENTER) {
                    search_hist_.add(search_input_);
                    if (!search_input_.empty()) {
                        tab_->search_query = search_input_;
                        tab_->search_query_lc = tab_->search_query;
                        for (auto& c : tab_->search_query_lc)
                            c = (char)std::tolower((unsigned char)c);
                        compile_search();
                        tab_->search_mode  = SearchMode::Active;
                        tab_->search_row   = -1;
                        do_search(tab_->search_dir_forward);
                    } else {
                        tab_->search_mode  = SearchMode::None;
                        tab_->search_query.clear(); tab_->search_query_lc.clear();
                        tab_->search_regex.reset();
                        tab_->search_row   = -1;
                    }
                } else if (ch == 27) {    // Esc — cancel
                    tab_->search_mode  = SearchMode::None;
                    search_input_.clear();
                } else if (!search_hist_.key(ch, search_input_, search_cur_)) {
                    line_edit_key(search_input_, search_cur_, ch);
                }
                continue;
            }

            // ── Live-filter input mode ──────────────────────────────────────
            if (filter_mode_ == FilterMode::Input) {
                if (ch == '\n' || ch == KEY_ENTER) {
                    filter_hist_.add(filter_input_);
                    if (filter_input_.empty()) {
                        // Empty commit = clear the filter.
                        filter_mode_   = FilterMode::None;
                        tab_->filter_active = false;
                        tab_->filter_expr_str.clear();
                        filter_err_.clear();
                        rebuild_display_order();
                        to_first_row();
                    } else {
                        FilterExpr fx;
                        std::string err;
                        if (!parse_filter_expr(filter_input_, *src_->schema(), &fx, &err)) {
                            filter_err_ = err;
                            // Stay in input mode so the user can edit.
                        } else {
                            tab_->filter_fx       = std::move(fx);
                            tab_->filter_expr_str = filter_input_;
                            tab_->filter_active   = true;
                            filter_err_.clear();
                            filter_mode_     = FilterMode::None;
                            rebuild_display_order();
                            to_first_row();
                        }
                    }
                } else if (ch == 27) {    // Esc — cancel edit
                    filter_mode_ = FilterMode::None;
                    filter_input_.clear();
                    filter_err_.clear();
                } else if (filter_hist_.key(ch, filter_input_, filter_cur_) ||
                           line_edit_key(filter_input_, filter_cur_, ch)) {
                    filter_err_.clear();
                }
                continue;
            }

            // ── Command-line input mode (`:`) ───────────────────────────────
            if (cmd_mode_ == CmdMode::Input) {
                if (ch == '\n' || ch == KEY_ENTER) {
                    cmd_hist_.add(cmd_input_);
                    if (execute_cmd(cmd_input_)) quit = true;
                    if (cmd_err_.empty()) {
                        cmd_mode_ = CmdMode::None;
                        cmd_input_.clear();
                    }
                    // Else stay in input mode so the user can edit + retry.
                } else if (ch == 27) {           // Esc — cancel
                    cmd_mode_ = CmdMode::None;
                    cmd_input_.clear();
                    cmd_err_.clear();
                } else if (cmd_hist_.key(ch, cmd_input_, cmd_cur_) ||
                           line_edit_key(cmd_input_, cmd_cur_, ch)) {
                    cmd_err_.clear();
                }
                continue;
            }

            // ── Detail pane mode ─────────────────────────────────────────────
            if (detail_row_ >= 0) {
                switch (ch) {
                    case 27:                                  // Esc: close
                    case '\n': case '\r': case KEY_ENTER:
                        detail_row_ = -1; detail_scroll_ = 0; break;
                    case KEY_DOWN: case 'j': ++detail_scroll_; break;
                    case KEY_UP:   case 'k':
                        if (detail_scroll_ > 0) --detail_scroll_; break;
                    case KEY_NPAGE: case ' ':
                        detail_scroll_ += std::max(1, dl - 2); break;
                    case KEY_PPAGE: case 'b':
                        detail_scroll_ = std::max(0, detail_scroll_ - std::max(1, dl - 2)); break;
                    case 'g': case KEY_HOME: detail_scroll_ = 0; break;
                    case 'J': case 'K': {
                        // The next / previous record; the cursor follows,
                        // so closing the pane lands on it.
                        const int64_t trows = total_rows();
                        const int64_t to = detail_row_ + (ch == 'J' ? 1 : -1);
                        if (to < 0 || (trows >= 0 && to >= trows)) break;
                        if (trows < 0) {              // a stream: is there a row `to`?
                            const auto vals = load_full_row(to);
                            if (std::all_of(vals.begin(), vals.end(),
                                            [](const std::string& x) { return x.empty(); })) break;
                        }
                        detail_row_ = tab_->cur_row = to;
                        detail_scroll_ = 0;
                        break;
                    }
                    case 'q': case 'Q': quit = true; detail_row_ = -1; break;
                    default: break;
                }
                continue;
            }

            // ── Marks: the letter after `m` or `'` ───────────────────────────
            if (mark_pending_) {
                const int kind = mark_pending_;
                mark_pending_ = 0;
                if (ch >= 'a' && ch <= 'z') {
                    if (kind == 'm') set_mark((char)ch);
                    else jump_mark((char)ch);
                } else if (kind == '\'' && ch == '\'') {
                    jump_mark('\'');
                } else {
                    copy_status_.clear();      // any other key cancels
                }
                continue;
            }

            // ── Navigation ───────────────────────────────────────────────────
            int64_t tr = total_rows();
            int64_t max_top = (tr >= 0) ? std::max<int64_t>(0, tr - dl) : tab_->top_row + dl;

            // The "copied: …" indicator stays on the status bar until the
            // next non-`y` key.
            if (ch != 'y' && ch != 'Y' && ch != KEY_RESIZE) copy_status_.clear();

            // A count before a motion: 12j, 5l, 3 PgDn, 100G (row 100, as :100).
            if ((ch >= '1' && ch <= '9') || (ch == '0' && count_ > 0)) {
                count_ = std::min<int64_t>(count_ * 10 + (ch - '0'), 1000000000);
                copy_status_ = "count " + std::to_string(count_);
                continue;
            }
            const bool    counted = count_ > 0;
            const int64_t reps    = counted ? count_ : 1;
            if (ch != KEY_RESIZE) count_ = 0;

            switch (ch) {
                case 'q': case 'Q': quit = true; break;
                case 'm': case '\'':                // a mark: set (m) or jump (') — the letter follows
                    mark_pending_ = ch;
                    copy_status_ = ch == 'm' ? "mark: a-z" : "go to mark: a-z or '";
                    break;
                case '\n': case '\r': case KEY_ENTER:  // Open detail pane for the cursor's row
                    detail_row_    = tab_->cur_row;
                    detail_scroll_ = 0;
                    break;
                case 27:  // Esc: clear search/filter if active, else quit
                    if (tab_->search_mode == SearchMode::Active) {
                        tab_->search_mode  = SearchMode::None;
                        tab_->search_query.clear(); tab_->search_query_lc.clear();
                        tab_->search_regex.reset();
                        tab_->search_row   = -1;
                        tab_->search_fail  = false;
                    } else if (tab_->filter_active) {
                        tab_->filter_active = false;
                        tab_->filter_expr_str.clear();
                        rebuild_display_order();
                        to_first_row();
                    } else {
                        quit = true;
                    }
                    break;
                case KEY_DOWN: case 'j':
                    // Moving the cursor past the last loaded row is what pulls
                    // more of a streaming source in, so allow it while tr < 0.
                    tab_->cur_row = (tr >= 0) ? std::min(tab_->cur_row + reps, tr - 1) : tab_->cur_row + reps;
                    if (tab_->cur_row < 0) tab_->cur_row = 0;
                    break;
                case KEY_UP: case 'k':
                    tab_->cur_row = std::max<int64_t>(0, tab_->cur_row - reps); break;
                case 4:      // Ctrl-D: half a page down
                case KEY_NPAGE: case ' ': {
                    const int     pg   = page_rows();
                    const int64_t step = (ch == 4 ? std::max(1, pg / 2) : pg) * reps;
                    tab_->cur_row = (tr >= 0) ? std::min(tab_->cur_row + step, tr - 1)
                                         : tab_->cur_row + step;
                    if (tab_->cur_row < 0) tab_->cur_row = 0;
                    break;
                }
                case 21:     // Ctrl-U: half a page up
                case KEY_PPAGE: case 'b':
                    tab_->cur_row = std::max<int64_t>(0, tab_->cur_row - (int64_t)(ch == 21 ? std::max(1, page_rows() / 2)
                                                                                   : page_rows()) * reps);
                    break;
                case 'g': case KEY_HOME: tab_->cur_row = 0; tab_->top_row = 0; break;
                case 'G': case KEY_END:
                    if (counted && ch == 'G') {     // 100G: row 100, as :100
                        execute_cmd(std::to_string(reps));
                        if (!cmd_err_.empty()) copy_status_ = std::exchange(cmd_err_, std::string());
                        break;
                    }
                    // For streaming sources we must read to EOF before we know
                    // the last row.
                    if (!tab_->order_materialized) {
                        drain_to_eof();
                        tr = total_rows();
                    }
                    tab_->cur_row = std::max<int64_t>(0, tr - 1);
                    tab_->top_row = std::max<int64_t>(0, tr - dl);
                    break;
                case KEY_RIGHT: case 'l':
                    // Text: there is one column, so h/l scroll the line
                    // sideways instead (less -S). Half a screen per press,
                    // which is what makes a wide log navigable at all.
                    if (tab_->text_view) { tab_->hscroll += std::max(1, text_hstep()) * (int)reps; break; }
                    for (int64_t k = 0; k < reps && tab_->cur_col + 1 < tab_->num_cols; ++k) {
                        int n = next_visible_col(tab_->cur_col + 1, +1);
                        if (n <= tab_->cur_col) break;
                        tab_->cur_col = n;
                    }
                    break;
                case KEY_LEFT: case 'h':
                    if (tab_->text_view) {
                        tab_->hscroll = std::max(0, tab_->hscroll - std::max(1, text_hstep()) * (int)reps);
                        break;
                    }
                    for (int64_t k = 0; k < reps && tab_->cur_col > 0; ++k) {
                        int n = next_visible_col(tab_->cur_col - 1, -1);
                        if (n >= tab_->cur_col) break;
                        tab_->cur_col = n;
                    }
                    break;
                case '0':
                    if (tab_->text_view) tab_->hscroll = 0;
                    break;
                case '%': {          // 50%: the row half way down, as vim's N%
                    if (!counted) { copy_status_ = "a percentage goes first: 50%"; break; }
                    if (!tab_->order_materialized) { drain_to_eof(); tr = total_rows(); }
                    if (tr <= 0) break;
                    const int64_t pct = std::min<int64_t>(reps, 100);
                    tab_->cur_row = std::clamp<int64_t>((pct * tr + 99) / 100 - 1, 0, tr - 1);
                    break;
                }
                case '*': {          // search the cursor's value (the whole cell)
                    if (tab_->text_view) { copy_status_ = TEXT_NA("*"); break; }
                    std::string v;
                    bool null = false;
                    if (!search_text_at(tab_->cur_row, tab_->cur_col, &v, &null)) break;
                    if (null) { copy_status_ = "the cell is null"; break; }
                    const std::string& key = tab_->virt_info_key[(size_t)tab_->cur_col];
                    if (!key.empty()) {
                        // An INFO key: its KEY=VALUE item inside the INFO text.
                        const auto vals = load_full_row(tab_->cur_row);
                        const std::string& kv = vals[(size_t)tab_->cur_col];
                        if (kv == NULL_SYMBOL) { copy_status_ = "the row has no " + key; break; }
                        tab_->search_query = "(^|;)" + regex_escape(key) +
                                        (kv == "true" ? std::string() : "=" + regex_escape(kv)) + "(;|$)";
                    } else {
                        tab_->search_query = "^" + regex_escape(v) + "$";
                    }
                    tab_->search_query_lc = tab_->search_query;
                    for (auto& c : tab_->search_query_lc) c = (char)std::tolower((unsigned char)c);
                    search_hist_.add(tab_->search_query);
                    compile_search();
                    tab_->search_mode = SearchMode::Active;
                    tab_->search_dir_forward = true;
                    tab_->search_row = tab_->cur_row;        // from the row after the cursor's
                    do_search(true);
                    break;
                }
                case '<': case '>': {  // move the cursor's column left / right
                    if (tab_->text_view) { copy_status_ = TEXT_NA(ch == '<' ? "<" : ">"); break; }
                    const int dir = ch == '>' ? 1 : -1;
                    for (int64_t k = 0; k < reps; ++k) {
                        const int n = next_visible_col(tab_->cur_col + dir, dir);
                        if (n == tab_->cur_col || (n - tab_->cur_col) * dir <= 0 || !col_is_visible(n)) break;
                        swap_cols(tab_->cur_col, n);
                    }
                    break;
                }
                case 'z':
                    if (tab_->text_view) { copy_status_ = TEXT_NA("z"); break; }
                    tab_->frozen = tab_->frozen > 0 ? 0 : 1; break;
                case 'w':
                    // Wrap cells wider than their column onto more lines.
                    if (tab_->text_view) { copy_status_ = TEXT_NA("w"); break; }
                    tab_->wrap = !tab_->wrap;
                    copy_status_ = tab_->wrap ? "wrap: on" : "wrap: off";
                    break;
                case 'Z':
                    if (tab_->text_view) { copy_status_ = TEXT_NA("Z"); break; }
                    // Freeze the columns through the cursor; on the last
                    // frozen column, unfreeze.
                    tab_->frozen = tab_->frozen == tab_->cur_col + 1 ? 0 : tab_->cur_col + 1;
                    copy_status_ = tab_->frozen > 0
                        ? "frozen: " + std::to_string(tab_->frozen) + (tab_->frozen == 1 ? " column" : " columns")
                        : std::string("columns unfrozen");
                    break;
                case 'H': case KEY_F(1):
                    help_open_ = true; break;
                case 'S':
                    if (tab_->text_view) { copy_status_ = TEXT_NA("S"); break; }
                    // Compute stats for the column under the cursor,
                    // then open the overlay.
                    stats_col_ = tab_->cur_col;
                    compute_stats_for(stats_col_);
                    stats_open_ = true;
                    break;
                case 'F':
                    if (tab_->text_view) { copy_status_ = TEXT_NA("F"); break; }
                    freq_col_ = tab_->cur_col;
                    compute_freq_for(freq_col_);
                    freq_open_ = true;
                    break;
                case 's': {
                    if (tab_->text_view) { copy_status_ = TEXT_NA("s"); break; }
                    // Sort by the active column. Re-pressing on the same column
                    // toggles ascending → descending. Switching columns starts
                    // ascending again.
                    int sc = (tab_->cur_col >= 0 && tab_->cur_col < (int)tab_->virt_src_col.size())
                              ? tab_->virt_src_col[tab_->cur_col] : -1;
                    if (sc < 0) break;
                    if (tab_->sort_col == tab_->cur_col && tab_->order_materialized) {
                        tab_->sort_desc = !tab_->sort_desc;
                    } else {
                        tab_->sort_col = tab_->cur_col;
                        tab_->sort_desc = false;
                    }
                    rebuild_display_order();
                    to_first_row();
                    break;
                }
                case 'u':
                    // Undo / clear active sort. Filter (if any) stays applied.
                    tab_->sort_col  = -1;
                    tab_->sort_desc = false;
                    rebuild_display_order();
                    to_first_row();
                    break;
                case 'c':
                    if (tab_->text_view) { copy_status_ = TEXT_NA("c"); break; }
                    col_picker_open_   = true;
                    col_picker_cursor_ = tab_->cur_col;
                    break;
                case 'T':
                    // Open the theme picker. Position the cursor on the
                    // currently-active theme so Enter is a no-op confirmation
                    // and j/k navigate from "where we are".
                    theme_picker_open_   = true;
                    theme_picker_cursor_ = 0;
                    for (int i = 0; i < kNumThemes; ++i)
                        if (kAllThemes[i] == g_theme) {
                            theme_picker_cursor_ = i; break;
                        }
                    break;
                case '\t':         // Tab → next file tab
                    switch_tab(+1);
                    break;
                case KEY_BTAB:     // Shift+Tab → previous file tab
                    switch_tab(-1);
                    break;
                case '[':          // step the slice axis (NPZ 3-D+)
                    apply_slice_change(-1, false, 0);
                    break;
                case ']':
                    apply_slice_change(+1, false, 0);
                    break;
                case '&':
                    // Open the live-filter input bar. Same shape as the
                    // search input bar: collect into filter_input_, commit
                    // on Enter, abort with Esc.
                    filter_mode_   = FilterMode::Input;
                    filter_hist_.open();
                    filter_input_  = tab_->filter_expr_str;  // pre-fill with current
                    filter_cur_    = std::string::npos;
                    filter_err_.clear();
                    break;
                case ':':
                    // Vim-style typed-command prompt at the bottom. Supports
                    // :<N> (jump to row), :q / :quit, :theme NAME. Errors
                    // stay in the bar so the user can edit and retry.
                    cmd_mode_  = CmdMode::Input;
                    cmd_hist_.open();
                    cmd_input_.clear();
                    cmd_cur_   = std::string::npos;
                    cmd_err_.clear();
                    break;
                case 'y': {
                    // Copy the cell under the cursor to the system clipboard
                    // via OSC52 (h/l, j/k, PgUp/PgDn, a search or :N move
                    // the cursor there first).
                    if (tab_->cur_col < 0 || tab_->cur_col >= tab_->num_cols) break;
                    const std::string v = load_row_range(tab_->cur_row, tab_->cur_col, tab_->cur_col + 1,
                                                         /*raw=*/true)[tab_->cur_col];
                    if (v.empty()) break;
                    osc52_copy(v);
                    std::string preview = v;
                    if (display_width(preview) > 50) {
                        preview.resize(utf8_prefix_for_width(preview, 47));
                        preview += "...";
                    }
                    copy_status_ = "copied: " + preview;
                    break;
                }
                case 'Y': {
                    // The vv command that reproduces this view (file, tab,
                    // region, filter, sort, shown columns), to the clipboard.
                    Config e;
                    std::string note;
                    if (auto err = view_config(&e, &note); !err.empty()) { copy_status_ = err; break; }
                    const std::string line = view_command_line(e);
                    osc52_copy(line);
                    copy_status_ = "copied: " + line + (note.empty() ? "" : " (" + note + ")");
                    break;
                }
                case '.':
                    tab_->col_widths[tab_->cur_col] = std::min(256, tab_->col_widths[tab_->cur_col] + 4);
                    if (tab_->cur_col < (int)tab_->width_manual.size()) tab_->width_manual[tab_->cur_col] = true;
                    break;
                case ',':
                    tab_->col_widths[tab_->cur_col] = std::max(1, tab_->col_widths[tab_->cur_col] - 4);
                    if (tab_->cur_col < (int)tab_->width_manual.size()) tab_->width_manual[tab_->cur_col] = true;
                    break;
                case '/':
                    tab_->search_mode  = SearchMode::Input;
                    search_hist_.open();
                    search_input_.clear();
                    search_cur_   = std::string::npos;
                    tab_->search_dir_forward = true;
                    break;
                case '?':
                    tab_->search_mode  = SearchMode::Input;
                    search_hist_.open();
                    search_input_.clear();
                    search_cur_   = std::string::npos;
                    tab_->search_dir_forward = false;
                    break;
                case 'n':
                    if (!tab_->search_query.empty()) do_search(tab_->search_dir_forward);
                    break;
                case 'N':
                    if (!tab_->search_query.empty()) do_search(!tab_->search_dir_forward);
                    break;
                case 't':
                    if (tree_return_) { back_to_tree_ = true; quit = true; break; }
                    // A JSON file's tab (several files open): its tree view.
                    if (is_json_source(src_)) {
                        struct stat jst;
                        if (::stat(src_->path().c_str(), &jst) == 0 && S_ISREG(jst.st_mode)) {
                            tree_request_ = src_->path();
                            quit = true;
                        }
                    }
                    break;
                case KEY_RESIZE: break;
                default: break;
            }
        }
    }
};

// A JSON file's tree and the tables opened from it, kept while the viewer
// runs so the tree's cursor and each table survive switching back and forth.
struct JsonTreeView {
    vvjson::JsonDoc doc;
    std::unique_ptr<JsonTree> tree;
    std::map<uint64_t, std::unique_ptr<TableTUI>> tables;   // UINT64_MAX: the whole document
    std::string label, table_path;
};

// Run the tree (and the tables `t` opens from it) until the user quits, or,
// when `whole_to_caller`, until `t` asks for the whole document's table —
// the caller's own table view of the file. true: that request.
static bool json_tree_loop(TuiSession& session, JsonTreeView& v, const Config& cfg,
                           bool whole_to_caller) {
    for (;;) {
        if (v.tree->run_in(session) == JsonTree::Exit::Quit) return false;
        const JsonTree::TableTarget& tt = v.tree->table_target();
        if (tt.whole && whole_to_caller) return true;
        const uint64_t key = tt.whole ? UINT64_MAX : tt.node.off;
        std::unique_ptr<TableTUI>& table = v.tables[key];
        if (!table) {
            std::unique_ptr<TabularSource> js;
            std::string e;
            if (tt.whole) {
                e = open_json_source(v.table_path, cfg, &js);
            } else {
                const std::string_view b = v.doc.bytes(tt.node);
                auto buf = std::make_shared<arrow::Buffer>(reinterpret_cast<const uint8_t*>(b.data()),
                                                           (int64_t)b.size());
                e = open_json_stream(v.label + " " + tt.path,
                                     std::make_shared<arrow::io::BufferReader>(buf),
                                     StreamCodec::None, &js);
            }
            if (!e.empty()) {
                v.tables.erase(key);
                v.tree->flash(e.find("Empty JSON") != std::string::npos ||
                              e.find("no JSON records") != std::string::npos
                                  ? "no table view: no records"
                                  : tt.whole ? "no table view: this JSON is not a list of records "
                                               "(t on an array of objects inside it opens that)"
                                             : "no table view of " + tt.path);
                continue;
            }
            std::vector<std::unique_ptr<TabularSource>> srcs;
            srcs.push_back(std::move(js));
            table = std::make_unique<TableTUI>(std::move(srcs), cfg);
            table->set_tree_return(true);
        }
        table->run_in(session);
        if (!table->back_to_tree()) return false;
    }
}

// Open `file` (uncompressed, mappable) as a tree view; the table reader
// opens `table_path` itself (the original file, compressed or not).
static std::string open_json_tree_view(const std::string& file, const std::string& table_path,
                                       const std::string& label, bool lines,
                                       std::unique_ptr<JsonTreeView>* out) {
    auto v = std::make_unique<JsonTreeView>();
    if (auto e = v->doc.open(file, lines); !e.empty()) return e;
    v->label = label;
    v->table_path = table_path;
    v->tree = make_json_tree(v->doc, label);
    *out = std::move(v);
    return "";
}

// Run the JSON tree viewer on `file` (an uncompressed file it can map),
// switching to the table view (`t`) over `table_path`, which the table reader
// opens itself (the original file, compressed or not). Keys come from the
// controlling terminal when the data arrived on stdin. "" or an error;
// *term_failed when the terminal could not start (nothing was shown).
std::string run_json_viewer(const std::string& file, const std::string& table_path,
                            const std::string& label, bool lines, bool keys_from_tty,
                            const Config& cfg, bool* term_failed) {
    std::unique_ptr<JsonTreeView> view;
    if (auto e = open_json_tree_view(file, table_path, label, lines, &view); !e.empty()) return e;
    TuiSession session;
    if (!(keys_from_tty ? session.open_tty() : session.open())) { *term_failed = true; return ""; }
    json_tree_loop(session, *view, cfg, /*whole_to_caller=*/false);
    return "";
}

// Run the table viewer over `srcs` (several files open as tabs); `t` on a
// JSON file's tab opens that file's tree in the same terminal session, and
// `t` there on the whole document comes back. true when the viewer ran;
// false when the terminal could not start, with the first source handed
// back in *first for the non-interactive fallback.
bool run_table_viewer(std::vector<std::unique_ptr<TabularSource>> srcs, const Config& cfg,
                      const TuiStart& start, std::unique_ptr<TabularSource>* first) {
    TableTUI tui(std::move(srcs), cfg, start);
    {
        TuiSession session;
        if (session.open()) {
            region_notes_on_stderr(false);
            // `t` on a JSON file's tab: that file's tree view, in the
            // same session; `t` there on the whole document comes back.
            std::map<std::string, std::unique_ptr<JsonTreeView>> trees;
            for (;;) {
                tui.run_in(session);
                const std::string jp = tui.tree_request();
                if (jp.empty()) return true;
                std::unique_ptr<JsonTreeView>& view = trees[jp];
                if (!view) {
                    std::string file = jp, e;
                    auto raw = open_input_file(jp);
                    if (raw.ok() && (is_remote_url(jp) || sniff_file_codec(*raw) != StreamCodec::None)) {
                        std::shared_ptr<arrow::io::InputStream> in;
                        int64_t bytes = 0;
                        e = open_json_file(jp, &in);
                        if (e.empty()) e = spool_stream(in, ".json", &file, &bytes, jp);
                    }
                    if (e.empty()) e = open_json_tree_view(file, jp, jp, json_path_kind(jp) == 2, &view);
                    if (!e.empty()) {
                        trees.erase(jp);
                        tui.flash("no tree view: " + e);
                        continue;
                    }
                }
                if (!json_tree_loop(session, *view, cfg, /*whole_to_caller=*/true)) return true;
            }
        }
    }
    *first = tui.take_first_source();
    return false;
}

#elif !defined(VV_CORE_LIB)   // VV_NO_TUI: the CLI without the viewers

// tui_wanted() is false in this build, so only an explicit --tree gets here.
std::string run_json_viewer(const std::string&, const std::string&, const std::string&,
                            bool, bool, const Config&, bool* term_failed) {
    *term_failed = false;
    return "this vv is built without the interactive viewer (vvg is the desktop viewer)";
}

bool run_table_viewer(std::vector<std::unique_ptr<TabularSource>> srcs, const Config&,
                      const TuiStart&, std::unique_ptr<TabularSource>* first) {
    if (!srcs.empty()) *first = std::move(srcs.front());
    return false;
}

#endif  // VV_CORE_LIB (end of ncurses TUI frontend)
