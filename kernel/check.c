/* check.c: the headless host, the contracts every surface must pass
 * (`chisel check`), and `chisel render`. The contracts drive a surface the way
 * the app does, with real PTYs but no window. */
#include "kernel.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WIDTH 1600
#define HEIGHT 1000

/* What the surface did since the last fresh start. */
static struct {
    int spawns, spawns_in_init, resizes, cols, rows, width_px, replays, writes, writes_in_replay, draws, agents;
    int pty;
    bool in_init, in_replay, fake_pty;
    double first_draw;
    char *prompt;
} seen;
static ChiselHost real;   /* the kernel's own functions, behind the recording ones */
static char *clipboard;
static Buf why;          /* why the current contract failed */
static bool crashed;

/* ---- headless host ------------------------------------------------------ */

static int h_spawn(const ChiselSpawn *s) {
    seen.spawns++;
    seen.spawns_in_init += seen.in_init;
    seen.cols = s->cols;
    seen.rows = s->rows;
    if (seen.fake_pty) return seen.pty = 1;
    /* Always the same plain shell, so that contracts do not depend on dotfiles. */
    const char *argv[] = {"/bin/sh", NULL};
    const char *env[] = {"TERM=xterm-256color", "PS1=$ ", "ENV", "BASH_ENV", "PROMPT_COMMAND", "HISTFILE", NULL};
    ChiselSpawn plain = {.argv = argv, .cwd = K.home, .cols = s->cols, .rows = s->rows};
    return seen.pty = pty_spawn_env(&plain, env);
}
static int h_list(int *ids, int cap) {
    if (!seen.fake_pty) return real.pty_list(ids, cap);
    if (cap > 0 && seen.pty) ids[0] = seen.pty;
    return cap > 0 && seen.pty;
}
static void h_write(int id, const void *d, size_t n) {
    seen.writes++;
    seen.writes_in_replay += seen.in_replay;
    real.pty_write(id, d, n);
}
static void h_resize(int id, int cols, int rows, int wpx, int hpx) {
    seen.resizes++;
    seen.cols = cols;
    seen.rows = rows;
    seen.width_px = wpx;
    real.pty_resize(id, cols, rows, wpx, hpx);
}
static void h_replay(int id) {
    seen.replays++;
    seen.in_replay = true;
    real.pty_replay(id);
    seen.in_replay = false;
}
static int h_agent(const char *prompt);
static int h_agent_in(const char *prompt, const char *session) { (void)session; return h_agent(prompt); }
static void h_draw(const ChiselQuad *q, int n, uint32_t clear) {
    if (!seen.draws++) seen.first_draw = now_seconds();
    real.draw(q, n, clear);
}
static int h_agent(const char *prompt) {
    seen.agents++;
    free(seen.prompt);
    seen.prompt = strdup(prompt ? prompt : "");
    return 0;
}
static void h_none(void) {}
static int h_zero(void) { return 0; }
static void h_string(const char *s) { (void)s; }
static void h_clip_set(const char *s) { free(clipboard); clipboard = strdup(s); }
static char *h_clip_get(void) { return clipboard ? strdup(clipboard) : NULL; }
static double h_frozen(void) { return 1000; }

void headless_init(void) {
    K.width = WIDTH;
    K.height = HEIGHT;
    K.focused = true;
    K.host.set_title = K.host.open_url = h_string;
    K.host.bell = K.host.quit = h_none;
    K.host.clipboard_set = h_clip_set;
    K.host.clipboard_get = h_clip_get;
}

void headless_pump(double seconds) {
    double end = now_seconds() + seconds;
    do {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.002, true);
        if (K.frame_wanted) frame_run();
    } while (now_seconds() < end);
}

static void on_crash(void) {
    crashed = true;
    buf_printf(&why, "the surface crashed: ");
    guard_describe(&why);
}

