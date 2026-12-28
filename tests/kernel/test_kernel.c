/* test_kernel.c: kernel tests without a window (`make test`).
 * Contract 6: every kind of crash in the surface is caught, the last good
 * surface comes back, and the shell and its output survive. */
#include "kernel.h"
#include <CoreFoundation/CoreFoundation.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { \
    bool ok_ = (cond); failures += !ok_; \
    printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
} while (0)

static char *screen(void) {
    static char text[1 << 18];
    text[0] = 0;
    GUARD("dump_text", K.surface->dump_text(text, sizeof text));
    return text;
}

static bool wait_text(const char *needle, double seconds) {
    for (double end = now_seconds() + seconds; now_seconds() < end;) {
        headless_pump(0.005);
        if (K.surface && strstr(screen(), needle)) return true;
    }
    return false;
}

static bool wait_surface(int version, double seconds) {
    for (double end = now_seconds() + seconds; now_seconds() < end;) {
        headless_pump(0.005);
        if (K.surface && K.surface_version == version) return true;
    }
    return false;
}

static void add_version(int n, const char *dylib) {
    char *to = strf("%s/build/live/surface.%d.dylib", K.home, n);
    copy_path(dylib, to);
    free(to);
}

static bool in_home(const char *name) {
    char *path = strf("%s/%s", K.home, name);
    bool yes = access(path, F_OK) == 0;
    free(path);
    return yes;
}

/* ---- PTYs --------------------------------------------------------------- */

/* A surface that only counts what it receives. */
static size_t got, zeros;
static uint8_t last[64];
static int exit_status = -1;
static void c_init(const ChiselHost *h, int w, int hh, float s, int r) { (void)h; (void)w; (void)hh; (void)s; (void)r; }
static void c_void(void) {}
static void c_resize(int w, int h, float s) { (void)w; (void)h; (void)s; }
static void c_focus(int f) { (void)f; }
static void c_key(const ChiselKey *k) { (void)k; }
static void c_mouse(const ChiselMouse *m) { (void)m; }
static void c_data(int id, const uint8_t *d, size_t n, int replay) {
    (void)id; (void)replay;
    got += n;
    for (size_t i = 0; i < n; i++) zeros += d[i] == '0';
    size_t k = n < 64 ? n : 64;
    memmove(last, last + k, 64 - k);
    memcpy(last + 64 - k, d + n - k, k);
}
static void c_exit(int id, int st) { (void)id; exit_status = st; }
static void c_frame(double t) { (void)t; }
static void c_agent(int k, const char *d, size_t n) { (void)k; (void)d; (void)n; }
static void c_notice(int l, const char *s) { (void)l; (void)s; }
static size_t c_dump(char *b, size_t n) { (void)b; (void)n; return 0; }
static const ChiselSurface counter = {CHISEL_API_VERSION, c_init, c_void, c_resize, c_focus, c_key, c_mouse,
                                     c_data, c_exit, c_frame, c_agent, c_notice, c_dump};

static void wait_exit(double seconds) {
    exit_status = -1;
    for (double end = now_seconds() + seconds; exit_status < 0 && now_seconds() < end;) headless_pump(0.01);
}

static int sh(const char *script) {
    const char *argv[] = {"/bin/sh", "-c", script, NULL};
    return pty_spawn(&(ChiselSpawn){.argv = argv, .cols = 80, .rows = 24});
}

