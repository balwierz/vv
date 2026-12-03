#!/usr/bin/env python3
"""A signal ends the viewer in the middle of a read, with the terminal restored.

The viewer blocks SIGINT / SIGTERM / SIGHUP while it draws and delivers them
during reader calls, where the handler leaves the terminal with one write()
and tcsetattr() instead of endwin(). VV_TUI_READ_DELAY_MS=5000 holds every
reader call open for five seconds, so the first paint is still inside its
first read when the signal is sent, 0.3 s after the alternate screen is
entered. For each of SIGINT, SIGTERM and SIGHUP:

  1. the process ends by that signal within 2 s (not after the read);
  2. the alternate screen is left (rmcup) and the cursor shown again;
  3. the terminal is back in canonical, echoing mode.

Usage: tui_sigint_read_check.py <vv-binary> <file>
Exit 0 on success, 1 on failure (with a diagnostic on stderr).
"""
import fcntl
import os
import pty
import select
import signal
import struct
import sys
import termios
import time

SMCUP = b"\x1b[?1049h"
RMCUP = b"\x1b[?1049l"
CNORM = b"\x1b[?25h"


def one(binary, path, sig):
    pid, fd = pty.fork()
    if pid == 0:
        os.environ["TERM"] = "xterm-256color"
        os.environ["VV_TUI_READ_DELAY_MS"] = "5000"
        try:
            os.execvp(binary, [binary, path])
        except Exception:
            os._exit(127)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
    buf = bytearray()

    def pump(until, limit):
        deadline = time.time() + limit
        while time.time() < deadline and not until():
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                try:
                    d = os.read(fd, 65536)
                except OSError:
                    return
                if not d:
                    return
                buf.extend(d)

    pump(lambda: SMCUP in buf, 5.0)
    if SMCUP not in buf:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        return "the viewer did not start"
    pump(lambda: False, 0.3)              # inside the first read's five seconds
    if b"Row 1-" in buf:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        return "the first read was not held open: the table is already drawn"
    sent = time.time()
    os.kill(pid, sig)
    status = None
    while time.time() - sent < 4.0:
        pump(lambda: False, 0.05)
        done, st = os.waitpid(pid, os.WNOHANG)
        if done:
            status = st
            break
    took = time.time() - sent
    if status is None:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        return "still running %.1f s after the signal" % took
    pump(lambda: False, 0.2)
    if not os.WIFSIGNALED(status) or os.WTERMSIG(status) != sig:
        return "ended with status %#x, not by signal %d" % (status, sig)
    if took > 2.0:
        return "ended %.1f s after the signal" % took
    if RMCUP not in buf or CNORM not in buf[buf.rfind(SMCUP):]:
        return "the alternate screen was not left or the cursor not shown"
    try:
        lflag = termios.tcgetattr(fd)[3]
    except termios.error:
        return ""                         # the pty is gone with its last process
    if not (lflag & termios.ECHO and lflag & termios.ICANON):
        return "the terminal was left without echo / canonical mode"
    return ""


def main():
    if len(sys.argv) != 3:
        print("usage: tui_sigint_read_check.py <vv-binary> <file>", file=sys.stderr)
        return 2
    rc = 0
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        why = one(sys.argv[1], sys.argv[2], sig)
        if why:
            sys.stderr.write("tui_sigint_read: %s: %s\n" % (signal.Signals(sig).name, why))
            rc = 1
    if rc == 0:
        print("tui_sigint_read: 3 signals end a read with the terminal restored")
    return rc


if __name__ == "__main__":
    sys.exit(main())