static void record_calls(void) {
    headless_init();
    real = K.host;
    K.host.pty_spawn = h_spawn;
    K.host.pty_list = h_list;
    K.host.pty_write = h_write;
    K.host.pty_resize = h_resize;
    K.host.pty_replay = h_replay;
    K.host.draw = h_draw;
    K.host.agent_start = h_agent;
    K.host.agent_start_in = h_agent_in;
    K.host.agent_stop = K.host.reload = h_none;
    K.host.agent_running = h_zero;
    K.crashed = on_crash;
}

/* ---- helpers for contracts ---------------------------------------------- */

static const char *dylib;

static bool fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static bool fail(const char *fmt, ...) {
    va_list ap;
    char *s = NULL;
    va_start(ap, fmt);
    vasprintf(&s, fmt, ap);
    va_end(ap);
    if (!crashed) buf_printf(&why, "%s\n", s); /* a crash explains itself */
    free(s);
    return false;
}

static char *screen(void) {
    size_t cap = 1 << 18;
    char *text = calloc(1, cap);
    GUARD("dump_text", K.surface->dump_text(text, cap));
    text[cap - 1] = 0;
    return text;
}

static bool on_screen(const char *needle) {
    char *text = screen();
    bool found = strstr(text, needle) != NULL;
    free(text);
    return found;
}

static bool wait_for(const char *needle, double timeout) {
    double end = now_seconds() + timeout;
    while (!crashed && now_seconds() < end) {
        headless_pump(0.004);
        if (on_screen(needle)) return true;
    }
    return false;
}

static bool load_and_init(int reloaded) {
    const ChiselSurface *s = surface_load(dylib, &why);
    if (!s) return false;
    input_reset();
    K.surface = s;
    seen.in_init = true;
    GUARD("init", K.surface->init(&K.host, K.width, K.height, K.scale, reloaded));
    seen.in_init = false;
    GUARD("focus", K.surface->focus(1));
    return !crashed;
}

/* Every contract starts with a new copy of the surface and no shells. */
static bool fresh(void) {
    GUARD("shutdown", K.surface->shutdown());
    pty_hangup_all();
    state_clear();
    K.surface = NULL;
    K.width = WIDTH;
    K.height = HEIGHT;
    bool fake = seen.fake_pty;
    free(seen.prompt);
    memset(&seen, 0, sizeof seen);
    seen.fake_pty = fake;
    crashed = false;
    why.n = 0;
    return load_and_init(0);
}

static bool fresh_shell(void) {
    if (!fresh()) return false;
    if (seen.spawns_in_init != 1) return fail("init must call pty_spawn once; it did %d times", seen.spawns_in_init);
    if (!wait_for("$", 5)) return fail("the shell's prompt never appeared in dump_text");
    return true;
}

/* ---- contracts ----------------------------------------------------------- */

static bool contract_shell(void) {
    if (!fresh_shell()) return false;
    surface_type("echo sl$((40+2))ate\n");
    if (!wait_for("sl42ate", 5)) return fail("typed `echo sl$((40+2))ate` + Enter; `sl42ate` never appeared in dump_text");
    surface_type("sleep 100\n");
    char name[64] = "";
    for (double end = now_seconds() + 5; strcmp(name, "sleep") && now_seconds() < end && !crashed;) {
        headless_pump(0.01);
        pty_process(seen.pty, name, sizeof name);
    }
    if (strcmp(name, "sleep")) return fail("typed `sleep 100` + Enter, but sleep is not running");
    surface_key('c', CHISEL_MOD_CTRL, NULL, 0);
    surface_type("echo af$((2+3))er\n");
    if (!wait_for("af5er", 5)) return fail("Ctrl-C did not stop `sleep 100`: the next command never ran");
    return true;
}

