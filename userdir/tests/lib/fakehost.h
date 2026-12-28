/* fakehost.h: runs the surface in a test, without the app. A pretend kernel
 * records what the surface does; the test plays the user and the shell.
 *
 *     start(800, 600);                  a window and one terminal
 *     output("hello\r\n");              the shell prints
 *     type("ls"); key(CHISEL_KEY_ENTER, 0);
 *     click(x, y, clicks, mods);
 *     write_log("20260101-120000", 3600, "{...}\n");   a session log, an hour old
 *     CHECK(has(screen(), "hello"));
 *     return finish();                  prints a summary; the exit code
 *
 * Looks (colors, positions) are easier to test with `chisel render`. */
#include "chisel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static struct {
    char sent[4096];       /* what went to the shell since clear_sent() */
    char clipboard[4096], url[1024], title[256], prompt[1024];
    char session[64];      /* agent_start_in's: a name, "(new)" for NULL; "" after agent_start */
    char cwd[1024];        /* where the shell is; "": unknown */
    int spawned, cols, rows, quit, agent, stopped, frames;
    double now;            /* the clock stands still until the test moves it */
    ChiselQuad quads[200000];
    int quad_count;
} fake;
static const ChiselSurface *surface;
static int failed;

#define CHECK(what) do { if (!(what)) { failed++; printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #what); } } while (0)

static int f_spawn(const ChiselSpawn *s) { fake.cols = s->cols; fake.rows = s->rows; return ++fake.spawned; }
static void f_write(int id, const void *d, size_t n) {
    (void)id;
    size_t len = strlen(fake.sent);
    if (len + n < sizeof fake.sent) memcpy(fake.sent + len, d, n);
}
static void f_resize(int id, int c, int r, int w, int h) { (void)id; (void)w; (void)h; fake.cols = c; fake.rows = r; }
static void f_id(int id) { (void)id; }
static int f_list(int *ids, int cap) { for (int i = 0; i < fake.spawned && i < cap; i++) ids[i] = i + 1; return fake.spawned; }
static int f_name(int id, char *buf, size_t cap) { (void)id; snprintf(buf, cap, "sh"); return 0; }
static int f_cwd(int id, char *buf, size_t cap) { (void)id; snprintf(buf, cap, "%s", fake.cwd); return fake.cwd[0] ? 0 : -1; }
static void f_upload(int x, int y, int w, int h, const uint8_t *p) { CHECK(p && x >= 0 && y >= 0 && x + w <= CHISEL_ATLAS_SIZE && y + h <= CHISEL_ATLAS_SIZE); }
static void f_draw(const ChiselQuad *q, int n, uint32_t clear) {
    (void)clear;
    fake.frames++;
    fake.quad_count = n < 200000 ? n : 200000;
    memcpy(fake.quads, q, (size_t)fake.quad_count * sizeof *q);
}
static void f_none(void) {}
static void f_after(double s) { (void)s; }
static void f_title(const char *s) { snprintf(fake.title, sizeof fake.title, "%s", s); }
static void f_copy(const char *s) { snprintf(fake.clipboard, sizeof fake.clipboard, "%s", s); }
static char *f_paste(void) { return strdup(fake.clipboard); }
static void f_url(const char *s) { snprintf(fake.url, sizeof fake.url, "%s", s); }
static void f_quit(void) { fake.quit = 1; }
static double f_now(void) { return fake.now; }
static const char *f_dir(void) { return "build/fake-home"; }
static void f_log(const char *fmt, ...) { (void)fmt; }
static struct { char key[32]; void *data; size_t n; } blobs[16];
static void f_set(const char *key, const void *d, size_t n) {
    for (int i = 0; i < 16; i++)
        if (!blobs[i].key[0] || !strcmp(blobs[i].key, key)) {
            snprintf(blobs[i].key, 32, "%s", key);
            blobs[i].data = memcpy(malloc(n + 1), d, n);
            blobs[i].n = n;
            return;
        }
}
static const void *f_get(const char *key, size_t *n) {
    for (int i = 0; i < 16; i++) if (!strcmp(blobs[i].key, key)) { *n = blobs[i].n; return blobs[i].data; }
    *n = 0;
    return NULL;
}
static int f_agent(const char *p) { snprintf(fake.prompt, sizeof fake.prompt, "%s", p); return fake.agent ? -1 : (fake.agent = 1, 0); }
static int f_agent_in(const char *p, const char *session) {
    snprintf(fake.session, sizeof fake.session, "%s", session ? session : "(new)");
    return f_agent(p);
}
static void f_stop(void) { fake.stopped = 1; }
static int f_running(void) { return fake.agent; }
static void f_int(int on) { (void)on; }
static void f_caret(float x, float y, float h) { (void)x; (void)y; (void)h; }

