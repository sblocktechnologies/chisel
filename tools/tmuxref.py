"""Render bytes with tmux and compare the result with vtdump.

One detached tmux server on a private socket holds one pane. A helper process
in the pane writes each case to its terminal, then asks for the cursor position:
when the answer arrives, tmux has processed everything before it. The screen is
then read back with capture-pane through a control-mode client."""
import os, re, socket, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VTDUMP = os.path.join(ROOT, "build", "tools", "vtdump")

# Leave the alternate screen and reset (saved cursors too) before a case; cancel an unfinished
# sequence after it.
BEFORE = b"\x18\x1b[?1049l\x1bc\x1b7\x1b[?1049h\x1b[?1049l"
AFTER = b"\x18"
CURSOR_REPORT = re.compile(rb"\x1b\[\d+;\d+R")

# DEC line drawing for 0x5f..0x7e; capture-pane -e brackets it with SO and SI.
GRAPHICS = "\u00a0◆▒␉␌␍␊°±␤␋┘┐┌└┼⎺⎻─⎼⎽├┤┴┬│≤≥π≠£·"
BLANK = (0, 0, 0)  # fg, bg, attrs as in VTCell
SGR_ON = {1: 1, 2: 2, 3: 4, 5: 1 << 6, 7: 1 << 7, 8: 1 << 8, 9: 1 << 9, 53: 1 << 10}
SGR_OFF = {22: 3, 23: 4, 24: 7 << 3, 25: 1 << 6, 27: 1 << 7, 28: 1 << 8, 29: 1 << 9, 55: 1 << 10}


def read_exact(sock, n):
    data = b""
    while len(data) < n:
        part = sock.recv(n - len(data))
        if not part: raise EOFError
        data += part
    return data


def pane_helper(path):
    """Runs inside the tmux pane."""
    import tty
    tty.setraw(0)
    sock = socket.socket(socket.AF_UNIX)
    sock.connect(path)
    while True:
        try: size, = struct.unpack("<I", read_exact(sock, 4))
        except EOFError: return
        data = read_exact(sock, size)
        expected = data.count(b"\x1b[6n") + 1
        data = BEFORE + data + AFTER + b"\x1b[6n"
        while data: data = data[os.write(1, data):]
        replies = b""
        while len(CURSOR_REPORT.findall(replies)) < expected: replies += os.read(0, 4096)
        sock.sendall(b".")


