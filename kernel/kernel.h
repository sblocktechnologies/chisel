/* kernel.h: declarations shared inside the kernel. The surface never sees this.
 *
 * Map:  main.c     command line           app.m      window, input, frame pacing
 *       control.c  unix socket server     metal.m    GPU renderer
 *       reload.c   ~/.chisel, load, swap  raster.c   software renderer, PNG
 *       guard.c    crash guard            check.c    headless host, contracts
 *       pty.c      shells and their logs  host.c     the ChiselHost table
 *       agent.c    Claude Code runner     util.c     buffers, subprocesses
 *       update.c   merges a new stock surface into the user's
 *       menu.m     menus, cheat sheet     shortcuts.c  reads the list behind them
 *
 * Everything runs on the main thread unless a comment says otherwise. */
#ifndef KERNEL_H
#define KERNEL_H

#include "chisel.h"
#include <dispatch/dispatch.h>
#include <setjmp.h>
#include <stdbool.h>
#include <sys/types.h>

#define CHISEL_VERSION "0.4" /* also in Info.plist */

/* ---- util.c ------------------------------------------------------------ */

typedef struct Buf { char *p; size_t n, cap; } Buf; /* always NUL-terminated once used */
void buf_add(Buf *b, const void *data, size_t n);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_free(Buf *b);
bool read_file(const char *path, Buf *out);

double now_seconds(void);                      /* monotonic, stops while the Mac sleeps */
char *strf(const char *fmt, ...) __attribute__((format(printf, 1, 2))); /* malloc'd */
bool copy_path(const char *from, const char *to); /* file or directory tree */

/* A copy of our environment with changes: "NAME=value" sets, "NAME" removes. */
char **env_with(const char *const *changes);
void env_free(char **env);

/* Start a program in its own session. in/out/err: fds, or -1 for /dev/null. */
pid_t spawn_program(const char *const *argv, char **env, const char *cwd, int out, int err);
/* Run to completion, collecting stdout and stderr. Blocks: background threads
 * or CLI only. Returns the exit code, 128+signal, or -1 (did not start). */
int run_program(const char *const *argv, const char *cwd, double timeout, Buf *out);
int exit_code(int wait_status);

/* ---- kernel state ------------------------------------------------------ */

typedef struct Kernel {
    char *home;                 /* ~/.chisel or $CHISEL_HOME, absolute */
    char *exe, *resources;      /* our binary, and the bundle's Resources */
    ChiselHost host;            /* the table handed to the surface */
    void (*wake)(void);         /* a frame was requested (GUI hook) */
    void (*present)(void);      /* a new quad list is ready (GUI hook) */
    void (*swapped)(void);      /* another surface runs now (GUI hook) */
    void (*crashed)(void);      /* replaces crash recovery in `chisel check` */

    const ChiselSurface *surface; /* NULL while none is loaded or after a crash */
    int surface_version;        /* n of build/live/surface.<n>.dylib; 0 = stock */

    int width, height;          /* backing pixels */
    float scale;
    bool focused;
    bool option_as_meta;        /* set by the surface; back to off/zero before each init */
    float caret_x, caret_y, caret_h;
    bool frame_wanted;
    unsigned frames;            /* frames drawn since launch */

    ChiselQuad *quads;          /* last submitted list */
    int nquads, quads_cap;
    uint32_t clear;
    uint8_t *atlas;             /* CPU copy, CHISEL_ATLAS_SIZE^2 RGBA */
    int dirty_x0, dirty_y0, dirty_x1, dirty_y1; /* atlas area not on the GPU yet */
} Kernel;
extern Kernel K;

/* ---- host.c ------------------------------------------------------------ */

void kernel_init(void);         /* finds paths, fills K.host */
void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void request_frame(void);
void frame_run(void);           /* call the surface's frame now, then present */
void surface_resize(int w, int h, float scale);
void surface_key(uint32_t key, uint32_t mods, const char *text, int repeat);
void surface_press(uint32_t key, uint32_t mods); /* with the text it types; `chisel key`, menus */
void surface_type(const char *utf8); /* as if typed on a US keyboard; \n is Enter */
void surface_notice(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
bool parse_key(const char *spec, uint32_t *key, uint32_t *mods); /* "cmd-k", "ctrl-c", "up" */
void state_clear(void);
void input_reset(void);         /* option_as_meta and caret back to their defaults */

/* ---- guard.c ----------------------------------------------------------- */

/* Every call into the surface goes through GUARD. A crash (or a hang) inside
 * the call jumps back here and surface_crashed() runs. When the surface calls
 * the host and the host calls the surface again, only the outermost GUARD
 * catches: the frames between belong to the broken surface. */
typedef struct Guard {
    sigjmp_buf env;
    volatile int depth;
    volatile unsigned serial;       /* changes with every guarded call */
    const char *volatile where;     /* which surface function is running */
    volatile int sig;               /* what stopped it; SIGUSR1 = hung */
    void *volatile addr;
    void *pcs[24];                  /* return addresses, innermost first */
    volatile int npcs;
} Guard;
extern Guard guard;

#define GUARD(name, ...) do { \
    if (!K.surface) break; \
    if (guard.depth) { \
        const char *outer_ = guard.where; \
        guard.where = name; __VA_ARGS__; guard.where = outer_; \
        break; \
    } \
    guard.where = name; guard.serial++; \
    if (sigsetjmp(guard.env, 1) == 0) { guard.depth = 1; __VA_ARGS__; guard.depth = 0; } \
    else { guard.depth = 0; surface_crashed(); } \
} while (0)