static bool contract_output(void) {
    if (!fresh_shell()) return false;
    surface_type("echo vis$((4+4))ble\n");
    if (!wait_for("vis8ble", 5)) return fail("command output is missing from dump_text");
    int draws = seen.draws;
    frame_run();
    if (crashed) return false;
    if (seen.draws != draws + 1) return fail("frame must call draw exactly once; it did %d times", seen.draws - draws);
    int glyphs = 0;
    for (int i = 0; i < K.nquads; i++) {
        const ChiselQuad *q = &K.quads[i];
        if (q->kind == CHISEL_QUAD_GLYPH && q->w > 0 && q->h > 0 && q->x >= 0 && q->y >= 0 &&
            q->x + q->w <= K.width && q->y + q->h <= K.height) K.quads[glyphs++] = *q;
    }
    if (glyphs < 7) return fail("only %d GLYPH quads inside the window (%d quads in all)", glyphs, K.nquads);
    /* The glyphs alone must put ink on the screen: an empty atlas draws nothing. */
    K.nquads = glyphs;
    uint8_t *img = raster_frame();
    size_t ink = 0;
    for (size_t i = 0; i < (size_t)K.width * K.height; i++)
        ink += abs(img[i * 4] - (int)(K.clear >> 24)) + abs(img[i * 4 + 1] - (int)(K.clear >> 16 & 255)) > 60;
    free(img);
    if (ink < 100) return fail("the frame is blank: %zu visible pixels", ink);
    return true;
}

static bool resized(int w, int h, int direction) {
    int cols = seen.cols, rows = seen.rows, calls = seen.resizes;
    surface_resize(w, h, K.scale);
    headless_pump(0.05);
    if (crashed) return false;
    if (seen.resizes == calls) return fail("resize to %dx%d did not call pty_resize", w, h);
    if ((seen.cols - cols) * direction <= 0 || (seen.rows - rows) * direction <= 0)
        return fail("resize to %dx%d went from %dx%d to %dx%d cells", w, h, cols, rows, seen.cols, seen.rows);
    char want[32];
    snprintf(want, sizeof want, "%d %d", seen.rows, seen.cols);
    surface_type("stty size\n");
    if (!wait_for(want, 5)) return fail("after pty_resize, `stty size` should print `%s`", want);
    return true;
}

static bool contract_resize(void) {
    return fresh_shell() && resized(WIDTH + 400, HEIGHT + 300, 1) && resized(WIDTH - 400, HEIGHT - 300, -1);
}

static bool contract_customize(void) {
    if (!fresh_shell()) return false;
    int writes = seen.writes;
    surface_key('k', CHISEL_MOD_CMD, NULL, 0);
    surface_type("hello");
    headless_pump(0.05);
    if (seen.writes != writes) return fail("keys typed into the Cmd-K bar also went to the shell");
    surface_key(CHISEL_KEY_ENTER, 0, NULL, 0);
    headless_pump(0.05);
    if (crashed) return false;
    if (seen.agents != 1 || !strstr(seen.prompt, "hello"))
        return fail("Cmd-K, `hello`, Enter should call agent_start with `hello`; it was called %d times with `%s`",
                    seen.agents, seen.prompt ? seen.prompt : "");
    static const char line[] = "{\"type\":\"result\",\"subtype\":\"success\",\"result\":\"ok\"}";
    GUARD("agent", K.surface->agent(CHISEL_AGENT_LINE, line, sizeof line - 1));
    GUARD("agent", K.surface->agent(CHISEL_AGENT_EXIT, "0", 1));
    headless_pump(0.05);
    if (crashed || !fresh_shell()) return false;
    surface_key('k', CHISEL_MOD_CMD, NULL, 0);
    surface_type("zzz");
    surface_key(CHISEL_KEY_ESCAPE, 0, NULL, 0);
    surface_type("echo ba$((1+1))k\n");
    if (!wait_for("ba2k", 5)) return fail("after Cmd-K and Escape, typing should reach the shell again");
    if (seen.agents) return fail("Escape in the Cmd-K bar must not start the agent");
    return true;
}

