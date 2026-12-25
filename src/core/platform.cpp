// platform.cpp — the system calls whose POSIX and Windows forms differ:
// terminal size, path separators, globbing, temporary files, the environment,
// pipe detection, file mapping (vvjson::map_file) and the Windows console's
// modes. Everything else in vv uses the C / C++ standard library or the
// readers' libraries.
#include "internal.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <random>
#else
#include <fnmatch.h>
#include <sys/ioctl.h>
#endif

size_t last_separator(const std::string& path) {
#ifdef _WIN32
    return path.find_last_of("/\\");
#else
    return path.find_last_of('/');         // a backslash is part of a name
#endif
}

bool term_size(int fd, int* cols, int* rows) {
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    CONSOLE_SCREEN_BUFFER_INFO bi;
    if (h == INVALID_HANDLE_VALUE || !GetConsoleScreenBufferInfo(h, &bi)) return false;
    *cols = bi.srWindow.Right - bi.srWindow.Left + 1;
    if (rows) *rows = bi.srWindow.Bottom - bi.srWindow.Top + 1;
    return *cols > 0;
#else
    struct winsize ws{};
    if (ioctl(fd, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0) return false;
    *cols = ws.ws_col;
    if (rows) *rows = ws.ws_row;
    return true;
#endif
}

#ifdef _WIN32
// fnmatch(3) with no flags, for a platform without it: `*`, `?`, bracket
// expressions (`[a-z]`, `[!x]` / `[^x]`, a leading `]` as a member) and `\`
// escapes. Backtracks to the last `*` only, which is enough for one star
// class (no `**` semantics are needed).
static bool bracket_match(const char*& p, char c) {
    const char* q = p + 1;                       // past '['
    bool neg = *q == '!' || *q == '^';
    if (neg) ++q;
    bool hit = false;
    bool first = true;
    while (*q && (first || *q != ']')) {
        first = false;
        char lo = *q == '\\' && q[1] ? *++q : *q;
        char hi = lo;
        if (q[1] == '-' && q[2] && q[2] != ']') {
            q += 2;
            hi = *q == '\\' && q[1] ? *++q : *q;
        }
        if (lo <= c && c <= hi) hit = true;
        ++q;
    }
    if (*q != ']') return c == '[';              // no closing ']': a literal '['
    p = q;                                       // at ']'
    return hit != neg;
}
#endif

bool glob_match(const char* pattern, const char* name) {
#ifdef _WIN32
    const char* p = pattern;
    const char* s = name;
    const char* star_p = nullptr;
    const char* star_s = nullptr;
    while (*s) {
        if (*p == '*') { star_p = ++p; star_s = s; continue; }
        bool ok;
        const char* np = p;
        if (*p == '?') ok = true;
        else if (*p == '[') {
            if (bracket_match(np, *s)) ok = true;
            else { ok = false; if (*np != ']') np = p; }   // literal '[' failed
        } else if (*p == '\\' && p[1]) { ++np; ok = *np == *s; }
        else ok = *p && *p == *s;
        if (ok) { p = np + 1; ++s; continue; }
        if (!star_p) return false;
        p = star_p;
        s = ++star_s;
    }
    while (*p == '*') ++p;
    return *p == '\0';
#else
    return fnmatch(pattern, name, 0) == 0;
#endif
}

int make_temp_file(std::string* tmpl, int suffix_len) {
#ifdef _WIN32
    const size_t end = tmpl->size() - (size_t)suffix_len;
    if (end < 6 || tmpl->compare(end - 6, 6, "XXXXXX") != 0) { errno = EINVAL; return -1; }
    static const char kChars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    std::random_device rd;
    std::mt19937 gen(rd());
    for (int attempt = 0; attempt < 100; ++attempt) {
        for (size_t i = end - 6; i < end; ++i) (*tmpl)[i] = kChars[gen() % 36];
        int fd = _open(tmpl->c_str(), _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY,
                       _S_IREAD | _S_IWRITE);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    return -1;
#else
    return suffix_len > 0 ? mkstemps(tmpl->data(), suffix_len) : mkstemp(tmpl->data());
#endif
}

int open_scratch_file(std::string* path) {
    *path = temp_dir() + "/vv-scratch-XXXXXX";
    const int fd = make_temp_file(path);
    if (fd < 0) return fd;
#ifdef _WIN32
    spool_register(*path);       // an open file cannot be removed: at close, or at exit
#else
    ::unlink(path->c_str());     // the descriptor keeps it; the space returns at close
    path->clear();
#endif
    return fd;
}

void close_scratch_file(int fd, const std::string& path) {
    if (fd < 0) return;
#ifdef _WIN32
    _close(fd);
    if (!path.empty()) _unlink(path.c_str());
#else
    (void)path;
    ::close(fd);
#endif
}

bool write_at(int fd, const void* buf, size_t n, int64_t off) {
    const char* p = static_cast<const char*>(buf);
#ifdef _WIN32
    if (_lseeki64(fd, off, SEEK_SET) < 0) return false;
    while (n) {
        const int w = _write(fd, p, (unsigned)std::min<size_t>(n, size_t{1} << 30));
        if (w <= 0) { if (w == 0) errno = ENOSPC; return false; }
        p += w; n -= (size_t)w;
    }
#else
    while (n) {
        const ssize_t w = ::pwrite(fd, p, n, (off_t)off);
        if (w < 0) { if (errno == EINTR) continue; return false; }
        if (w == 0) { errno = ENOSPC; return false; }
        p += w; n -= (size_t)w; off += w;
    }
#endif
    return true;
}

bool read_at(int fd, void* buf, size_t n, int64_t off) {
    char* p = static_cast<char*>(buf);
#ifdef _WIN32
    if (_lseeki64(fd, off, SEEK_SET) < 0) return false;
    while (n) {
        const int r = _read(fd, p, (unsigned)std::min<size_t>(n, size_t{1} << 30));
        if (r <= 0) { if (r == 0) errno = EIO; return false; }
        p += r; n -= (size_t)r;
    }
#else
    while (n) {
        const ssize_t r = ::pread(fd, p, n, (off_t)off);
        if (r < 0) { if (errno == EINTR) continue; return false; }
        if (r == 0) { errno = EIO; return false; }   // the file ends before the range does
        p += r; n -= (size_t)r; off += r;
    }
#endif
    return true;
}

std::string temp_dir() {
    const char* d = std::getenv("TMPDIR");
    std::string s = d && *d ? d : "";
#ifdef _WIN32
    if (s.empty()) {
        std::error_code ec;
        s = std::filesystem::temp_directory_path(ec).generic_string();
    }
#endif
    if (s.empty()) s = "/tmp";
#ifdef _WIN32
    std::replace(s.begin(), s.end(), '\\', '/');   // one separator in the paths vv prints
#endif
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

void set_env(const char* name, const char* value, bool overwrite) {
#ifdef _WIN32
    if (!overwrite && std::getenv(name)) return;
    _putenv_s(name, value);
#else
    setenv(name, value, overwrite ? 1 : 0);
#endif
}

bool path_is_pipe(const std::string& path) {
#ifdef _WIN32
    (void)path;   // named pipes (\\.\pipe\…) are not read by name
    return false;
#else
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return false;
    return S_ISFIFO(st.st_mode) || S_ISCHR(st.st_mode) || S_ISSOCK(st.st_mode);
#endif
}

int stderr_mute() {
    std::fflush(stderr);
#ifdef _WIN32
    const int saved = _dup(_fileno(stderr));
    const int null = _open("NUL", _O_WRONLY);
    if (saved < 0 || null < 0) { if (saved >= 0) _close(saved); if (null >= 0) _close(null); return -1; }
    _dup2(null, _fileno(stderr));
    _close(null);
#else
    const int saved = ::dup(STDERR_FILENO);
    const int null = ::open("/dev/null", O_WRONLY);
    if (saved < 0 || null < 0) { if (saved >= 0) ::close(saved); if (null >= 0) ::close(null); return -1; }
    ::dup2(null, STDERR_FILENO);
    ::close(null);
#endif
    return saved;
}

void stderr_unmute(int saved) {
    if (saved < 0) return;
    std::fflush(stderr);
#ifdef _WIN32
    _dup2(saved, _fileno(stderr));
    _close(saved);
#else
    ::dup2(saved, STDERR_FILENO);
    ::close(saved);
#endif
}

void init_console() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    for (DWORD which : {STD_OUTPUT_HANDLE, STD_ERROR_HANDLE}) {
        HANDLE h = GetStdHandle(which);
        DWORD mode = 0;
        if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
            SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

#ifdef _WIN32
namespace vvjson {

std::string map_file(const std::string& path, void** view, size_t* size) {
    *view = nullptr;
    *size = 0;
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return "Cannot open '" + path + "'";
    LARGE_INTEGER n;
    if (!GetFileSizeEx(f, &n)) { CloseHandle(f); return "Cannot stat '" + path + "'"; }
    if (n.QuadPart == 0) { CloseHandle(f); return ""; }
    HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(f);   // the mapping keeps the file open
    if (!m) return "Cannot map '" + path + "'";
    void* v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(m);   // the view keeps the mapping alive
    if (!v) return "Cannot map '" + path + "'";
    *view = v;
    *size = (size_t)n.QuadPart;
    return "";
}

void unmap_file(void* view) {
    if (view) UnmapViewOfFile(view);
}

}  // namespace vvjson
#endif

MappedFile::~MappedFile() {
    vvjson::map_guard_remove(guard_);
#ifdef _WIN32
    vvjson::unmap_file(view_);
#else
    if (view_) munmap(view_, size_);
#endif
}

std::string MappedFile::open(const std::string& path) {
#ifdef _WIN32
    return vvjson::map_file(path, &view_, &size_);
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return "Cannot open '" + path + "': " + std::strerror(errno);
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        ::close(fd);
        return "Cannot stat '" + path + "'";
    }
    size_ = (size_t)st.st_size;
    if (size_ > 0) {
        void* m = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m == MAP_FAILED) {
            ::close(fd);
            size_ = 0;
            return "Cannot map '" + path + "': " + std::strerror(errno);
        }
        view_  = m;
        guard_ = vvjson::map_guard_add(m, size_);
    }
    ::close(fd);
    return "";
#endif
}

bool MappedFile::truncated() const {
#ifdef _WIN32
    return false;   // Windows does not truncate a mapped file
#else
    return guard_ >= 0 && vvjson::g_map_guard[guard_].hit.load() != 0;
#endif
}

bool stdout_reader_gone(int why) {
#ifdef _WIN32
    // The C runtime reports ERROR_NO_DATA, the pipe closing as it is written
    // to, as EINVAL.
    if (why == EINVAL && GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE) return true;
#endif
    return why == EPIPE;
}