static void test_ptys(void) {
    K.surface = &counter;
    int id = sh("exit 7");
    wait_exit(5);
    CHECK(exit_status == 7, "pty_exit reports the exit code (%d)", exit_status);
    CHECK(pty_list(&id, 1) == 0, "an exited PTY leaves the list");

    got = 0;
    id = sh("test \"$TERM/$COLORTERM/$TERM_PROGRAM\" = xterm-256color/truecolor/Chisel && test -n \"$LANG\"");
    wait_exit(5);
    CHECK(exit_status == 0, "TERM, COLORTERM, TERM_PROGRAM and LANG are set");

    /* 10 MB of output arrives complete; the log keeps the last 4 MB. */
    got = zeros = 0;
    id = sh("stty -opost; head -c 10000000 /dev/zero | tr '\\0' 0; printf END; read x");
    double start = now_seconds();
    while (got < 10000003 && now_seconds() < start + 30) headless_pump(0.002);
    CHECK(got == 10000003 && zeros == 10000000, "10 MB of output arrives whole (%zu bytes, %.2f s)", got, now_seconds() - start);
    got = 0;
    memset(last, 0, sizeof last);
    pty_replay(id);
    CHECK(got == 4u << 20 && !memcmp(last + 61, "END", 3), "replay returns the last 4 MB in order (%zu bytes)", got);
    pty_close(id);

    /* A 2 MB paste into a slow reader must not block, and must arrive whole. */
    char *big = malloc(2000000);
    for (int i = 0; i < 2000000; i++) big[i] = i % 64 == 63 ? '\n' : 'p';
    char *file = strf("%s/paste", K.home), *cmd = strf("stty raw -echo; echo go; sleep 0.3; head -c 2000000 > '%s'", file);
    got = 0;
    id = sh(cmd);
    while (got < 2) headless_pump(0.01);
    start = now_seconds();
    pty_write(id, big, 2000000);
    double blocked = now_seconds() - start;
    wait_exit(30);
    Buf b = {0};
    read_file(file, &b);
    CHECK(blocked < 0.05, "a 2 MB paste returns at once (%.1f ms)", blocked * 1000);
    CHECK(b.n == 2000000 && !memcmp(b.p, big, b.n), "the paste arrives whole (%zu bytes)", b.n);

    char cwd[1024] = "", name[64] = "";
    id = sh("cd /usr/lib; sleep 50; true");
    for (int i = 0; i < 200 && strcmp(name, "sleep"); i++) { headless_pump(0.01); pty_process(id, name, sizeof name); }
    pty_cwd(id, cwd, sizeof cwd);
    CHECK(!strcmp(cwd, "/usr/lib"), "pty_cwd (%s)", cwd);
    pid_t pid = pty_pid(id);
    pty_close(id);
    headless_pump(0.3);
    CHECK(kill(pid, 0) != 0, "pty_close ends the program");
    CHECK(sh("true") > 0, "PTYs still start");
    wait_exit(5);
    K.surface = NULL;
}

/* ---- raster ------------------------------------------------------------- */

static void test_raster(void) {
    K.width = 8;
    K.height = 4;
    uint8_t tex[2 * 2 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 0};
    K.host.atlas_upload(10, 10, 2, 2, tex);
    ChiselQuad q[] = {{.x = 0, .y = 0, .w = 2, .h = 1, .color = 0xff000080, .kind = CHISEL_QUAD_SOLID},
                     {.x = 4, .y = 1, .w = 2, .h = 2, .u = 10, .v = 10, .uw = 2, .vh = 2, .color = 0x112233ff, .kind = CHISEL_QUAD_GLYPH},
                     {.x = 6, .y = 1, .w = 2, .h = 2, .u = 10, .v = 10, .uw = 2, .vh = 2, .color = 0xffffffff, .kind = CHISEL_QUAD_IMAGE},
                     {.x = -5, .y = -5, .w = 5.4f, .h = 100, .color = 0x00ff00ff}}; /* ends before pixel 0's center */
    K.host.draw(q, 4, 0x000000ff);
    uint8_t *p = raster_frame();
#define PX(x, y) (p + ((y) * 8 + (x)) * 4)
    CHECK(PX(0, 0)[0] == 128 && PX(1, 0)[0] == 128 && PX(2, 0)[0] == 0 && PX(0, 1)[1] == 0, "SOLID blends and stays in its rect");
    CHECK(PX(4, 1)[0] == 0x11 && PX(4, 1)[2] == 0x33 && PX(5, 2)[0] == 0, "GLYPH tints by atlas alpha");
    CHECK(PX(6, 1)[0] == 255 && PX(7, 1)[1] == 255 && PX(6, 2)[2] == 255 && PX(7, 2)[0] == 0, "IMAGE copies atlas colors");
    free(p);
}

/* ---- the shortcuts file ---------------------------------------------------- */

static int read_shortcuts(const char *text, size_t n, Shortcut **list, Buf *problems) {
    char *path = strf("%s/shortcuts", K.home);
    FILE *f = fopen(path, "w");
    fwrite(text, 1, n, f);
    fclose(f);
    free(path);
    problems->n = 0;
    return shortcuts_read(list, problems);
}