static bool contract_reload(void) {
    if (!fresh_shell()) return false;
    /* Print a terminal query (its answer is read and dropped here). Replaying
     * it must not make the surface answer again. */
    surface_type("printf '\\033[c'; read -t 1 -s -d c x; echo be$((3+3))ore\n");
    if (!wait_for("be6ore", 6)) return fail("setup: the command before the reload did not run");
    pid_t shell = pty_pid(seen.pty);
    GUARD("shutdown", K.surface->shutdown());
    if (crashed) return false;
    seen.writes = 0;
    if (!load_and_init(1)) return false;
    headless_pump(0.05);
    if (seen.spawns != 1) return fail("init with reloaded=1 must keep the shell, not spawn another");
    if (!seen.replays) return fail("init with reloaded=1 must call pty_replay for the existing PTY");
    if (seen.writes_in_replay) return fail("the surface called pty_write %d times during replay (it must not answer old queries)", seen.writes_in_replay);
    if (seen.writes > 1) return fail("the surface called pty_write %d times after reload, before any key", seen.writes);
    if (!wait_for("be6ore", 2)) return fail("output from before the reload is missing from dump_text");
    if (pty_pid(seen.pty) != shell) return fail("the shell did not survive the reload");
    surface_type("echo re$((3+4))y\n");
    if (!wait_for("re7y", 5)) return fail("typing does not reach the shell after a reload");
    return true;
}

static int count_lines(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    int lines = 0;
    for (struct dirent *e; (e = readdir(d));) {
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || strlen(dot) != 2 || !strchr("chmS", dot[1])) continue;
        char *path = strf("%s/%s", dir, e->d_name);
        Buf b = {0};
        read_file(path, &b);
        for (size_t i = 0; i < b.n; i++) lines += b.p[i] == '\n';
        buf_free(&b);
        free(path);
    }
    closedir(d);
    return lines;
}

static int by_value(const void *a, const void *b) {
    double d = *(const double *)a - *(const double *)b;
    return (d > 0) - (d < 0);
}

static char *sources; /* $CHISEL_HOME/surface, or NULL */

static bool contract_budgets(void) {
    double best = 1e9, t[100];
    for (int i = 0; i < 3; i++) { /* best of three: other work on this Mac is not the surface's fault */
        if (!fresh()) return false; /* includes shutdown and load, which first_draw - start does not */
        GUARD("shutdown", K.surface->shutdown());
        pty_hangup_all();
        seen.draws = 0;
        K.surface = surface_load(dylib, &why);
        double start = now_seconds();
        GUARD("init", K.surface->init(&K.host, K.width, K.height, K.scale, 0));
        frame_run();
        if (crashed) return false;
        if (!seen.draws) return fail("frame did not call draw");
        double ms = (seen.first_draw - start) * 1000;
        if (ms < best) best = ms;
    }
    if (!wait_for("$", 5)) return fail("the shell's prompt never appeared");
    for (int i = 0; i < 100; i++) {
        double start = now_seconds();
        GUARD("pty_data", K.surface->pty_data(seen.pty, (const uint8_t *)"x", 1, 0));
        frame_run();
        t[i] = (now_seconds() - start) * 1000;
        if (crashed) return false;
    }
    qsort(t, 100, sizeof *t, by_value);
    int lines = sources ? count_lines(sources) : -1;
    printf("     init to first draw %.1f ms (limit 50), one character %.2f ms (limit 5), ", best, t[50]);
    if (lines < 0) printf("source lines not counted (no sources)\n");
    else printf("source %d + kernel %d lines (limit 15000)\n", lines, KERNEL_LINES);
    if (best > 50) return fail("init to first draw takes %.1f ms, limit 50", best);
    if (t[50] > 5) return fail("one character plus frame takes %.2f ms, limit 5", t[50]);
    if (lines + KERNEL_LINES > 15000) return fail("%d lines of source, limit 15000", lines + KERNEL_LINES);
    return true;
}

/* ---- commands ------------------------------------------------------------ */

