/* host.c: kernel state, the ChiselHost table, and helpers that call the surface. */
#include "kernel.h"
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

Kernel K;

/* ---- log ---------------------------------------------------------------- */

static void log_line(const char *who, const char *fmt, va_list ap) {
    char *path = strf("%s/chisel.log", K.home);
    struct stat st;
    bool big = !stat(path, &st) && st.st_size > (1 << 20);
    FILE *f = fopen(path, big ? "w" : "a");
    free(path);
    if (!f) return;
    time_t t = time(NULL);
    char when[32];
    strftime(when, sizeof when, "%F %T", localtime(&t));
    fprintf(f, "%s %s: ", when, who);
    vfprintf(f, fmt, ap);
    fputc('\n', f);
    fclose(f);
}

void klog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_line("kernel", fmt, ap);
    va_end(ap);
}

static void host_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_line("surface", fmt, ap);
    va_end(ap);
}

/* ---- drawing ------------------------------------------------------------ */

static void host_atlas_upload(int x, int y, int w, int h, const uint8_t *rgba) {
    const int S = CHISEL_ATLAS_SIZE;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x > S - w || y > S - h) {
        klog("atlas_upload outside the atlas: %d,%d %dx%d", x, y, w, h);
        return;
    }
    for (int row = 0; row < h; row++)
        memcpy(K.atlas + ((size_t)(y + row) * S + x) * 4, rgba + (size_t)row * w * 4, (size_t)w * 4);
    if (x < K.dirty_x0) K.dirty_x0 = x;
    if (y < K.dirty_y0) K.dirty_y0 = y;
    if (x + w > K.dirty_x1) K.dirty_x1 = x + w;
    if (y + h > K.dirty_y1) K.dirty_y1 = y + h;
}

static bool drew;

static void host_draw(const ChiselQuad *quads, int count, uint32_t clear) {
    if (count < 0) count = 0;
    if (count > K.quads_cap) {
        K.quads_cap = count + count / 2;
        K.quads = realloc(K.quads, (size_t)K.quads_cap * sizeof *quads);
    }
    K.nquads = 0;
    if (count) memcpy(K.quads, quads, (size_t)count * sizeof *quads);
    K.nquads = count;
    K.clear = clear;
    drew = true;
}

void request_frame(void) {
    if (K.frame_wanted) return;
    K.frame_wanted = true;
    if (K.wake) K.wake();
}

/* One timer; the earliest request wins and any frame cancels it, because the
 * surface asks again from each frame. */
static dispatch_source_t timer;
static double timer_at;

static void request_frame_after(double seconds) {
    if (!(seconds > 0)) { request_frame(); return; }
    double at = now_seconds() + fmin(seconds, 3600);
    if (timer_at && timer_at <= at) return;
    if (!timer) {
        timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(timer, ^{
            if (timer_at) { timer_at = 0; request_frame(); }
        });
        dispatch_resume(timer);
    }
    timer_at = at;
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)((at - now_seconds()) * 1e9)),
                              DISPATCH_TIME_FOREVER, NSEC_PER_MSEC);
}

void frame_run(void) {
    K.frame_wanted = false;
    timer_at = 0;
    drew = false;
    GUARD("frame", K.surface->frame(K.host.now()));
    if (!drew) return;
    K.frames++;
    if (K.present) K.present();
}

/* ---- state blobs -------------------------------------------------------- */

typedef struct Blob { char *key; void *data; size_t n; struct Blob *next; } Blob;
static Blob *blobs;

static Blob *blob(const char *key) {
    for (Blob *b = blobs; b; b = b->next)
        if (!strcmp(b->key, key)) return b;
    return NULL;
}

static void state_set(const char *key, const void *data, size_t n) {
    Blob *b = blob(key);
    if (!b) {
        b = calloc(1, sizeof *b);
        b->key = strdup(key);
        b->next = blobs;
        blobs = b;
    }
    void *copy = malloc(n + 1); /* before the free: data may point at the old blob */
    if (n) memcpy(copy, data, n);
    free(b->data);
    b->data = copy;
    b->n = n;
}

static const void *state_get(const char *key, size_t *n) {
    Blob *b = blob(key);
    if (n) *n = b ? b->n : 0;
    return b ? b->data : NULL;
}

void state_clear(void) {
    while (blobs) {
        Blob *b = blobs;
        blobs = b->next;
        free(b->key);
        free(b->data);
        free(b);
    }
}

/* ---- text input settings ------------------------------------------------- */

static void set_option_as_meta(int on) { K.option_as_meta = on != 0; }

static void set_caret(float x, float y, float height) {
    if (!isfinite(x) || !isfinite(y) || !isfinite(height)) return;
    K.caret_x = x;
    K.caret_y = y;
    K.caret_h = height;
}

void input_reset(void) {
    K.option_as_meta = false;
    K.caret_x = K.caret_y = K.caret_h = 0;
}

/* ---- calls into the surface --------------------------------------------- */

void surface_resize(int w, int h, float scale) {
    K.width = w;
    K.height = h;
    K.scale = scale;
    GUARD("resize", K.surface->resize(w, h, scale));
    request_frame();
}

void surface_key(uint32_t key, uint32_t mods, const char *text, int repeat) {
    if (K.option_as_meta && mods & CHISEL_MOD_ALT) text = NULL;
    ChiselKey k = {.key = key, .mods = mods, .text = text && *text ? text : NULL, .repeat = repeat};
    GUARD("key", K.surface->key(&k));
}

