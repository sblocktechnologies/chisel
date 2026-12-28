#!/usr/bin/env python3
"""Regenerate tests/vt/recordings: real programs run on a pty of a fixed size
with scripted keystrokes. Nothing about the machine may end up in them: the
environment is minimal, HOME is a scratch directory, vim keeps no swap file
(its "found a swap file" message names the user and the host), the git history
and the `top` listing are invented. Usage: record.py [name ...]"""
import fcntl, os, pty, select, shutil, struct, sys, termios, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "tests", "vt", "recordings")
WORK = os.path.join(ROOT, "build", "record-work")
ENV = {"TERM": "xterm-256color", "PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "HOME": WORK, "LANG": "en_US.UTF-8",
       "CLICOLOR_FORCE": "1", "LESSHISTFILE": "-", "TZ": "UTC", "PS1": "demo$ ", "GIT_CONFIG_GLOBAL": "/dev/null",
       "BASH_SILENCE_DEPRECATION_WARNING": "1", "SHELL_SESSIONS_DISABLE": "1"}
SAMPLE = os.path.join(ROOT, "surface", "vt.h")


def record(name, argv, keys=(), sizes=((80, 24), (120, 40)), limit=200_000):
    """keys: strings to type, each after the program has been quiet for a bit."""
    for cols, rows in sizes:
        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(WORK)
            time.sleep(0.1)
            os.execvpe(argv[0], argv, ENV)
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        data, todo, deadline = b"", list(keys), time.time() + 30
        while time.time() < deadline and len(data) < limit:
            if select.select([fd], [], [], 0.5 if todo else 3)[0]:
                try: part = os.read(fd, 65536)
                except OSError: break
                if not part: break
                data += part
            elif todo: os.write(fd, todo.pop(0).encode())
            else: break
        os.close(fd)
        try: os.kill(pid, 9)
        except ProcessLookupError: pass
        os.waitpid(pid, 0)
        path = os.path.join(OUT, f"{name}.{cols}x{rows}.bin")
        open(path, "wb").write(data[:limit])
        print(f"{os.path.basename(path)}: {len(data[:limit])} bytes")


def python(code): return ["/usr/bin/python3", "-c", code]


COLORS = r"""
import sys
w = sys.stdout.write
for i in range(256): w(f"\x1b[48;5;{i}m{i:4d}\x1b[0m" + ("\n" if i % 16 == 15 else ""))
for r in range(4):
    for x in range(64): w(f"\x1b[48;2;{x*4};{r*64};{255-x*4}m\x1b[38:2::{255-x*4}:{x*4}:{r*64}m▀")
    w("\x1b[0m\n")
for a in ("1","2","3","4","4:2","4:3","5","7","8","9","1;3;4;9","53"): w(f"\x1b[{a}m[{a}]\x1b[0m ")
w("\n")
for i in list(range(30,38))+list(range(90,98)): w(f"\x1b[{i};{i+10 if i<90 else i-50}m {i} \x1b[1m {i} \x1b[m")
"""
UNICODE = r"""
print("CJK: 你好世界 こんにちは 안녕하세요 ｆｕｌｌ ﾊﾝｶｸ")
print("Emoji: 😀 🚀 🎉 ⌚ ✅ ❌ ⭐ plain ✔ ☂ →")
print("Marks: e\u0301 n\u0303 a\u0308\u0304 Zu\u0308rich नमस्ते")
print("Boxes: ┌──┬──┐ │ ├──┼──┤ ╔══╗ ░▒▓█ ▁▂▃▄▅▆▇")
print("Greek/Cyrillic: αβγδε Привет мир  Math: ∑∫√∞≠≤≥  Money: €£¥₿")
print("漢" * 130)
print("x" + "字" * 100)
print("mixed " + "aあ" * 60)
"""
WRAP = r"""
for n in (79, 80, 81, 119, 120, 121, 200, 400): print("".join(chr(33 + (i + n) % 94) for i in range(n)))
print("tab\tseparated\tcolumns\n1\t2\t3\n" + "word " * 60)
"""
PROGRESS = r"""
import sys, time
for i in range(0, 101, 5):
    sys.stdout.write(f"\r\x1b[K\x1b[32m{'#' * (i // 4):25}\x1b[0m {i:3d}%"); sys.stdout.flush()
print("\ndone")
for i in range(5): print(f"task {i} waiting")
for i in range(5): sys.stdout.write(f"\x1b[{5-i}A\r\x1b[2Ktask {i} \x1b[1;32mok\x1b[0m\x1b[{5-i}B\r")
"""
# Looks like macOS `top`, with invented numbers: the real one describes the machine.
TOP = r"""
import sys, time
w = sys.stdout.write
ROWS = [(412, 3.1, "48M", "sleeping"), (398, 12.4, "210M", "running"), (377, 0.0, "5216K", "sleeping"), (341, 0.4, "21M", "sleeping"),
        (305, 0.0, "2496K", "sleeping"), (260, 1.2, "113M", "sleeping"), (118, 0.0, "15M", "stuck"), (1, 0.2, "9872K", "sleeping")]
HEAD = ["Processes: 120 total, 2 running, 1 stuck, 117 sleeping, 640 threads", "Load Avg: 1.20, 1.10, 1.00  CPU usage: 10.0% user, 5.0% sys, 85.0% idle",
        "SharedLibs: 300M resident, 80M data, 60M linkedit.", "PhysMem: 6000M used (1200M wired, 0B compressor), 10G unused."]
if "live" not in sys.argv:
    print("\n".join(HEAD) + "\n\n%-6s %-4s %-5s %-8s" % ("PID", "%CPU", "MEM", "STATE"))
    for pid, cpu, mem, state in ROWS: print("%-6d %-4.1f %-5s %-8s" % (pid, cpu, mem, state))
    sys.exit()
w("\x1b[?1049h\x1b[1;24r\x1b[4l\x1b[?7h\x1b[?1h\x1b[H\x1b[2J")
for i, line in enumerate(HEAD): w(f"\x1b[{i + 1}d\r{line}")
w("\x1b[6d\rPID\x1b[6;21H\x1b[0;7m%CPU\x1b[6;39H\x1b[mMEM\x1b[6;58HSTATE")
for tick in range(4):
    w(f"\x1b[1;58H\x1b[K12:00:0{tick}")
    for i, (pid, cpu, mem, state) in enumerate(ROWS):
        w(f"\x1b[{i + 7}d\r{pid}\x1b[{i + 7};21H{cpu + tick * (i % 3) / 10:.1f}\x1b[K\x1b[{i + 7};39H{mem}\x1b[{i + 7};58H{state}")
    w("\x1b[5;1H"); sys.stdout.flush(); time.sleep(0.2)
w("\x1b[?1l\x1b[24;1H\x1b[J\x1b[?1049l")
"""