/* Work in a temp directory so that nothing here touches the user's files. */
static void temp_home(void) {
    const char *home = getenv("CHISEL_HOME"), *tmp = getenv("TMPDIR");
    if (home && *home) sources = strf("%s/surface", K.home);
    char *dir = strf("%s/chisel-check-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror("chisel: temp directory"); exit(2); }
    K.home = dir;
    setenv("CHISEL_HOME", dir, 1);
    setenv("HOME", dir, 1);
    char *build = strf("%s/build", dir), *live = strf("%s/build/live", dir);
    mkdir(build, 0700);
    mkdir(live, 0700);
    free(build);
    free(live);
}

static void remove_home(void) {
    pty_hangup_all();
    const char *argv[] = {"/bin/rm", "-rf", K.home, NULL}; /* our mkdtemp directory */
    Buf out = {0};
    run_program(argv, "/", 10, &out);
    buf_free(&out);
}

int cmd_check(const char *path) {
    static const struct { int n; const char *name; bool (*run)(void); } contracts[] = {
        {1, "a shell starts and keys reach it", contract_shell},
        {2, "output appears", contract_output},
        {3, "resize reaches the shell", contract_resize},
        {4, "Cmd-K starts the agent, Escape closes it", contract_customize},
        {5, "reload keeps the shell and its output", contract_reload},
        {7, "budgets", contract_budgets},
    };
    dylib = realpath(path, NULL);
    if (!dylib) { fprintf(stderr, "chisel: no such file: %s\n", path); return 2; }
    temp_home();
    record_calls();
    guard_install(5);
    setvbuf(stdout, NULL, _IOLBF, 0);

    int failed = 0;
    const ChiselSurface *s = surface_load(dylib, &why);
    if (!s) { printf("FAIL load: %s", why.p); remove_home(); return 1; }
    why.n = 0;
    for (size_t i = 0; i < sizeof contracts / sizeof *contracts; i++) {
        double start = now_seconds();
        bool ok = contracts[i].run() && !crashed;
        printf("%s %d %s (%.1f s)\n", ok ? "PASS" : "FAIL", contracts[i].n, contracts[i].name, now_seconds() - start);
        if (ok) continue;
        failed++;
        printf("     %s", why.p ? why.p : "unknown\n");
        if (!K.surface) continue;
        char *text = screen(), *rest = text, *row;
        printf("     dump_text:\n");
        while ((row = strsep(&rest, "\n"))) if (*row) printf("     | %s\n", row);
        free(text);
    }
    GUARD("shutdown", K.surface->shutdown());
    remove_home();
    if (failed) printf("%d contract%s failed.\n", failed, failed > 1 ? "s" : "");
    else printf("All contracts passed.\n");
    return failed ? 1 : 0;
}

int cmd_render(const char *path, const char *bytes, const char *png, int cols, int rows) {
    Buf data = {0};
    dylib = realpath(path, NULL);
    if (!dylib || !read_file(bytes, &data)) {
        fprintf(stderr, "chisel: cannot read %s\n", dylib ? bytes : path);
        return 2;
    }
    temp_home();
    record_calls();
    K.host.now = h_frozen; /* same picture every time: no blink */
    seen.fake_pty = true;
    guard_install(20);
    int code = 1;
    if (fresh() && seen.cols > 0 && seen.rows > 0) {
        /* Only the surface knows its cell size: adjust the window until it asks for cols x rows. */
        for (int i = 0; i < 20 && !crashed && (seen.cols != cols || seen.rows != rows); i++) {
            int cw = K.width / seen.cols, ch = K.height / seen.rows;
            if (cw < 1) cw = 1;
            if (ch < 1) ch = 1;
            surface_resize(K.width + (cols - seen.cols) * cw, K.height + (rows - seen.rows) * ch, K.scale);
        }
        GUARD("pty_data", K.surface->pty_data(seen.pty, (const uint8_t *)data.p, data.n, 0));
        if (!crashed) frame_run();
        if (!crashed) {
            uint8_t *img = raster_frame();
            if (png_write(png, img, K.width, K.height)) {
                printf("%s: %dx%d pixels, %dx%d cells\n", png, K.width, K.height, seen.cols, seen.rows);
                code = 0;
            } else fail("cannot write %s", png);
            free(img);
        }
        if (!crashed && (seen.cols != cols || seen.rows != rows))
            fprintf(stderr, "chisel: note: wanted %dx%d cells\n", cols, rows);
    } else fail("init did not spawn a terminal with a size");
    if (code) fprintf(stderr, "chisel: %s", why.p ? why.p : "render failed\n");
    remove_home();
    return code;
}
