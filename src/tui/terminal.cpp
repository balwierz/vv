// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// The terminal session shared by the ncurses viewers.

#include "tui/terminal.hpp"

#if !defined(VV_CORE_LIB) && !defined(VV_NO_TUI)

// Terminal restoration on fatal signals. While the TUI owns the terminal
// (raw/no-echo/alt-screen), a SIGINT (Ctrl-C), SIGTERM or SIGHUP would kill the
// process before endwin() runs, leaving the user's shell unusable. The handler
// runs endwin() then re-raises with the default disposition so the exit status
// still reflects the signal (130 for SIGINT, etc.).
//
// endwin() is not async-signal-safe (it allocates/frees) — if the signal lands
// while the program is inside malloc (e.g. mid-draw()), running endwin() from
// the handler re-enters the allocator and aborts the process. run() therefore
// BLOCKS these signals around everything except the blocking getch() call, so
// delivery (and thus endwin) can only happen while parked in read() — never
// mid-allocation. getch() is reliably interrupted there, which the
// set-a-flag-and-poll approach can't guarantee (ncurses restarts on EINTR).
//
// A reader call (a chunk read, a sort, an export) can run for seconds inside
// one library call, and a signal blocked for its span would wait for it. So
// the signals are deliverable there too (TuiReading), and the handler then
// leaves the terminal without endwin(): one write() of the bytes that undo
// the screen modes (g_tui_leave, built from terminfo when the session opens)
// and a tcsetattr() of the settings saved before ncurses changed them — both
// async-signal-safe.
static volatile sig_atomic_t g_tui_active = 0;
static volatile sig_atomic_t g_tui_reading = 0;
static struct termios        g_tui_termios;
static volatile sig_atomic_t g_tui_termios_ok = 0;
static char                  g_tui_leave[192];
static volatile sig_atomic_t g_tui_leave_len = 0;
static void tui_signal_restore(int sig) {
    if (g_tui_active) {
        g_tui_active = 0;
        if (g_tui_reading) {
            if (g_tui_leave_len > 0) {
                const ssize_t w = write(STDOUT_FILENO, g_tui_leave, (size_t)g_tui_leave_len);
                (void)w;
            }
            if (g_tui_termios_ok) tcsetattr(STDOUT_FILENO, TCSANOW, &g_tui_termios);
        } else {
            endwin();
        }
    }
    remove_spooled_files();
    signal(sig, SIG_DFL);
    raise(sig);
}

static int g_read_depth = 0;
static void mask_signals(int how) {
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    sigaddset(&sigs, SIGHUP);
    sigprocmask(how, &sigs, nullptr);
}

TuiReading::TuiReading() {
    if (!g_tui_active) return;
    on_ = true;
    if (g_read_depth++ > 0) return;
    g_tui_reading = 1;
    mask_signals(SIG_UNBLOCK);
    static const long delay_ms = [] {
        const char* e = std::getenv("VV_TUI_READ_DELAY_MS");
        return e ? std::atol(e) : 0L;
    }();
    if (delay_ms > 0) {
        struct timespec ts{delay_ms / 1000, (delay_ms % 1000) * 1000000L};
        nanosleep(&ts, nullptr);
    }
}
TuiReading::~TuiReading() {
    if (!on_ || --g_read_depth > 0) return;
    mask_signals(SIG_BLOCK);
    g_tui_reading = 0;
}

void tui_poll_signals() {
    sigset_t pending;
    if (sigpending(&pending) != 0) return;
    for (int sig : {SIGINT, SIGTERM, SIGHUP}) {
        if (!sigismember(&pending, sig)) continue;
        tui_signal_restore(sig);
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        sigprocmask(SIG_UNBLOCK, &unblock, nullptr);
    }
}

