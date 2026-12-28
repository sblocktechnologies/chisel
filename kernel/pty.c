/* pty.c: shells. Each PTY keeps a log of its recent output so that a new
 * surface can rebuild the screen. All of this outlives surface reloads. */
#include "kernel.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#define TTYDEFCHARS
#include <sys/ttydefaults.h>
#include <unistd.h>
#include <util.h>

#define LOG_MAX (4u << 20)     /* output kept per PTY */
#define READ_MAX (128u << 10)  /* bytes handled per turn, so input and drawing get their turns */

typedef struct Pty {
    int id, fd;
    pid_t pid;
    dispatch_source_t reader, writer, waiter; /* writer exists only while output is queued */
    Buf queue;                 /* bytes the shell has not accepted yet */
    size_t queue_off;
    uint8_t *log;              /* ring: grows to LOG_MAX, then wraps at log_pos */
    size_t log_cap, log_pos;
    bool log_full;
    struct Pty *next;
} Pty;

static Pty *ptys;
static int next_id = 1;

static Pty *find(int id) {
    for (Pty *p = ptys; p; p = p->next)
        if (p->id == id) return p;
    return NULL;
}

/* ---- output log -------------------------------------------------------- */

static void log_append(Pty *p, const uint8_t *d, size_t n) {
    if (n > LOG_MAX) { d += n - LOG_MAX; n = LOG_MAX; }
    while (!p->log_full && p->log_pos + n > p->log_cap && p->log_cap < LOG_MAX) {
        p->log_cap = p->log_cap ? p->log_cap * 2 : 64 << 10;
        p->log = realloc(p->log, p->log_cap);
    }
    size_t first = p->log_cap - p->log_pos;
    if (first > n) first = n;
    memcpy(p->log + p->log_pos, d, first);
    memcpy(p->log, d + first, n - first);
    if (p->log_pos + n >= p->log_cap && p->log_cap == LOG_MAX) p->log_full = true;
    p->log_pos = p->log_full ? (p->log_pos + n) % p->log_cap : p->log_pos + n;
}

void pty_replay(int id) {
    Pty *p = find(id);
    if (!p) return;
    if (p->log_full) {
        /* The oldest bytes may start inside an escape sequence: skip to a line start. */
        const uint8_t *old = p->log + p->log_pos;
        size_t n = p->log_cap - p->log_pos;
        const uint8_t *nl = n ? memchr(old, '\n', n) : NULL;
        if (nl) n -= (size_t)(nl + 1 - old), old = nl + 1;
        if (n) GUARD("pty_data (replay)", K.surface->pty_data(id, old, n, 1));
    }
    if (p->log_pos) GUARD("pty_data (replay)", K.surface->pty_data(id, p->log, p->log_pos, 1));
}

void pty_clear_logs(void) {
    for (Pty *p = ptys; p; p = p->next) p->log_pos = 0, p->log_full = false;
}

/* ---- reading ----------------------------------------------------------- */

