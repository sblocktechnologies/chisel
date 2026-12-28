/* util.c: growable buffers, files, subprocesses. Thread-safe (no globals). */
#include "kernel.h"
#include <copyfile.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

void buf_add(Buf *b, const void *data, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + n + 1) cap *= 2;
        b->p = realloc(b->p, cap);
        b->cap = cap;
    }
    if (n) memcpy(b->p + b->n, data, n);
    b->n += n;
    b->p[b->n] = 0;
}

void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = NULL;
    int n = vasprintf(&s, fmt, ap);
    va_end(ap);
    if (n >= 0) buf_add(b, s, (size_t)n);
    free(s);
}

void buf_free(Buf *b) {
    free(b->p);
    *b = (Buf){0};
}

char *strf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = NULL;
    vasprintf(&s, fmt, ap);
    va_end(ap);
    return s;
}

bool read_file(const char *path, Buf *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char tmp[65536];
    size_t n;
    buf_add(out, "", 0);
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(out, tmp, n);
    fclose(f);
    return true;
}

double now_seconds(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

bool copy_path(const char *from, const char *to) {
    return copyfile(from, to, NULL, COPYFILE_DATA | COPYFILE_STAT | COPYFILE_RECURSIVE) == 0;
}

/* ---- subprocesses ------------------------------------------------------ */

char **env_with(const char *const *changes) {
    size_t have = 0, extra = 0, n = 0;
    while (environ[have]) have++;
    while (changes && changes[extra]) extra++;
    char **env = calloc(have + extra + 1, sizeof *env);
    for (size_t i = 0; i < have; i++) {
        size_t name = strcspn(environ[i], "=");
        bool changed = false;
        for (size_t j = 0; j < extra; j++)
            changed |= strcspn(changes[j], "=") == name && !strncmp(changes[j], environ[i], name);
        if (!changed) env[n++] = strdup(environ[i]);
    }
    for (size_t j = 0; j < extra; j++)
        if (strchr(changes[j], '=')) env[n++] = strdup(changes[j]);
    return env;
}

void env_free(char **env) {
    for (char **e = env; e && *e; e++) free(*e);
    free(env);
}

pid_t spawn_program(const char *const *argv, char **env, const char *cwd, int out, int err) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (out >= 0) posix_spawn_file_actions_adddup2(&fa, out, 1);
    else posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    if (err >= 0) posix_spawn_file_actions_adddup2(&fa, err, 2);
    else posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    if (cwd) posix_spawn_file_actions_addchdir_np(&fa, cwd);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &all);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT |
                                      POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    pid_t pid = -1;
    int e = posix_spawnp(&pid, argv[0], &fa, &at, (char *const *)argv, env ? env : environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    errno = e;
    return e ? -1 : pid;
}

int exit_code(int st) { return WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st); }

int run_program(const char *const *argv, const char *cwd, double timeout, Buf *out) {
    int fds[2];
    if (pipe(fds)) return -1;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    pid_t pid = spawn_program(argv, NULL, cwd, fds[1], fds[1]);
    close(fds[1]);
    if (pid < 0) {
        buf_printf(out, "cannot run %s: %s\n", argv[0], strerror(errno));
        close(fds[0]);
        return -1;
    }
    double end = now_seconds() + timeout;
    int st = 0;
    /* Stop when the program exits, even if something it left behind still
     * holds the pipe open. */
    for (bool exited = false, eof = false;;) {
        char tmp[16384];
        ssize_t n = eof ? -1 : read(fds[0], tmp, sizeof tmp);
        if (n > 0) { buf_add(out, tmp, (size_t)n); continue; }
        if (n == 0) eof = true;
        if (exited) break;
        if (waitpid(pid, &st, WNOHANG) == pid) { exited = true; continue; }
        if (now_seconds() > end) {
            kill(-pid, SIGKILL);
            waitpid(pid, &st, 0);
            buf_printf(out, "%s: stopped after %.0f seconds\n", argv[0], timeout);
            break;
        }
        struct pollfd pf = {.fd = eof ? -1 : fds[0], .events = POLLIN};
        poll(&pf, 1, 10);
    }
    close(fds[0]);
    return exit_code(st);
}
