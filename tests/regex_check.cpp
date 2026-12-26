// SPDX-License-Identifier: MIT
// tests/run_tests.sh: TextRegex gives std::regex's answer for every pattern
// RE2 runs. Random patterns (fixed seed) and a list of written ones, each on
// random byte strings. Prints the patterns that differ; "N patterns, M by RE2".
// Left out with libc++: \b and \B, which it gets wrong at the ends of a text
// (\B matches in "1"), and the texts it gives up on.
#include "internal.hpp"

#include <cstdio>
#include <random>

static std::mt19937 rng(20261225);
static int below(int n) { return (int)(rng() % (unsigned)n); }
template <size_t N> static std::string pick(const char* const (&a)[N]) { return a[below((int)N)]; }

static std::string set_member() {
    static const char* const k[] = {"a", "b", "A", "0-9", "a-c", "A-Z", "\\d", "\\w", "\\s", "_", ".", "-", "\\-", "\\.",
                                    "[", "\\]", "^", "$", " ", "\\t", "\\n", "|", "(", "+", "\\D", "\\S", "a-", ",-/", "\xc3\xa9"};
    return pick(k);
}
static std::string expr(int depth);
static std::string atom(int depth) {
    static const char* const k[] = {"a", "b", "c", "A", "0", "1", "_", " ", ".", ".", "\\d", "\\D", "\\w", "\\W", "\\s", "\\S",
                                    "\\b", "\\B", "^", "$", "\\.", "\\t", "\\n", "\\r", "\\v", "\\f", "-", "\\-", ",", "\\/", "\\\\", "\\$",
                                    "\xc3\xa9", "\xc5\xbc", "\\x41", "\\u0061", "\\cA", "\\0", "(?=a)", "(?!b)", "]", "}", ":", "\""};
    const int r = below(10);
    if (r < 7 || depth > 2) return pick(k);
    if (r < 9) {
        std::string s = below(3) ? "[" : "[^";
        for (int n = below(4) + (below(20) ? 1 : 0); n > 0; --n) s += set_member();
        return s + "]";
    }
    return (below(2) ? "(" : "(?:") + expr(depth + 1) + ")";
}
static std::string expr(int depth) {
    static const char* const q[] = {"*", "+", "?", "{2}", "{1,2}", "{2,}", "*?", "+?", "??"};
    std::string s;
    for (int n = 1 + below(4); n > 0; --n) {
        s += atom(depth);
        if (below(3) == 0) s += pick(q);
    }
    if (below(5) == 0) s += "|" + (below(8) ? expr(depth + 1) : std::string());
    return s;
}
static std::string text() {
    static const char k[] = "aabbccABZ019__  ..,-+/\\$^[](){}|:\"\t\n\r\v\f\0\xc3\xa9\xc5\xbc\xff\x80";
    std::string s;
    for (int n = below(14); n > 0; --n) s += k[below((int)sizeof k - 1)];
    return s;
}

int main() {
    std::vector<std::string> pats = {"", "a|", "|", "()", "^$", "$^", "a$|^b", "(a)(b)\\2", "(?=ab)", "[[:alpha:]]+", "[[.a.]]", "x{0}", "a{1001}",
                                     "(a*)*b", "(a|ab)(c|bcd)(d*)", "[-a]", "[a-]", "[^-a]", "[a\\-c]", "[\\w-]", "[]", "[^]", "\\bG\\b",
                                     "^chr[0-9XY]+$", "TP53|BRCA[12]", "protein_coding", "ENSG0+1.*\\.\\d+", "\\S+\\s\\S+", ".", "^.$", "^.{3}$"};
    const size_t written = pats.size();
    while (pats.size() < written + 20000) pats.push_back(expr(0));
    int64_t used = 0, valid = 0, bad = 0;
    for (const std::string& p : pats) {
        std::unique_ptr<TextRegex> std_re, re;
        try { std_re = std::make_unique<TextRegex>(p, true); } catch (const std::regex_error&) { continue; }
        re = std::make_unique<TextRegex>(p);
        ++valid;
        if (!re->linear()) continue;
#ifdef _LIBCPP_VERSION
        if (p.find("\\b") != p.npos || p.find("\\B") != p.npos) continue;
#endif
        ++used;
        for (int i = 0; i < 40; ++i) {
            const std::string t = text();
            bool gave_up = false;
            const bool a = std_re->search(t, &gave_up), b = re->search(t);
            if (a == b || gave_up) continue;
            if (++bad <= 20) {
                std::printf("differs: '%s' on", p.c_str());
                for (const unsigned char c : t) std::printf(" %02x", c);
                std::printf(": std %d, RE2 %d\n", a, b);
            }
            break;
        }
    }
    std::printf("%lld patterns, %lld by RE2, %lld differ\n", (long long)valid, (long long)used, (long long)bad);
    return bad != 0;
}