void guard_install(int hang_seconds);
void guard_describe(Buf *out);  /* the last crash: signal, function, backtrace */

/* ---- pty.c ------------------------------------------------------------- */

int  pty_spawn(const ChiselSpawn *s);
int  pty_spawn_env(const ChiselSpawn *s, const char *const *env_changes);
void pty_write(int id, const void *data, size_t n);
void pty_resize(int id, int cols, int rows, int wpx, int hpx);
void pty_close(int id);
int  pty_list(int *ids, int cap);
void pty_replay(int id);
int  pty_cwd(int id, char *buf, size_t cap);
int  pty_process(int id, char *buf, size_t cap);
pid_t pty_pid(int id);
void pty_clear_logs(void);
void pty_hangup_all(void);

/* ---- agent.c ----------------------------------------------------------- */

void agent_find(void);          /* look for claude in the background */
int  agent_start(const char *prompt);                          /* continues the recent session */
int  agent_start_in(const char *prompt, const char *session);  /* NULL: a new session */
void agent_stop(void);
int  agent_running(void);

/* ---- reload.c ---------------------------------------------------------- */

void home_setup(void);          /* first launch: fill ~/.chisel */
void surface_start(bool safe);  /* choose and start a surface at launch */
void surface_crashed(void);     /* called by GUARD */
void surface_restart(void);     /* the same surface, as after a reload */
/* Load a private copy of a dylib, so its globals start fresh every time. */
const ChiselSurface *surface_load(const char *path, Buf *error);
/* Build, check, swap, commit. done runs on the main thread; text says what happened. */
void reload(const char *message, void (^done)(bool ok, const char *text));
bool reload_busy(void);
/* The same, after a step on the worker that may set the message and decides how
 * to go on: build and swap, or end here, well or badly. */
enum { STEP_BUILD, STEP_DONE, STEP_FAILED };
void reload_after(int (^before)(Buf *out, char **message), void (^done)(bool ok, const char *text));

extern dispatch_queue_t worker; /* background: builds, checks and git, one at a time */
void stock_files(const char *dir); /* copy what first launch puts in ~/.chisel */
/* Run git in the user's directory. Worker only. out may be NULL. */
int git(const char *const *args, Buf *out);
#define GIT(out, ...) git((const char *const[]){__VA_ARGS__, NULL}, out)

/* ---- update.c ---------------------------------------------------------- */

typedef void (^Reply)(int code, const char *text);
void update_sync(void);         /* at launch, on the worker: the `stock` branch matches the app */
void update_refresh(bool notify); /* look again for a pending update; notify: tell the user */
bool update_available(void);    /* pending or unfinished, as of the last look */
bool update_merging(void);      /* a merge is not committed yet */
void update(const char *option, Reply reply); /* `chisel update`; option may be "" */
void update_with_claude(Reply reply); /* the menu item: Claude resolves what git cannot. reply may be NULL */

/* ---- shortcuts.c, menu.m ------------------------------------------------ */

typedef struct Shortcut {
    char menu[64];              /* the section it is in */
    char keys[64];              /* "⇧⌘D"; or a gesture, "Double-click", when key is 0 */
    char label[256], note[256];
    uint32_t key, mods;
    bool gap;                   /* a separator goes before it */
} Shortcut;

/* The user's list; a minimal one without a usable file. Returns how many. Free
 * *out. problems (may be NULL) gets a line for each one that was skipped. */
int  shortcuts_read(Shortcut **out, Buf *problems);
char *shortcuts_path(void);
void key_symbols(uint32_t key, uint32_t mods, char out[64]); /* "⌘K" */
int  cmd_shortcuts(void);
void menu_update(void);         /* build the menus again from the list */
bool gui_menus(int argc, char **argv, Buf *out); /* `chisel menus`, for tests */

/* ---- raster.c ---------------------------------------------------------- */

uint8_t *raster_frame(void);    /* last quad list as RGBA, K.width x K.height; malloc'd */
bool png_write(const char *path, const uint8_t *rgba, int w, int h);

/* ---- control.c, check.c, main.c, app.m ---------------------------------- */

bool control_start(void);       /* false when another Chisel owns the socket */
void control_stop(void);
int  control_client(int argc, char **argv, double timeout);
char *socket_path(void);

void headless_init(void);       /* a host with no window */
void headless_pump(double seconds);
int  cmd_check(const char *dylib);
int  cmd_render(const char *dylib, const char *bytes, const char *png, int cols, int rows);

int  gui_main(bool safe);
bool gui_keycode(int keycode, uint32_t mods); /* a real NSEvent, for testing input */
bool gui_shot(const char *path);              /* screenshot drawn by the GPU */

void app_backdrop(uint32_t clear_rgba); /* app.m: window background follows the clear color */

#endif