/* Take what is there (up to READ_MAX) and deliver it as one piece. */
static bool read_some(Pty *p) {
    static uint8_t buf[READ_MAX];
    size_t n = 0;
    bool eof = false;
    while (n < sizeof buf) {
        ssize_t r = read(p->fd, buf + n, sizeof buf - n);
        if (r > 0) { n += (size_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        eof = r == 0 || errno != EAGAIN;
        break;
    }
    if (n) {
        log_append(p, buf, n);
        GUARD("pty_data", K.surface->pty_data(p->id, buf, n, 0));
    }
    if (eof && p->reader) { /* the waiter reports the exit */
        dispatch_source_cancel(p->reader);
        dispatch_release(p->reader);
        p->reader = NULL;
    }
    return n > 0 && !eof;
}

/* ---- writing ----------------------------------------------------------- */

static void stop_writer(Pty *p) {
    if (!p->writer) return;
    dispatch_source_cancel(p->writer);
    dispatch_release(p->writer);
    p->writer = NULL;
}

static void flush_queue(Pty *p) {
    while (p->queue_off < p->queue.n) {
        ssize_t w = write(p->fd, p->queue.p + p->queue_off, p->queue.n - p->queue_off);
        if (w > 0) { p->queue_off += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EAGAIN) {
            if (p->writer) return;
            int fd = dup(p->fd); /* each source owns its fd and closes it when cancelled */
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            p->writer = dispatch_source_create(DISPATCH_SOURCE_TYPE_WRITE, (uintptr_t)fd, 0,
                                               dispatch_get_main_queue());
            dispatch_source_set_event_handler(p->writer, ^{ flush_queue(p); });
            dispatch_source_set_cancel_handler(p->writer, ^{ close(fd); });
            dispatch_resume(p->writer);
            return;
        }
        break; /* the shell is gone */
    }
    buf_free(&p->queue);
    p->queue_off = 0;
    stop_writer(p);
}

void pty_write(int id, const void *data, size_t n) {
    Pty *p = find(id);
    if (!p || !n) return;
    buf_add(&p->queue, data, n);
    if (!p->writer) flush_queue(p);
}

/* ---- life and death ---------------------------------------------------- */

static void unlink_pty(Pty *p) {
    for (Pty **pp = &ptys; *pp; pp = &(*pp)->next)
        if (*pp == p) { *pp = p->next; break; }
    stop_writer(p);
    if (p->reader) {
        dispatch_source_cancel(p->reader);
        dispatch_release(p->reader);
        p->reader = NULL;
    }
    close(p->fd);
    p->fd = -1;
}

static void child_exited(Pty *p) {
    int st = 0;
    waitpid(p->pid, &st, 0);
    if (p->fd >= 0) { /* not closed by the surface: deliver the last output, then the exit */
        for (int i = 0; i < 16 && read_some(p); i++) {}
        unlink_pty(p);
        GUARD("pty_exit", K.surface->pty_exit(p->id, exit_code(st)));
    }
    dispatch_source_cancel(p->waiter);
    dispatch_release(p->waiter);
    buf_free(&p->queue);
    free(p->log);
    free(p);
}

int pty_spawn_env(const ChiselSpawn *s, const char *const *changes) {
    struct passwd *pw = getpwuid(getuid());
    const char *shell = pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/zsh";
    const char *home = pw && pw->pw_dir ? pw->pw_dir : "/";
    const char *base = strrchr(shell, '/');
    char *login = strf("-%s", base ? base + 1 : shell); /* the leading '-' makes it a login shell */
    const char *login_argv[] = {login, NULL};
    const char *const *argv = s->argv ? s->argv : login_argv;
    const char *file = s->argv ? s->argv[0] : shell;
    const char *cwd = s->cwd ? s->cwd : home;
    char **env = env_with(changes);

    struct winsize ws = {.ws_col = (unsigned short)(s->cols > 0 ? s->cols : 80),
                         .ws_row = (unsigned short)(s->rows > 0 ? s->rows : 24)};
    struct termios t = {.c_iflag = TTYDEF_IFLAG | IUTF8, .c_oflag = TTYDEF_OFLAG,
                        .c_cflag = TTYDEF_CFLAG, .c_lflag = TTYDEF_LFLAG};
    memcpy(t.c_cc, ttydefchars, sizeof t.c_cc);
    cfsetspeed(&t, TTYDEF_SPEED);

    int fd = -1;
    pid_t pid = forkpty(&fd, NULL, &t, &ws);
    if (pid == 0) { /* child: only async-signal-safe calls until exec */
        extern char **environ;
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        for (int i = 1; i < NSIG; i++) signal(i, SIG_DFL);
        for (int i = 3; i < 1024; i++) close(i);
        if (chdir(cwd)) chdir(home);
        environ = env;
        execvp(file, (char *const *)argv);
        static const char msg[] = "chisel: cannot start this program\r\n";
        write(2, msg, sizeof msg - 1);
        _exit(127);
    }
    env_free(env);
    free(login);
    if (pid < 0) { klog("forkpty: %s", strerror(errno)); return -1; }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, O_NONBLOCK);

    Pty *p = calloc(1, sizeof *p);
    p->id = next_id++;
    p->fd = fd;
    p->pid = pid;
    Pty **tail = &ptys;
    while (*tail) tail = &(*tail)->next;
    *tail = p;

    int rfd = dup(fd);
    fcntl(rfd, F_SETFD, FD_CLOEXEC);
    p->reader = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)rfd, 0,
                                       dispatch_get_main_queue());
    dispatch_source_set_event_handler(p->reader, ^{ read_some(p); });
    dispatch_source_set_cancel_handler(p->reader, ^{ close(rfd); });
    dispatch_resume(p->reader);
    p->waiter = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)pid,
                                       DISPATCH_PROC_EXIT, dispatch_get_main_queue());
    dispatch_source_set_event_handler(p->waiter, ^{ child_exited(p); });
    dispatch_resume(p->waiter);
    return p->id;
}