# Written by hand: sequences that are easy to get wrong, on 80x24. (No sixel:
# tmux draws it, Chisel ignores it.)
HANDWRITTEN = {
    "hand-regions": b"".join(b"line %d\r\n" % i for i in range(1, 24)) + b"\x1b[5;10r\x1b[10;1H\n\nnew\x1b[5;1H\x1bM\x1b[Mtop"
                    b"\x1b[7;3H\x1b[2Linserted\x1b[r\x1b[?6h\x1b[3;8r\x1b[?6l\x1b[8;1H\x1b[44m\n\x1b[0m\x1b[r\x1b[24;1Hend",
    "hand-wrap": b"x" * 80 + b"\ry" + b"\r\n" + b"a" * 79 + "\u4e2d".encode() + b"b" * 78 + "\u4e2d".encode() + b"\r\n"
                 + b"c" * 80 + b"\r\n" + b"d" * 81 + b"\x1b[?7l\x1b[10;78Habcdefg\x1b[?7h",
    "hand-box": b"\x1b(0lqqqqqqk\r\nx\x1b(B text \x1b(0x\r\nmqqqqqqj\x1b(B\r\n\x1b)0\x0etqqu\x0f plain\x1b[5;5H\x1b7\x1b[31m\x1b[10;10Hred\x1b8back",
    "hand-bce": b"\x1b[41m\x1b[2J\x1b[3;3H\x1b[42m\x1b[K\x1b[5;5H\x1b[1K\x1b[43m\x1b[7;7H\x1b[5X\x1b[45m\x1b[2L\x1b[1;1Habc\r\x1b[46m\x1b[2@\x1b[0m\x1b[24;1H\n\n",
    "hand-colons": b"\x1b[38:2::10:20:30mA\x1b[38:5:99mB\x1b[4:3mC\x1b[58:2::1:2:3mD\x1b[0;58;5;3;1mE\x1b[0m\x1b[38;2;1;2;3;48;5;7;3mF\x1b[m",
    "hand-strings": b"a\x1b]0;title\x07b\x1b]2;t2\x1b\\c\x1bP1$zjunk\x1b\\d\x1b_ignored\x1b\\e\x1b^pm\x1b\\f\x1b]8;;http://x\x07g\x1b]8;;\x07h\x1b[3\x18i\x1b[1;\n2Hj",
    "hand-alt": b"main screen\r\nsecond\x1b[?1049h\x1b[Halt text\x1b[5;5Hmore\x1b[?1049l third\x1b[?1049h\x1b[2;2Hfinal",
}