static void test_shortcuts(void) {
    Shortcut *s;
    Buf bad = {0};
    int n = shortcuts_read(&s, &bad);
    CHECK(n == 3 && s[0].key == 'k' && s[0].mods == CHISEL_MOD_CMD && !strcmp(s[0].menu, "Claude") && s[2].key == 'v' && strstr(bad.p, "no such file"),
          "shortcuts: without a file, the minimal list");

    static const char good[] = "// a comment\r\n\r\n# One\r\n\r\ncmd-shift-d  Split (down)  (twice)\r\nctrl-alt-up\tUp\r\n\r\n\r\n"
                               "// between\r\n- Double-click, slowly   Do it  (now)\r\n#Two\r\n\r\nCmd-Plus Bigger\r\n- Drag\tMove\r\nshift-f5 (odd)";
    n = read_shortcuts(good, sizeof good - 1, &s, &bad);
    CHECK(n == 6 && bad.n == 0, "shortcuts: a CRLF file reads without complaints (%d, %s)", n, bad.p);
    CHECK(s[0].key == 'd' && s[0].mods == (CHISEL_MOD_CMD | CHISEL_MOD_SHIFT) && !strcmp(s[0].keys, "⇧⌘D") && !strcmp(s[0].label, "Split (down)") &&
          !strcmp(s[0].note, "twice"), "shortcuts: key, label and note");
    CHECK(s[1].key == CHISEL_KEY_UP && !strcmp(s[1].keys, "⌃⌥↑") && !strcmp(s[1].label, "Up") && !*s[1].note, "shortcuts: special keys, tabs");
    CHECK(!s[2].key && !strcmp(s[2].keys, "Double-click, slowly") && !strcmp(s[2].label, "Do it") && !strcmp(s[2].note, "now"), "shortcuts: a line to read");
    CHECK(!s[0].gap && !s[1].gap && s[2].gap && !s[3].gap, "shortcuts: blank lines are one separator, none at the start of a menu");
    CHECK(!strcmp(s[3].menu, "Two") && s[3].key == '+' && !strcmp(s[4].label, "Move") && !strcmp(s[5].label, "(odd)") && !strcmp(s[5].keys, "⇧F5"), "shortcuts: the second menu");

    Buf file = {0};
    buf_printf(&file, "cmd-a Early\n# M\ncmd-foo Unknown\ncmd-b\n- one space\n#\ncmd-c Orphan\n# M\ncmd-d Good\ncmd-e ");
    for (int i = 0; i < 100000; i++) buf_add(&file, "x", 1);
    buf_printf(&file, "\n\xff\xfe\x01\ncmd-f Last\n");
    n = read_shortcuts(file.p, file.n, &s, &bad);
    CHECK(n == 2 && !strcmp(s[0].label, "Good") && !strcmp(s[1].label, "Last"), "shortcuts: bad lines are skipped, the rest stays (%d)", n);
    CHECK(strstr(bad.p, "shortcuts:1:") && strstr(bad.p, "shortcuts:3: this line has an unknown key: cmd-foo") && strstr(bad.p, ":4:") && strstr(bad.p, ":5:") &&
          strstr(bad.p, ":6:") && strstr(bad.p, ":7:") && strstr(bad.p, ":10: this line is too long") && strstr(bad.p, ":11:") && bad.n < 1500, "shortcuts: each one is named");
    file.n = 0;
    buf_printf(&file, "# Many\n");
    for (int i = 0; i < 5000; i++) buf_printf(&file, "cmd-a A\n");
    CHECK(read_shortcuts(file.p, file.n, &s, &bad) == 300, "shortcuts: a huge file is cut");
    CHECK(read_shortcuts("\0\0\0", 3, &s, &bad) == 3 && read_shortcuts("nonsense\n", 9, &s, &bad) == 3, "shortcuts: a file with nothing usable gives the minimal list");
    char *path = strf("%s/shortcuts", K.home);
    unlink(path);
    free(path);
}

/* ---- contract 6: crashes ------------------------------------------------- */

static void test_crash(const char *what, uint32_t key, int version) {
    char *path = strf("build/live/surface.%d.dylib", version), *gone = strf("build/live/surface.%d.crashed", version);
    int id = 0, now = 0;
    pty_list(&id, 1);
    pid_t shell = pty_pid(id);
    surface_key(key, 0, NULL, 0);
    bool dropped = !K.surface;
    bool back = wait_surface(version - 1, 10);
    pty_list(&now, 1);
    CHECK(dropped && back, "%s: caught, surface %d replaced by %d", what, version, K.surface_version);
    CHECK(now == id && pty_pid(now) == shell && kill(shell, 0) == 0, "%s: the same shell is alive", what);
    CHECK(wait_text("mark5er", 3), "%s: earlier output is back", what);
    char *line = strf("echo n$((%d+0))w\n", version), *want = strf("n%dw", version);
    surface_type(line);
    CHECK(wait_text(want, 5), "%s: typing works", what);
    CHECK(!in_home(path) && in_home(gone), "%s: the crashed version is set aside", what);
    free(line);
    free(want);
    free(path);
    free(gone);
}

