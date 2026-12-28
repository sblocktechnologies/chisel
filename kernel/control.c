/* control.c: the unix socket at $CHISEL_HOME/chisel.sock, both ends.
 * Request: arguments, each ending in NUL, then end of stream.
 * Reply: the exit code in decimal, a newline, then text to print. */
#include "kernel.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_ARGS 16

char *socket_path(void) { return strf("%s/chisel.sock", K.home); }

static int socket_open(struct sockaddr_un *sa) {
    char *path = socket_path();
    *sa = (struct sockaddr_un){.sun_family = AF_UNIX};
    bool fits = strlcpy(sa->sun_path, path, sizeof sa->sun_path) < sizeof sa->sun_path;
    free(path);
    if (!fits) { errno = ENAMETOOLONG; return -1; }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

static void write_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        p += w;
        n -= (size_t)w;
    }
}

/* ---- commands (main thread) --------------------------------------------- */

static void cmd_status(Buf *b) {
    buf_printf(b, "pid: %d\nversion: %s (api %d)\nhome: %s\n", getpid(), CHISEL_VERSION, CHISEL_API_VERSION, K.home);
    if (!K.surface) buf_printf(b, "surface: none (recovering)\n");
    else if (K.surface_version) buf_printf(b, "surface: %d (build/live/surface.%d.dylib)\n", K.surface_version, K.surface_version);
    else buf_printf(b, "surface: stock\n");
    buf_printf(b, "window: %dx%d pixels, scale %g\nframes: %u\n", K.width, K.height, K.scale, K.frames);
    buf_printf(b, "option as meta: %s\ncaret: %g,%g height %g\n", K.option_as_meta ? "on" : "off",
               K.caret_x, K.caret_y, K.caret_h);
    buf_printf(b, "reloading: %s\nagent: %s\n", reload_busy() ? "yes" : "no", agent_running() ? "running" : "idle");
    buf_printf(b, "update: %s\n", update_merging() ? "unfinished" : update_available() ? "pending" : "none");
    int ids[64], n = pty_list(ids, 64);
    for (int i = 0; i < n; i++) {
        char cwd[MAXPATHLEN] = "?", name[64] = "?";
        pty_cwd(ids[i], cwd, sizeof cwd);
        pty_process(ids[i], name, sizeof name);
        buf_printf(b, "pty %d: shell pid %d, running %s in %s\n", ids[i], pty_pid(ids[i]), name, cwd);
    }
}

static void dump_screen(Buf *b) {
    size_t cap = 1 << 20;
    char *text = calloc(1, cap);
    size_t volatile n = 0;
    GUARD("dump_text", n = K.surface->dump_text(text, cap));
    buf_add(b, text, n < cap ? n : cap - 1);
    if (n) buf_add(b, "\n", 1);
    free(text);
}

static void command(int argc, char **argv, Reply reply) {
    const char *cmd = argv[0], *arg = argc > 1 ? argv[1] : NULL;
    if (!strcmp(cmd, "reload")) {
        reload(arg, ^(bool ok, const char *text) { reply(ok ? 0 : 1, text); });
        return;
    }
    if (!strcmp(cmd, "update")) {
        if (arg && !strcmp(arg, "--claude")) update_with_claude(reply);
        else update(arg ? arg : "", reply);
        return;
    }
    Buf b = {0};
    int code = 0;
    if (!strcmp(cmd, "status")) cmd_status(&b);
    else if (!K.surface) { buf_printf(&b, "no surface is running (crash recovery in progress)\n"); code = 1; }
    else if (!strcmp(cmd, "screen")) dump_screen(&b);
    else if ((!strcmp(cmd, "screenshot") || !strcmp(cmd, "gpushot")) && arg) {
        frame_run(); /* an occluded window may be behind */
        bool ok;
        if (cmd[0] == 's') {
            uint8_t *img = raster_frame();
            ok = png_write(arg, img, K.width, K.height);
            free(img);
        } else ok = gui_shot(arg);
        buf_printf(&b, ok ? "%s: %dx%d\n" : "cannot write %s (%dx%d)\n", arg, K.width, K.height);
        code = !ok;
    } else if (!strcmp(cmd, "type") && arg) {
        surface_type(arg);
    } else if (!strcmp(cmd, "key") && arg) {
        uint32_t key, mods;
        for (int i = 1; i < argc && !code; i++) {
            if (parse_key(argv[i], &key, &mods)) surface_press(key, mods);
            else { buf_printf(&b, "unknown key: %s\n", argv[i]); code = 2; }
        }
    } else if (!strcmp(cmd, "keycode") && arg) {
        uint32_t key, mods = 0;
        if (argc > 2) { char *spec = strf("%s-a", argv[2]); parse_key(spec, &key, &mods); free(spec); }
        code = !gui_keycode(atoi(arg), mods);
    } else if (!strcmp(cmd, "menus")) {
        code = !gui_menus(argc - 1, argv + 1, &b);
    } else { buf_printf(&b, "unknown command: %s\n", cmd); code = 2; }
    reply(code, b.p ? b.p : "");
    buf_free(&b);
}