int pty_spawn(const ChiselSpawn *s) {
    const char *env[] = {"TERM=xterm-256color", "COLORTERM=truecolor", "TERM_PROGRAM=Chisel",
                         "TERM_PROGRAM_VERSION=" CHISEL_VERSION, "TERM_SESSION_ID", "COLUMNS",
                         "LINES", getenv("LANG") ? NULL : "LANG=en_US.UTF-8", NULL};
    return pty_spawn_env(s, env);
}

void pty_resize(int id, int cols, int rows, int wpx, int hpx) {
    Pty *p = find(id);
    if (!p || cols < 1 || rows < 1) return;
    struct winsize ws = {(unsigned short)rows, (unsigned short)cols,
                         (unsigned short)wpx, (unsigned short)hpx};
    ioctl(p->fd, TIOCSWINSZ, &ws);
}

/* The surface closed this terminal: it gets no pty_exit for it. */
void pty_close(int id) {
    Pty *p = find(id);
    if (!p) return;
    pid_t fg = tcgetpgrp(p->fd);
    if (fg > 0 && fg != p->pid) kill(-fg, SIGHUP);
    kill(-p->pid, SIGHUP);
    unlink_pty(p);
}

void pty_hangup_all(void) {
    while (ptys) pty_close(ptys->id);
}

int pty_list(int *ids, int cap) {
    int n = 0;
    for (Pty *p = ptys; p; p = p->next, n++)
        if (n < cap) ids[n] = p->id;
    return n < cap ? n : cap;
}

pid_t pty_pid(int id) {
    Pty *p = find(id);
    return p ? p->pid : -1;
}

static pid_t foreground(int id) {
    Pty *p = find(id);
    pid_t pg = p ? tcgetpgrp(p->fd) : -1;
    return pg > 0 ? pg : p ? p->pid : -1;
}

int pty_cwd(int id, char *buf, size_t cap) {
    struct proc_vnodepathinfo info;
    pid_t pids[2] = {foreground(id), pty_pid(id)}; /* the group leader may be gone: try the shell */
    for (int i = 0; i < 2; i++) {
        if (pids[i] <= 0) continue;
        if (proc_pidinfo(pids[i], PROC_PIDVNODEPATHINFO, 0, &info, sizeof info) <= 0) continue;
        return strlcpy(buf, info.pvi_cdir.vip_path, cap) < cap ? 0 : -1;
    }
    return -1;
}

int pty_process(int id, char *buf, size_t cap) {
    pid_t pid = foreground(id);
    if (pid <= 0 || !cap) return -1;
    char name[2 * MAXCOMLEN + 1] = "";
    if (proc_name(pid, name, sizeof name) <= 0) return -1;
    strlcpy(buf, name, cap);
    return 0;
}