bool TuiSession::open(std::FILE* in) {
    if (!isatty(STDOUT_FILENO)) return false;
    if (!in && !isatty(STDIN_FILENO)) return open_tty();   // keys from the terminal
    if (in && !isatty(fileno(in))) return false;
    // One category naming a locale that is not installed (LC_TIME set to
    // a locale never generated) fails setlocale(LC_ALL, "") as a whole and
    // leaves the C locale, in which ncurses writes the box lines and "…"
    // byte by byte ("~T~@"). The screen needs the character set: set
    // LC_CTYPE alone then.
    if (!setlocale(LC_ALL, "")) setlocale(LC_CTYPE, "");
    static bool bg_detected = false;
    if (!bg_detected) { detect_term_bg(); bg_detected = true; }   // OSC 11 query, once
    in_ = in ? in : stdin;
    g_tui_termios_ok = tcgetattr(STDOUT_FILENO, &g_tui_termios) == 0;
    scr_ = newterm(nullptr, stdout, in_);
    if (!scr_) return false;
    set_term(scr_);
    // What undoes the screen modes without endwin(): mouse reporting off,
    // attributes reset, cursor shown, the alternate screen and keypad
    // mode left. terminfo's delay markers ($<5>) are not sent.
    {
        auto cap = [](const char* name) {
            const char* v = tigetstr(const_cast<char*>(name));
            std::string out = (v && v != (const char*)-1) ? v : "";
            for (size_t a; (a = out.find("$<")) != std::string::npos;) {
                const size_t b = out.find('>', a);
                out.erase(a, b == std::string::npos ? std::string::npos : b - a + 1);
            }
            return out;
        };
        std::string leave = "\033[?1006;1000l" + cap("sgr0") + cap("cnorm");
        const std::string rmcup = cap("rmcup");
        leave += rmcup.empty() ? std::string("\r\n") : rmcup;
        leave += cap("rmkx");
        const size_t n = std::min(leave.size(), sizeof(g_tui_leave));
        std::memcpy(g_tui_leave, leave.data(), n);
        g_tui_leave_len = (sig_atomic_t)n;
    }
    // Restore the terminal if we're killed while owning it. Handlers stay
    // installed for the whole session; the signals are blocked except
    // around getch() so endwin() only runs from a safe context.
    g_tui_active = 1;
    prev_int_  = signal(SIGINT,  tui_signal_restore);
    prev_term_ = signal(SIGTERM, tui_signal_restore);
    prev_hup_  = signal(SIGHUP,  tui_signal_restore);
    sigemptyset(&sigs_);
    sigaddset(&sigs_, SIGINT);
    sigaddset(&sigs_, SIGTERM);
    sigaddset(&sigs_, SIGHUP);
    sigprocmask(SIG_BLOCK, &sigs_, nullptr);
    noecho(); cbreak(); keypad(stdscr, TRUE); curs_set(0);
    set_escdelay(25);
    // Mouse: scroll wheel (BUTTON4 / BUTTON5) + click and double-click.
    // Adding click events means the terminal switches into application
    // mouse mode and stops handling its own drag-to-select; Shift+drag
    // still works as the escape hatch in every modern emulator.
    mousemask(BUTTON1_CLICKED | BUTTON1_DOUBLE_CLICKED
            | BUTTON4_PRESSED | BUTTON5_PRESSED, nullptr);
    // 200 ms is long enough for an unhurried double-click but short
    // enough that a deliberate pair-of-clicks isn't mistaken for one.
    mouseinterval(200);
    return true;
}

bool TuiSession::open_tty() {
    std::FILE* tty = std::fopen("/dev/tty", "r");
    if (!tty) return false;
    own_in_ = true;
    if (!open(tty)) { std::fclose(tty); in_ = nullptr; own_in_ = false; return false; }
    return true;
}

void TuiSession::close() {
    if (!scr_) return;
    g_tui_active = 0;
    endwin();
    // Hand the signals back to whatever was there before the TUI ran and
    // restore the original mask.
    signal(SIGINT,  prev_int_);
    signal(SIGTERM, prev_term_);
    signal(SIGHUP,  prev_hup_);
    sigprocmask(SIG_UNBLOCK, &sigs_, nullptr);
    delscreen(scr_);
    scr_ = nullptr;
    if (own_in_ && in_) std::fclose(in_);
    in_ = nullptr;
    own_in_ = false;
}

