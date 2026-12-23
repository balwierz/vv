// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// The terminal under both ncurses viewers (table and JSON tree): the session,
// signal handling around reader calls, colour pairs, and the input bars' line
// editing.

#pragma once

#include "internal.hpp"

#if !defined(VV_CORE_LIB) && !defined(VV_NO_TUI)

// The span of a reader call: SIGINT / SIGTERM / SIGHUP are delivered while one
// of these is alive, and end vv through the handler's signal-safe path.
// VV_TUI_READ_DELAY_MS holds each span open that long first (the test suite
// interrupts a read that way).
class TuiReading {
    bool on_ = false;
public:
    TuiReading();
    ~TuiReading();
    TuiReading(const TuiReading&) = delete;
    TuiReading& operator=(const TuiReading&) = delete;
};

// Signals stay blocked inside reader/allocator calls. At a chunk boundary
// terminal cleanup is safe, and a pending interrupt need not wait for getch().
void tui_poll_signals();

// ncurses color-pair IDs  (0 = terminal default)
enum : int {
    NCP_HEADER = 1,   // column header row
    NCP_INDEX,        // row-index column
    NCP_NULL,         // null value
    NCP_NUMBER,       // numeric / temporal value
    NCP_BOOL_T,       // true
    NCP_BOOL_F,       // false
    NCP_SEP,          // separator line
    NCP_SEARCH,       // search-match highlight row
    NCP_PLAIN,        // default-fg text (used as zebra-twin base)
};
// The last colour pair is kept for the JSON viewer's string colour; the
// table viewer's on-demand pairs stop below it. Pairs are applied with
// COLOR_PAIR(), whose attribute field holds 8 bits: with the wide library
// COLOR_PAIRS is 65536 on xterm-256color, and a higher pair would alias pair
// n & 255 (uninitialised: black on black), so the range stops at 255.
inline int tui_reserved_pair() { return std::min(COLOR_PAIRS, 256) - 1; }

// One terminal session for the ncurses viewers: the SCREEN, the handlers that
// restore the terminal on SIGINT / SIGTERM / SIGHUP, and the key reader that
// swallows late terminal replies. A session can host several viewers in turn
// (the JSON tree and the table view it switches to) without the screen
// flickering back to the shell in between.
class TuiSession {
    SCREEN*          scr_ = nullptr;
    std::FILE*       in_  = nullptr;
    bool             own_in_ = false;
    sigset_t         sigs_;
    void (*prev_int_)(int)  = SIG_DFL;
    void (*prev_term_)(int) = SIG_DFL;
    void (*prev_hup_)(int)  = SIG_DFL;
public:
    TuiSession() = default;
    TuiSession(const TuiSession&) = delete;
    TuiSession& operator=(const TuiSession&) = delete;
    ~TuiSession() { close(); }

    // Start ncurses on stdout, reading keys from `in` (stdin when null; the
    // controlling terminal when stdin carries the data). false: the terminal
    // could not be initialised.
    //
    // Both ends must be terminals. With stdout a pipe or file, or keys read
    // from a stdin at EOF (`vv -i x </dev/null`, `cat x | vv -i -`), getch()
    // returns ERR at once, every time, and the key loop spun at 100% CPU.
    bool open(std::FILE* in = nullptr);
    // Open the controlling terminal for keys (the data arrives on stdin).
    bool open_tty();
    void close();
    // The next key. A late terminal reply must not read as keystrokes.
    // detect_term_bg() sends an OSC 11 background query before ncurses
    // starts and waits ~80 ms; over a slow transport (a jupyter-lab web
    // console proxied through kubernetes, tmux over a laggy ssh) the
    // terminal's reply can outrun that budget and land here instead — where
    // its leading ESC used to hit the Esc-quits binding, so vv exited "by
    // itself" and the tail leaked to the shell as `11;rgb:ffff/ffff/ffff`.
    // After a bare ESC, peek: a string introducer (OSC/DCS/APC/SOS/PM) or a
    // CSI start means the terminal is talking, not the user — swallow
    // through the terminator and read on. Anything else is pushed back, so
    // Esc, double-Esc and Alt+key behave as before. (Signals are allowed
    // only while parked in the blocking getch(): one arriving during draw()
    // is delivered there — in read(), not mid-malloc — where the endwin() in
    // the handler is safe.)
    int read_key();
};

// The theme's fixed colour pairs (header, index, null, number, booleans,
// separator, search, plain), shared by the table and the JSON viewer.
void tui_init_base_pairs();

// ── Line editing for the TUI's input bars (/ ? & :) ─────────────────────────
//
// One key applied to `text` with the cursor at byte offset `cur` (npos = end).
// Text is UTF-8: ncurses hands a multi-byte character over as its bytes, each
// inserted at the cursor in turn, and the cursor moves and deletes by whole
// characters. Keys: Left / Right (Ctrl-B / Ctrl-F), Home / End (Ctrl-A /
// Ctrl-E), Backspace, Delete (Ctrl-D), Ctrl-U (to line start), Ctrl-K (to
// line end), Ctrl-W (the word before the cursor). Returns true when the key
// was an edit or a cursor move.
bool line_edit_key(std::string& text, size_t& cur, int ch);

// The lines entered in one input bar (/ & :) this session, recalled with
// Up / Down; Down past the newest brings back what was being typed.
struct BarHistory {
    std::vector<std::string> items;
    size_t                   pos = 0;
    std::string              draft;
    void open() { pos = items.size(); draft.clear(); }
    void add(const std::string& s) {
        if (!s.empty() && (items.empty() || items.back() != s)) items.push_back(s);
        if (items.size() > 100) items.erase(items.begin());
        pos = items.size();
    }
    // Up / Down: replace `text` and keep the cursor at its end. False for
    // any other key.
    bool key(int ch, std::string& text, size_t& cur) {
        if (ch == KEY_UP) {
            if (pos == 0) return true;
            if (pos == items.size()) draft = text;
            text = items[--pos];
        } else if (ch == KEY_DOWN) {
            if (pos >= items.size()) return true;
            ++pos;
            text = pos == items.size() ? draft : items[pos];
        } else {
            return false;
        }
        cur = std::string::npos;
        return true;
    }
};

#endif  // !VV_CORE_LIB && !VV_NO_TUI