void surface_press(uint32_t key, uint32_t mods) {
    char text[2] = {(char)key, 0};
    surface_key(key, mods, key < 127 && !(mods & (CHISEL_MOD_CMD | CHISEL_MOD_CTRL)) ? text : NULL, 0);
}

void surface_type(const char *s) {
    static const char shifted[] = "~!@#$%^&*()_+{}|:\"<>?", plain[] = "`1234567890-=[]\\;',./";
    while (*s) {
        size_t n = 1;
        while ((s[n] & 0xC0) == 0x80) n++; /* one UTF-8 character */
        char text[8] = {0};
        memcpy(text, s, n < 7 ? n : 7);
        unsigned char c = (unsigned char)*s;
        const char *up = c < 0x80 ? strchr(shifted, c) : NULL;
        if (c == '\n' || c == '\r') surface_key(CHISEL_KEY_ENTER, 0, NULL, 0);
        else if (c == '\t') surface_key(CHISEL_KEY_TAB, 0, NULL, 0);
        else if (c >= 0x80) surface_key(0, 0, text, 0); /* like an IME commit */
        else if (up) surface_key((uint32_t)plain[up - shifted], CHISEL_MOD_SHIFT, text, 0);
        else if (c >= 'A' && c <= 'Z') surface_key(c + 32u, CHISEL_MOD_SHIFT, text, 0);
        else surface_key(c, 0, text, 0);
        s += n;
    }
}

bool parse_key(const char *spec, uint32_t *key, uint32_t *mods) {
    static const struct { const char *name; uint32_t bit; } mod[] = {
        {"cmd-", CHISEL_MOD_CMD}, {"ctrl-", CHISEL_MOD_CTRL}, {"alt-", CHISEL_MOD_ALT}, {"shift-", CHISEL_MOD_SHIFT}};
    static const char *const names[] = {"enter", "tab", "backspace", "escape", "delete", "insert", "up",
        "down", "left", "right", "home", "end", "pageup", "pagedown", "f1", "f2", "f3", "f4", "f5", "f6",
        "f7", "f8", "f9", "f10", "f11", "f12"}; /* same order as CHISEL_KEY_ENTER.. */
    *mods = 0;
    for (size_t i = 0; i < 4; i++) {
        size_t n = strlen(mod[i].name);
        if (!strncmp(spec, mod[i].name, n) && spec[n]) { *mods |= mod[i].bit; spec += n; i = (size_t)-1; }
    }
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(spec, names[i])) { *key = CHISEL_KEY_ENTER + (uint32_t)i; return true; }
    if (!strcmp(spec, "space")) spec = " ";
    if (!strcmp(spec, "plus")) spec = "+";
    if (!strcmp(spec, "minus")) spec = "-";
    *key = (unsigned char)spec[0];
    return spec[0] > 31 && spec[0] < 127 && !spec[1] && !(spec[0] >= 'A' && spec[0] <= 'Z');
}

void surface_notice(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = NULL;
    vasprintf(&s, fmt, ap);
    va_end(ap);
    klog("notice: %s", s);
    GUARD("notice", K.surface->notice(level, s));
    free(s);
}

/* ---- setup -------------------------------------------------------------- */

static const char *user_dir(void) { return K.home; }
static void host_reload(void) { reload("Reload from the surface", NULL); }

void kernel_init(void) {
    char path[MAXPATHLEN], real[MAXPATHLEN];
    uint32_t n = sizeof path;
    if (_NSGetExecutablePath(path, &n) || !realpath(path, real)) strlcpy(real, path, sizeof real);
    K.exe = strdup(real);
    *strrchr(real, '/') = 0;
    const char *res = getenv("CHISEL_RESOURCES"); /* tests run outside the bundle */
    K.resources = res ? strdup(res) : strf("%s/../Resources", real);

    const char *home = getenv("CHISEL_HOME");
    struct passwd *pw = getpwuid(getuid());
    K.home = home && *home ? strdup(home) : strf("%s/.chisel", pw ? pw->pw_dir : getenv("HOME"));
    if (K.home[0] != '/') {
        char cwd[MAXPATHLEN];
        char *abs = strf("%s/%s", getcwd(cwd, sizeof cwd), K.home);
        free(K.home);
        K.home = abs;
    }
    signal(SIGPIPE, SIG_IGN);

    K.scale = 2;
    K.atlas = calloc(CHISEL_ATLAS_SIZE * CHISEL_ATLAS_SIZE, 4);
    K.dirty_x0 = K.dirty_y0 = CHISEL_ATLAS_SIZE;
    K.host = (ChiselHost){
        .api_version = CHISEL_API_VERSION,
        .pty_spawn = pty_spawn, .pty_write = pty_write, .pty_resize = pty_resize,
        .pty_close = pty_close, .pty_list = pty_list, .pty_replay = pty_replay,
        .pty_cwd = pty_cwd, .pty_process = pty_process,
        .atlas_upload = host_atlas_upload, .draw = host_draw,
        .request_frame = request_frame, .request_frame_after = request_frame_after,
        .now = now_seconds, .user_dir = user_dir, .log = host_log,
        .state_set = state_set, .state_get = state_get,
        .agent_start = agent_start, .agent_start_in = agent_start_in, .agent_stop = agent_stop, .agent_running = agent_running,
        .reload = host_reload, .set_option_as_meta = set_option_as_meta, .set_caret = set_caret,
        /* set_title, clipboard, open_url, bell, quit: app.m or check.c */
    };
}