int TuiSession::read_key() {
    for (;;) {
        sigprocmask(SIG_UNBLOCK, &sigs_, nullptr);
        int ch = ::getch();
        sigprocmask(SIG_BLOCK, &sigs_, nullptr);
        if (ch != 27) return ch;
        timeout(0);
        int nxt = ::getch();
        if (nxt == ERR) { timeout(-1); return 27; }        // lone Esc
        bool str_seq = nxt == ']' || nxt == 'P' || nxt == '_' ||
                       nxt == 'X' || nxt == '^';
        if (!str_seq && nxt != '[') {                      // Alt+key…
            ungetch(nxt);
            timeout(-1);
            return 27;
        }
        // The reply may still be trickling in over the transport that
        // delayed it; allow 50 ms between bytes, cap the total.
        timeout(50);
        if (str_seq) {                    // …until BEL or ST (ESC \)
            int prev = 0;
            for (int i = 0; i < 4096; ++i) {
                int c = ::getch();
                if (c == ERR || c == '\a' || (prev == 27 && c == '\\'))
                    break;
                prev = c;
            }
        } else {                          // CSI: …until a final byte
            for (int i = 0; i < 256; ++i) {
                int c = ::getch();
                if (c == ERR || (c >= 0x40 && c <= 0x7e)) break;
            }
        }
        timeout(-1);
    }
}

void tui_init_base_pairs() {
    if (!has_colors()) return;
    start_color(); use_default_colors();
    const bool c256 = COLORS >= 256;
    const Theme& t  = *g_theme;
    init_pair(NCP_HEADER, c256 ? t.nc_fg_header : t.nc16_fg_header, -1);
    init_pair(NCP_INDEX,  c256 ? t.nc_fg_index  : t.nc16_fg_index,  -1);
    init_pair(NCP_NULL,   c256 ? t.nc_fg_null   : t.nc16_fg_null,   -1);
    init_pair(NCP_NUMBER, c256 ? t.nc_fg_number : t.nc16_fg_number, -1);
    init_pair(NCP_BOOL_T, c256 ? t.nc_fg_boolt  : t.nc16_fg_boolt,  -1);
    init_pair(NCP_BOOL_F, c256 ? t.nc_fg_boolf  : t.nc16_fg_boolf,  -1);
    init_pair(NCP_SEP,    c256 ? t.nc_fg_sep    : t.nc16_fg_sep,    -1);
    init_pair(NCP_SEARCH, c256 ? t.nc_fg_search : t.nc16_fg_search,
                          c256 ? t.nc_bg_search : t.nc16_bg_search);
    init_pair(NCP_PLAIN,  -1, -1);
}

bool line_edit_key(std::string& text, size_t& cur, int ch) {
    if (cur > text.size()) cur = text.size();
    auto cont = [&](size_t i) { return i < text.size() && ((unsigned char)text[i] & 0xC0) == 0x80; };
    auto prev = [&](size_t i) { if (i == 0) return i; --i; while (i > 0 && cont(i)) --i; return i; };
    auto next = [&](size_t i) { if (i >= text.size()) return text.size(); ++i; while (cont(i)) ++i; return i; };
    switch (ch) {
        case KEY_LEFT:  case 2:  cur = prev(cur); return true;
        case KEY_RIGHT: case 6:  cur = next(cur); return true;
        case KEY_HOME:  case 1:  cur = 0; return true;
        case KEY_END:   case 5:  cur = text.size(); return true;
        case KEY_BACKSPACE: case 127: case 8: {
            size_t p = prev(cur);
            text.erase(p, cur - p); cur = p; return true;
        }
        case KEY_DC: case 4:
            text.erase(cur, next(cur) - cur); return true;
        case 21: text.erase(0, cur); cur = 0; return true;              // Ctrl-U
        case 11: text.erase(cur); return true;                          // Ctrl-K
        case 23: {                                                      // Ctrl-W
            size_t p = cur;
            while (p > 0 && text[p - 1] == ' ') --p;
            while (p > 0 && text[p - 1] != ' ') --p;
            text.erase(p, cur - p); cur = p; return true;
        }
        default: break;
    }
    if (ch >= 32 && ch < 256 && ch != 127) {       // printable ASCII or a UTF-8 byte
        text.insert(cur, 1, (char)ch);
        ++cur;
        return true;
    }
    return false;
}

#endif  // !VV_CORE_LIB && !VV_NO_TUI