class Tmux:
    def __init__(self):
        self.name = f"chisel-difftest-{os.getpid()}"
        path = os.path.join(ROOT, "build", f"{self.name}.sock")
        listener = socket.socket(socket.AF_UNIX)
        listener.bind(path)
        listener.listen(1)
        listener.settimeout(10)
        env = {k: v for k, v in os.environ.items() if k not in ("TMUX", "TMUX_PANE")}
        self.client = subprocess.Popen(
            ["tmux", "-L", self.name, "-f", "/dev/null", "-C", "new-session", "-x", "80", "-y", "24",
             f"exec '{sys.executable}' '{os.path.abspath(__file__)}' '{path}'"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)
        try:
            self.pane, _ = listener.accept()
            self.pane.settimeout(20)
        finally:
            listener.close()
            os.unlink(path)
        self.read_answer()  # new-session's own
        self.command("refresh-client -f no-output")
        self.command("set -g window-size manual")
        self.command("set -g status off")
        self.size = None

    def read_answer(self):
        lines, inside = [], False
        for line in self.client.stdout:
            line = line.rstrip(b"\n")
            if not inside: inside = line.startswith(b"%begin ")
            elif line.startswith(b"%end "): return lines
            elif line.startswith(b"%error "): raise RuntimeError(f"tmux: {lines}")
            else: lines.append(line)
        raise EOFError("tmux exited")

    def command(self, text):
        self.client.stdin.write(text.encode() + b"\n")
        self.client.stdin.flush()
        return self.read_answer()

    def render(self, data, cols, rows):
        """Returns ((row, col), rows) where a row is a list of (char, style)."""
        if self.size != (cols, rows):
            self.command(f"resize-window -x {cols} -y {rows}")
            self.size = (cols, rows)
        self.pane.sendall(struct.pack("<I", len(data)) + data)
        read_exact(self.pane, 1)
        y, x = map(int, self.command("display-message -p '#{cursor_y} #{cursor_x}'")[0].split())
        return (y, min(x, cols - 1)), parse_capture(self.command("capture-pane -p -e -N"))

    def close(self):
        path = self.command("display-message -p '#{socket_path}'")[0].decode()
        subprocess.run(["tmux", "-L", self.name, "kill-server"], stderr=subprocess.DEVNULL)
        self.client.wait()
        if os.path.exists(path): os.unlink(path)  # tmux leaves its socket behind


def apply_sgr(params, style):
    fg, bg, attrs = style
    items = [[int(v or 0) for v in item.split(":")] for item in params.split(";")]
    i = 0
    while i < len(items):
        item, p = items[i], items[i][0]
        if p in (38, 48, 58):
            if len(item) == 1:  # 38;5;n or 38;2;r;g;b
                count = 3 if items[i + 1][0] == 5 else 5
                item = [v[0] for v in items[i:i + count]]
                i += count - 1
            color = 0x1000000 | item[2] if item[1] == 5 else \
                0x2000000 | item[-3] << 16 | item[-2] << 8 | item[-1]
            if p == 38: fg = color
            if p == 48: bg = color
        elif item == [5, 3]: attrs |= SGR_ON[53]  # capture-pane writes 53 as 5:3
        elif p == 0: fg, bg, attrs = BLANK
        elif p == 4: attrs = attrs & ~(7 << 3) | (item[1] if len(item) > 1 else 1) << 3
        elif p in SGR_ON: attrs |= SGR_ON[p]
        elif p in SGR_OFF: attrs &= ~SGR_OFF[p]
        elif p == 39: fg = 0
        elif p == 49: bg = 0
        elif p == 59: pass
        elif 30 <= p <= 37: fg = 0x1000000 | p - 30
        elif 40 <= p <= 47: bg = 0x1000000 | p - 40
        elif 90 <= p <= 97: fg = 0x1000000 | p - 82
        elif 100 <= p <= 107: bg = 0x1000000 | p - 92
        else: raise ValueError(f"unexpected SGR {params} from tmux")
        i += 1
    return fg, bg, attrs


CAPTURE_TOKEN = re.compile(r"\x1b\[([\d;:]*)m|\x1b\]8;.*?\x1b\\|(\x0e)|(\x0f)|(.)", re.S)


def parse_capture(lines):
    style, graphics, out = BLANK, False, []
    for line in lines:
        row = []
        for m in CAPTURE_TOKEN.finditer(line.decode("utf-8", "replace")):
            if m[1] is not None: style = apply_sgr(m[1], style)
            elif m[2]: graphics = True
            elif m[3]: graphics = False
            elif m[4]:
                c = m[4]
                if graphics and 0x5f <= ord(c) <= 0x7e: c = GRAPHICS[ord(c) - 0x5f]
                row.append((c, style))
        out.append(row)
    return out


class Vtdump:
    def __init__(self):
        self.p = subprocess.Popen([VTDUMP, "--serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def render(self, data, cols, rows, check=False):
        """Returns ((row, col), rows, reason); a row is a list of (text, style)
        and reason names a known tmux difference the bytes run into."""
        data = BEFORE + data
        self.p.stdin.write(b"%d %d %d %d\n" % (cols, rows, check, len(data)) + data)
        self.p.stdin.flush()
        y, x, _, reason = self.p.stdout.readline().decode().split(None, 3)
        grid = []
        for _ in range(rows):
            row = []
            for cell in self.p.stdout.readline().split():
                text, fg, bg, attrs = cell.split(b":")
                row.append((bytes.fromhex(text.decode()).decode("utf-8", "replace"),
                            (int(fg, 16), int(bg, 16), int(attrs, 16))))
            grid.append(row)
        reason = reason.strip()
        return (int(y), int(x)), grid, None if reason == "-" else reason

    def close(self):
        self.p.stdin.close()
        self.p.wait()


TAIL, STYLE_MASK = 1 << 12, ~(3 << 11)


def first_difference(theirs, ours, x=0, i=0):
    """Column of the first differing cell in a row, or None. theirs is tmux's
    list of characters, ours vtdump's list of cells."""
    while x < len(ours):
        text, (fg, bg, attrs) = ours[x]
        if attrs & TAIL:
            x += 1
            continue
        if i < len(theirs) and theirs[i][0] == "\t":
            # tmux keeps a tab over blank cells as one character. Its width
            # depends on the tab stops, so try each one.
            end = x
            while end < len(ours) and ours[end][0] == " ":
                end += 1
                if first_difference(theirs, ours, end, i + 1) is None: return None
            return x
        if i >= len(theirs):
            if text != " " or (fg, bg, attrs) != BLANK: return x
        elif "".join(c for c, _ in theirs[i:i + len(text)]) != text or \
                theirs[i][1] != (fg, bg, attrs & STYLE_MASK):
            return x
        else: i += len(text)
        x += 1
    return None if i >= len(theirs) else len(ours)


def compare(tmux, vtdump, data, cols, rows, check=False):
    """Returns (differences as text or None, reason)."""
    our_cursor, ours, reason = vtdump.render(data, cols, rows, check)
    if reason: return None, reason
    their_cursor, theirs = tmux.render(data, cols, rows)
    out = []
    for y in range(rows):
        row = theirs[y] if y < len(theirs) else []
        x = first_difference(row, ours[y])
        if x is None: continue
        out.append(f"row {y} differs from col {x}")
        out.append(f"  tmux   {''.join(c for c, _ in row).rstrip()!r}")
        out.append(f"  chisel {''.join(c for c, _ in ours[y]).rstrip()!r}")
        if x < len(ours[y]): out.append(f"  chisel cell {ours[y][x]}, tmux near {row[x:x + 1]}")
    if our_cursor != their_cursor: out.append(f"cursor (row, col): tmux {their_cursor}, chisel {our_cursor}")
    return "\n".join(out) or None, None


if __name__ == "__main__":
    pane_helper(sys.argv[1])