static void test_recovery(const char *stub, const char *crash) {
    K.width = 1600;
    K.height = 1000;
    pty_hangup_all();
    home_setup();
    CHECK(in_home("AGENTS.md") && in_home("Makefile") && in_home("chisel.h") && in_home("surface") &&
          in_home("bin/chisel") && in_home("shortcuts") && in_home("build/live/surface.1.dylib"), "first launch fills the user directory");
    add_version(1, stub);
    for (int n = 2; n <= 5; n++) add_version(n, crash);
    surface_start(false);
    char *slog = strf("%s/chisel.log", K.home);
    Buf hints = {0};
    read_file(slog, &hints);
    CHECK(hints.p && strstr(hints.p, "notice: Press ⌘K and ask Claude"), "the first launch says how to begin");
    CHECK(K.surface_version == 5, "launch picks the newest version (%d)", K.surface_version);
    surface_type("echo mark$((2+3))er\n");
    CHECK(wait_text("mark5er", 10), "the shell answers");
    test_crash("null pointer", CHISEL_KEY_F12, 5);
    test_crash("stack overflow", CHISEL_KEY_F10, 4);
    test_crash("abort", CHISEL_KEY_F9, 3);
    test_crash("endless loop", CHISEL_KEY_F11, 2);
    CHECK(in_home("crash.log"), "crash.log exists");
    char *log = strf("%s/crash.log", K.home);
    Buf b = {0};
    read_file(log, &b);
    CHECK(b.p && strstr(b.p, "in surface->key") && strstr(b.p, "key + "), "crash.log names the function");

    GUARD("shutdown", K.surface->shutdown());
    pty_hangup_all();
    K.surface = NULL;
    surface_start(true);
    CHECK(K.surface && K.surface_version == 0, "--safe runs the stock surface");
    pty_hangup_all();
}

/* If stock itself keeps crashing the app must stop, not loop. */
static void test_stock_loop(const char *exe, const char *crash) {
    char *res = strf("%s/res", K.home), *to = strf("%s/surface.dylib", res);
    mkdir(res, 0700);
    copy_path(crash, to);
    char *v = strf("CHISEL_RESOURCES=%s", res), *h = strf("CHISEL_HOME=%s/loop", K.home);
    const char *argv[] = {"/usr/bin/env", v, h, exe, "--stock-loop", NULL};
    Buf out = {0};
    double start = now_seconds();
    int rc = run_program(argv, NULL, 30, &out);
    CHECK(rc == 70, "a stock surface that keeps crashing ends the app (exit %d after %.1f s)", rc, now_seconds() - start);
    buf_free(&out);
}

/* The kernel behind its socket, for update.sh. CHISEL_EXE is the real binary. */
static volatile sig_atomic_t stopping;
static void on_term(int sig) { (void)sig; stopping = 1; }
static int serve(void) {
    kernel_init();
    K.exe = getenv("CHISEL_EXE");
    headless_init();
    guard_install(10);
    signal(SIGTERM, on_term);
    home_setup();
    if (!control_start()) return 1;
    surface_start(false);
    while (!stopping) headless_pump(0.01);
    pty_hangup_all();
    control_stop();
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "--serve")) return serve();
    if (argc > 1 && !strcmp(argv[1], "--stock-loop")) {
        kernel_init();
        headless_init();
        guard_install(3);
        home_setup();
        surface_start(true);
        for (int i = 0; i < 100; i++) { headless_pump(0.02); surface_key(CHISEL_KEY_F12, 0, NULL, 0); }
        return 0;
    }
    char dir[] = "/tmp/chisel-test-XXXXXX";
    mkdtemp(dir);
    setenv("CHISEL_HOME", dir, 1);
    char *exe = realpath(argv[0], NULL), *stub = realpath("build/stub.dylib", NULL), *crash = realpath("build/crash.dylib", NULL);
    kernel_init();
    headless_init();
    guard_install(3);
    test_ptys();
    test_raster();
    test_shortcuts();
    test_recovery(stub, crash);
    test_stock_loop(exe, crash);
    pty_hangup_all();
    const char *rm[] = {"/bin/rm", "-rf", dir, NULL};
    Buf out = {0};
    if (!failures) run_program(rm, "/", 10, &out);
    else printf("kept %s\n", dir);
    printf("%d kernel test%s failed.\n", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
