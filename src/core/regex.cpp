// regex.cpp — the patterns of `--filter 'col ~ "..."'`.
//
// The language is std::regex's ECMAScript over bytes. Searching with
// std::regex backtracks, one virtual call per byte: 2.2 M short strings take
// 11 s, and one 300 kb sequence can take minutes. With RE2 (VV_HAVE_RE2) the
// patterns whose meaning is the same in both run there, in time linear in the
// text; the others (lookahead, backreferences, rare escapes) stay with
// std::regex. RE2's Latin-1 mode matches byte by byte, as std::regex does.
#include "internal.hpp"
#ifdef VV_HAVE_RE2
#include <re2/re2.h>
#endif

struct TextRegex::Impl {
    std::regex std_re;
#ifdef VV_HAVE_RE2
    std::unique_ptr<re2::RE2> re2;
#endif
};

#ifdef VV_HAVE_RE2
namespace {

constexpr const char* kSpace = "\\t\\n\\x0b\\f\\r ";       // std's \s holds \v, RE2's does not

// A set, from the `[` at p[*i] to its `]`: characters, ranges between
// characters, and the classes \d \w \s. Anything else gives false.
bool set_to_re2(const std::string& p, size_t* i, std::string* out) {
    size_t k = *i + 1;
    *out += '[';
    if (k < p.size() && p[k] == '^') { *out += '^'; ++k; }
    if (k < p.size() && p[k] == ']') return false;                       // [] and [^]
    // One member at k: a character into `*c`, or a class (`*c` is -1).
    const auto member = [&](int* c) {
        if (k >= p.size()) return false;
        const unsigned char ch = (unsigned char)p[k++];
        // std compares the bytes of a range as signed; [: [. [= open a name.
        if (ch >= 0x80 || !ch || (ch == '[' && k < p.size() && std::strchr(":.=", p[k]))) return false;
        if (ch != '\\') { *c = ch; return true; }
        if (k >= p.size()) return false;
        const char e = p[k++];
        *c = -1;
        if (e == 's') *out += kSpace;
        else if (e == 'd' || e == 'w') { *out += '\\'; *out += e; }
        else if (const char* at = e ? std::strchr("t\tn\nr\rf\fv\v", e) : nullptr; at && std::isalpha((unsigned char)e)) *c = at[1];
        else if (e && std::strchr(".[]{}()*+?^$|\\/-", e)) *c = e;
        else return false;
        return true;
    };
    const auto put = [&](int c) {
        char b[8];
        std::snprintf(b, sizeof b, "\\x%02x", c);
        *out += b;
    };
    bool any = false;
    while (k < p.size() && p[k] != ']') {
        const bool dash = p[k] == '-';
        // A `-` is a character only as the first or last member.
        if (dash && any && !(k + 1 < p.size() && p[k + 1] == ']')) return false;
        int lo, hi;
        if (!member(&lo)) return false;
        any = true;
        const bool ranges = k + 1 < p.size() && p[k] == '-' && p[k + 1] != ']';
        if (!ranges) {
            if (lo >= 0) put(lo);
            continue;
        }
        if (lo < 0 || dash) return false;
        ++k;
        if (!member(&hi) || hi < lo) return false;
        put(lo); *out += '-'; put(hi);
    }
    if (k >= p.size()) return false;
    *out += ']';
    *i = k;
    return true;
}

// `p`, a pattern std::regex accepts, in RE2's syntax; "" when a part of it is
// not known to mean the same there.
std::string to_re2(const std::string& p) {
    std::string out;
    for (size_t i = 0; i < p.size(); ++i) {
        const char c = p[i], next = i + 1 < p.size() ? p[i + 1] : '\0';
        switch (c) {
            case '\0': return "";
            case '\\':
                ++i;
                if (!next) return "";
                if (next == 's')      out += "[" + std::string(kSpace) + "]";
                else if (next == 'S') out += "[^" + std::string(kSpace) + "]";
                else if (next == 'v') out += "\\x0b";
                else if (std::strchr("dDwWbBtnrf.[]{}()*+?^$|\\/-", next)) { out += '\\'; out += next; }
                else return "";
                break;
            case '[':
                if (!set_to_re2(p, &i, &out)) return "";
                break;
            case '.': out += "[^\\n\\r]"; break;
            case '(':
                if (next == '?' && (i + 2 >= p.size() || p[i + 2] != ':')) return "";
                out += '(';
                break;
            default: out += c;
        }
    }
    return out;
}

}  // namespace
#endif

TextRegex::TextRegex(const std::string& pattern, bool std_only) : p_(std::make_unique<Impl>()) {
    p_->std_re = std::regex(pattern, std::regex::ECMAScript);
#ifdef VV_HAVE_RE2
    if (std_only) return;
    if (const std::string r = to_re2(pattern); !r.empty()) {
        re2::RE2::Options o;
        o.set_encoding(re2::RE2::Options::EncodingLatin1);
        o.set_log_errors(false);
        o.set_never_capture(true);
        if (auto re = std::make_unique<re2::RE2>(r, o); re->ok()) p_->re2 = std::move(re);
    }
#else
    (void)std_only;
#endif
}

TextRegex::~TextRegex() = default;

bool TextRegex::search(std::string_view s, bool* gave_up) const {
#ifdef VV_HAVE_RE2
    if (p_->re2)
        return p_->re2->Match({s.data(), s.size()}, 0, s.size(), re2::RE2::UNANCHORED, nullptr, 0);
#endif
    try {
        return std::regex_search(s.data(), s.data() + s.size(), p_->std_re);
    } catch (const std::regex_error&) {
        static std::atomic<bool> told{false};
        if (gave_up) *gave_up = true;
        else if (!told.exchange(true))
            std::fprintf(stderr, "vv: warning: a pattern is too complex for some values, which count as not matching\n");
        return false;
    }
}

bool TextRegex::linear() const {
#ifdef VV_HAVE_RE2
    return p_->re2 != nullptr;
#else
    return false;
#endif
}