static const ChiselHost fake_host = {
    CHISEL_API_VERSION, f_spawn, f_write, f_resize, f_id, f_list, f_id, f_cwd, f_name, f_upload, f_draw, f_none, f_after,
    f_title, f_copy, f_paste, f_url, f_none, f_quit, f_now, f_dir, f_log, f_set, f_get, f_agent, f_stop, f_running, f_none,
    f_int, f_caret, f_agent_in,
};

/* Session logs, as the kernel would write them (see chisel.h). The last one
 * written is the current one. */
static void clear_logs(void) { if (system("rm -rf build/fake-home/sessions")) CHECK(!"rm"); }
static void write_log(const char *name, int seconds_ago, const char *text) {
    char path[256];
    struct timeval when[2] = {{.tv_sec = time(NULL) - seconds_ago}, {.tv_sec = time(NULL) - seconds_ago}};
    mkdir("build/fake-home", 0700);
    mkdir("build/fake-home/sessions", 0700);
    snprintf(path, sizeof path, "build/fake-home/sessions/%s.jsonl", name);
    FILE *f = fopen(path, "w"), *current = fopen("build/fake-home/sessions/current", "w");
    if (!f || !current) { CHECK(!"write_log"); return; }
    fputs(text, f);
    fclose(f);
    fprintf(current, "%s\n", name);
    fclose(current);
    utimes(path, when);
}

static void frame(void) { surface->frame(fake.now); }
static void start(int w, int h) {
    if (surface) surface->shutdown();
    memset(&fake, 0, sizeof fake);
    fake.now = 1000;
    surface = chisel_surface_entry();
    surface->init(&fake_host, w, h, 2, 0);
    surface->focus(1);
    frame();
}
static void output(const char *s) { surface->pty_data(1, (const uint8_t *)s, strlen(s), 0); }
static void clear_sent(void) { memset(fake.sent, 0, sizeof fake.sent); }
static void key(uint32_t k, uint32_t mods) { surface->key(&(ChiselKey){.key = k, .mods = mods}); }
static void type(const char *s) {
    for (; *s; s++) { char text[2] = {*s, 0}; surface->key(&(ChiselKey){.key = (uint32_t)*s, .text = text}); }
}
static void mouse(int what, float x, float y, int clicks, uint32_t mods, float dy) {
    surface->mouse(&(ChiselMouse){.type = what, .clicks = clicks, .x = x, .y = y, .dy = dy, .mods = mods});
}
static void click(float x, float y, int clicks, uint32_t mods) {
    mouse(CHISEL_MOUSE_DOWN, x, y, clicks, mods, 0);
    mouse(CHISEL_MOUSE_UP, x, y, clicks, mods, 0);
}
static const char *screen(void) {
    static char text[1 << 18];
    surface->dump_text(text, sizeof text);
    return text;
}
static int has(const char *text, const char *part) { return strstr(text, part) != NULL; }
static int finish(void) {
    surface->shutdown();
    printf(failed ? "%d checks failed\n" : "ok\n", failed);
    return failed != 0;
}