PROGRAMS = {
    "ls": lambda: record("ls", ["ls", "-laG", "/usr"]),
    "ls-columns": lambda: record("ls-columns", ["ls", "-GF", "/usr/bin"]),
    "vim": lambda: record("vim", ["vim", "-n", "-u", "NONE", "-N", "-c", "syntax on | set nu ruler hls", "vt.h"],
                          ["/VTCell\r", "5j", "ihello wide 世界 text\x1b", "yyp", "dd", ":split\r", "\x06", "\x15",
                           "Gonew line\x1b", ":set list\r", ":help\r"]),
    "vim-quit": lambda: record("vim-quit", ["vim", "-n", "-u", "NONE", "-N", "vt.h"], ["ix\x1b", "10j", ":q!\r"]),
    "less": lambda: record("less", ["less", "-R", "vt.h"], [" ", " ", "k", "k", "u", "/VT_WIDE\r", "n"]),
    "less-quit": lambda: record("less-quit", ["less", "vt.h"], [" ", "b", "G", "q"]),
    "top": lambda: record("top", python(TOP)),
    "top-live": lambda: record("top-live", python(TOP) + ["live"]),
    "git-log": lambda: record("git-log", ["git", "-C", os.path.join(WORK, "repo"), "--no-pager", "log", "--graph",
                                          "--color", "--stat", "--decorate", "--all"]),
    "git-diff": lambda: record("git-diff", ["git", "-C", os.path.join(WORK, "repo"), "-c", "core.pager=less -R",
                                            "log", "-p", "--color"], [" ", " ", "k"]),
    "man": lambda: record("man", ["man", "ls"], [" ", " ", "b", "/color\r"]),
    "zsh": lambda: record("zsh", ["zsh", "-f", "-i"],
                          ["autoload -Uz compinit; compinit -u -D; PS1='%F{green}demo%f %# '\r", "ls /usr/b\t", "\t",
                           "\x15echo one two three", "\x1b[D\x1b[D\x1b[D\x7f\x7fXY", "\x01# \x05 end\r",
                           "ls /usr/s\t\t", "\x03", "echo " + "long " * 40, "\x1b[A", "\x15", "\x12echo", "\x07",
                           "clear\r", "echo done\r"]),
    "bash": lambda: record("bash", ["bash", "--norc", "--noprofile", "-i"],
                           ["ls /usr/l\t\t", "\x15echo hello", "\x01\x1b[C\x1b[C\x0b", "\x19", "\r",
                            "printf 'a\\tb\\n'\r", "echo " + "wrap " * 30, "\x01", "zz", "\r"]),
    "emacs-like": lambda: record("nano", ["nano", "vt.h"], ["\x16", "typing", "\x0b", "\x17VTCell\r"]),
    "colors": lambda: record("colors", python(COLORS)),
    "unicode": lambda: record("unicode", python(UNICODE)),
    "wrap": lambda: record("wrap", python(WRAP)),
    "progress": lambda: record("progress", python(PROGRESS)),
    "python-repl": lambda: record("python-repl", ["/usr/bin/python3", "-q"], ["1+1\r", "print('x'*100)\r", "for i in range(3):\r", "  print(i)\r", "\r"]),
}


def make_repo():
    """A throwaway repository with an invented history: always the same commits."""
    import subprocess
    repo, clock = os.path.join(WORK, "repo"), [0]
    os.makedirs(repo)
    def git(*args):
        clock[0] += 60
        date = f"{1735732800 + clock[0]} +0000" # 2025-01-01 12:00 UTC
        env = dict(ENV, GIT_AUTHOR_NAME="Demo", GIT_AUTHOR_EMAIL="demo@example.com", GIT_AUTHOR_DATE=date,
                   GIT_COMMITTER_NAME="Demo", GIT_COMMITTER_EMAIL="demo@example.com", GIT_COMMITTER_DATE=date, TZ="UTC")
        subprocess.run(["git", *args], cwd=repo, env=env, check=True)
    def commit(name, text, message):
        with open(os.path.join(repo, name), "a") as f: f.write(text)
        git("add", ".")
        git("commit", "-qm", message)
    git("init", "-q", "-b", "main", ".")
    commit("recipe.txt", "flour\nwater\nsalt\nyeast\n", "Start a bread recipe")
    commit("steps.txt", "".join(f"{i}. wait\n" for i in range(1, 25)), "Write down the steps")
    commit("notes.txt", "Needs a hotter oven.\n", "Notes from the first loaf")
    git("checkout", "-q", "-b", "topic", "HEAD~1")
    for word in ("crème fraîche", "jalapeño"): commit("recipe.txt", f"tab\t{word}\n", f"Try {word}")
    git("checkout", "-q", "main")
    commit("steps.txt", "25. eat\n", "Add the last step")
    git("merge", "-q", "-m", "Merge topic", "topic")
    git("tag", "v1")


if __name__ == "__main__":
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK)
    os.makedirs(OUT, exist_ok=True)
    shutil.copy(SAMPLE, os.path.join(WORK, "vt.h"))
    make_repo()
    for name, data in HANDWRITTEN.items(): open(os.path.join(OUT, name + ".80x24.bin"), "wb").write(data)
    for name in sys.argv[1:] or PROGRAMS: PROGRAMS[name]()
    shutil.rmtree(WORK)