/* ---- server -------------------------------------------------------------- */

static int listen_fd = -1;
static dispatch_source_t acceptor;

/* Background thread: read the request, run it on the main thread, answer. */
static void serve(int fd) {
    struct timeval tv = {.tv_sec = 5};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    Buf *req = calloc(1, sizeof *req);
    char tmp[4096];
    ssize_t n;
    while ((n = read(fd, tmp, sizeof tmp)) > 0 && req->n < (1 << 20)) buf_add(req, tmp, (size_t)n);
    if (n < 0 || !req->n || req->p[req->n - 1]) { close(fd); buf_free(req); free(req); return; }
    dispatch_async(dispatch_get_main_queue(), ^{
        char *argv[MAX_ARGS + 1] = {0};
        int argc = 0;
        for (char *p = req->p; p < req->p + req->n && argc < MAX_ARGS; p += strlen(p) + 1) argv[argc++] = p;
        command(argc, argv, ^(int code, const char *text) {
            char *out = strf("%d\n%s", code, text);
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                write_all(fd, out, strlen(out));
                close(fd);
                free(out);
            });
        });
        buf_free(req);
        free(req);
    });
}

bool control_start(void) {
    struct sockaddr_un sa;
    int fd = socket_open(&sa);
    if (fd < 0) { klog("no control socket: %s", strerror(errno)); return true; }
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) { close(fd); return false; }
    close(fd);
    unlink(sa.sun_path); /* left over from a crash */
    listen_fd = socket_open(&sa);
    /* chmod, not umask: umask would also hit the git setup running in parallel. */
    bool ok = bind(listen_fd, (struct sockaddr *)&sa, sizeof sa) == 0 && chmod(sa.sun_path, 0600) == 0 &&
              listen(listen_fd, 16) == 0;
    if (!ok) { klog("no control socket: %s", strerror(errno)); return true; }
    fcntl(listen_fd, F_SETFL, O_NONBLOCK);
    acceptor = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)listen_fd, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(acceptor, ^{
        int c = accept(listen_fd, NULL, NULL);
        if (c < 0) return;
        fcntl(c, F_SETFD, FD_CLOEXEC);
        fcntl(c, F_SETFL, 0); /* accept copies O_NONBLOCK */
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ serve(c); });
    });
    dispatch_resume(acceptor);
    return true;
}

void control_stop(void) {
    if (!acceptor) return;
    char *path = socket_path();
    unlink(path);
    free(path);
}

/* ---- client -------------------------------------------------------------- */

int control_client(int argc, char **argv, double timeout) {
    struct sockaddr_un sa;
    int fd = socket_open(&sa);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa)) {
        fprintf(stderr, "chisel: no running Chisel at %s/chisel.sock (%s)\n", K.home, strerror(errno));
        return 3;
    }
    struct timeval tv = {.tv_sec = (time_t)timeout};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (int i = 0; i < argc; i++) write_all(fd, argv[i], strlen(argv[i]) + 1);
    shutdown(fd, SHUT_WR);
    Buf b = {0};
    char tmp[65536];
    ssize_t n;
    while ((n = read(fd, tmp, sizeof tmp)) > 0) buf_add(&b, tmp, (size_t)n);
    close(fd);
    char *nl = b.p ? strchr(b.p, '\n') : NULL;
    if (n < 0 || !nl) { fprintf(stderr, "chisel: the app did not answer\n"); return 3; }
    int code = atoi(b.p);
    size_t len = b.n - (size_t)(nl + 1 - b.p);
    fwrite(nl + 1, 1, len, code ? stderr : stdout);
    buf_free(&b);
    return code;
}
