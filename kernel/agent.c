/* agent.c: runs Claude Code headless in the user's Chisel directory and passes
 * its output to the surface, line by line. One agent at a time. */
#include "kernel.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char preamble[] =
    "You are customizing Chisel, the terminal emulator the user is looking at right now. "
    "Read ./AGENTS.md first and follow it. The user asks:\n\n";
static const char again[] = "The user of this Chisel terminal asks next:\n\n";
static const char tools[] =
    "Read,Edit,Write,Glob,Grep,Bash(make:*),Bash(./bin/chisel:*),Bash(git:*),Bash(chmod:*)";

/* ---- finding claude ----------------------------------------------------- */

static dispatch_group_t finding;
static char *login_path; /* the user's PATH; apps started from the Dock get a bare one */

/* Ask the login shell for its PATH, in the background: a slow rc file must not
 * delay the window. */
void agent_find(void) {
    finding = dispatch_group_create();
    dispatch_group_async(finding, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        struct passwd *pw = getpwuid(getuid());
        const char *argv[] = {pw && *pw->pw_shell ? pw->pw_shell : "/bin/zsh", "-lic",
                              "printf '\\nCHISEL_PATH=%s\\n' \"$PATH\"", NULL};
        Buf out = {0};
        run_program(argv, NULL, 10, &out);
        static const char mark[] = "\nCHISEL_PATH=";
        char *at = out.p ? strstr(out.p, mark) : NULL;
        if (at) at += sizeof mark - 1, login_path = strndup(at, strcspn(at, "\n"));
        buf_free(&out);
    });
}

static char *find_claude(void) {
    if (finding) dispatch_group_wait(finding, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC));
    const char *home = getenv("HOME");
    char *dirs = strf("%s:/opt/homebrew/bin:%s/.local/bin:/usr/local/bin",
                      login_path ? login_path : "/usr/bin", home ? home : "");
    char *found = NULL, *rest = dirs, *dir;
    while (!found && (dir = strsep(&rest, ":"))) {
        char *path = strf("%s/claude", dir);
        if (*dir == '/' && access(path, X_OK) == 0) found = path;
        else free(path);
    }
    free(dirs);
    return found;
}

/* ---- running it --------------------------------------------------------- */

static pid_t agent_pid;
static int agent_fd;
static Buf line;
static dispatch_source_t reader, waiter;

/* ---- sessions: every run is logged, and a follow-up continues the last one -- */

static FILE *session_log;  /* sessions/<name>.jsonl of the running agent */
static char *asked;        /* its prompt, to ask again if the session cannot be resumed */
static bool resumed, answered;

static char *session_file(const char *name, const char *ext) {
    return strf("%s/sessions/%s%s", K.home, name, ext);
}

static void log_json_string(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(session_log, "\\%c", c);
        else if (c == '\n') fputs("\\n", session_log);
        else if (c < 0x20) fprintf(session_log, "\\u%04x", c);
        else fputc(c, session_log);
    }
}

/* The Claude session id a log last recorded, malloc'd, or NULL. */
static char *claude_session(const char *name) {
    char *path = session_file(name, ".jsonl"), *id = NULL;
    Buf log = {0};
    if (read_file(path, &log) && log.p) {
        static const char key[] = "\"session_id\":\"";
        for (char *at = log.p, *next; (next = strstr(at, key)); at = next + 1) {
            const char *v = next + sizeof key - 1;
            size_t n = strspn(v, "0123456789abcdefABCDEF-");
            if (n >= 8 && n < 64 && v[n] == '"') { free(id); id = strndup(v, n); }
        }
    }
    buf_free(&log);
    free(path);
    return id;
}

/* The session a plain agent_start continues: the current one, if used lately. */
static char *recent_session(void) {
    char *path = session_file("current", ""), *name = NULL;
    Buf cur = {0};
    if (read_file(path, &cur) && cur.n) {
        cur.p[strcspn(cur.p, "\n")] = 0;
        char *log = session_file(cur.p, ".jsonl");
        struct stat st;
        if (!strchr(cur.p, '/') && stat(log, &st) == 0 && time(NULL) - st.st_mtime < 8 * 3600) name = strdup(cur.p);
        free(log);
    }
    buf_free(&cur);
    free(path);
    return name;
}

/* Open the log for this run and note the prompt. */
static void session_open(const char *name, const char *prompt) {
    char *dir = strf("%s/sessions", K.home), *path = session_file(name, ".jsonl");
    char *cur = session_file("current", "");
    mkdir(dir, 0700);
    FILE *f = fopen(cur, "w");
    if (f) { fprintf(f, "%s\n", name); fclose(f); }
    session_log = fopen(path, "a");
    if (session_log) {
        fprintf(session_log, "{\"type\":\"chisel\",\"event\":\"prompt\",\"time\":%ld,\"prompt\":\"", (long)time(NULL));
        log_json_string(prompt);
        fputs("\"}\n", session_log);
        fflush(session_log);
    }
    free(dir); free(path); free(cur);
}

static void session_line(const char *p, size_t n) {
    static const char said[] = "\"type\":\"assistant\"";
    if (memmem(p, n, said, sizeof said - 1)) answered = true;
    if (!session_log) return;
    fwrite(p, 1, n, session_log);
    fputc('\n', session_log);
    fflush(session_log);
}

static void session_close(int code) {
    if (!session_log) return;
    fprintf(session_log, "{\"type\":\"chisel\",\"event\":\"exit\",\"time\":%ld,\"code\":%d}\n", (long)time(NULL), code);
    fclose(session_log);
    session_log = NULL;
}

static void read_output(void) {
    char tmp[16384];
    ssize_t n;
    while ((n = read(agent_fd, tmp, sizeof tmp)) > 0) {
        for (char *p = tmp, *end = tmp + n; p < end;) {
            char *nl = memchr(p, '\n', (size_t)(end - p));
            buf_add(&line, p, (size_t)((nl ? nl : end) - p));
            if (!nl) break;
            if (line.n) {
                session_line(line.p, line.n);
                GUARD("agent", K.surface->agent(CHISEL_AGENT_LINE, line.p, line.n));
            }
            line.n = 0;
            p = nl + 1;
        }
    }
    if (n == 0 && reader) {
        dispatch_source_cancel(reader);
        dispatch_release(reader);
        reader = NULL;
    }
}

static void finished(void) {
    int st = 0;
    waitpid(agent_pid, &st, 0);
    read_output();
    if (line.n) {
        session_line(line.p, line.n);
        GUARD("agent", K.surface->agent(CHISEL_AGENT_LINE, line.p, line.n));
    }
    buf_free(&line);
    if (reader) { dispatch_source_cancel(reader); dispatch_release(reader); reader = NULL; }
    dispatch_source_cancel(waiter);
    dispatch_release(waiter);
    int code = exit_code(st);
    klog("agent %d exited with %d", agent_pid, code);
    agent_pid = 0;
    session_close(code);
    char *ask = asked;
    asked = NULL;
    if (resumed && !answered && code && code != 128 + SIGTERM) { /* Claude Code no longer has that session */
        surface_notice(CHISEL_NOTICE_INFO, "That Claude session is gone. Starting a new one.");
        int again_ok = agent_start_in(ask, NULL);
        free(ask);
        if (again_ok == 0) return;
    } else free(ask);
    if (code && code != 128 + SIGTERM) { /* show the last thing it said on stderr */
        Buf err = {0};
        char *path = strf("%s/agent.log", K.home);
        read_file(path, &err);
        while (err.n && err.p[err.n - 1] == '\n') err.p[--err.n] = 0;
        char *last = err.n ? strrchr(err.p, '\n') : NULL;
        if (err.n) surface_notice(CHISEL_NOTICE_ERROR, "Agent: %.200s", last ? last + 1 : err.p);
        free(path);
        buf_free(&err);
    }
    char text[16];
    snprintf(text, sizeof text, "%d", code);
    GUARD("agent", K.surface->agent(CHISEL_AGENT_EXIT, text, strlen(text)));
}

int agent_running(void) { return agent_pid != 0; }

int agent_start(const char *prompt) {
    char *name = agent_pid ? NULL : recent_session();
    int r = agent_start_in(prompt, name);
    free(name);
    return r;
}

int agent_start_in(const char *prompt, const char *session) {
    if (agent_pid || !prompt || !*prompt) return -1;
    if (session && (strchr(session, '/') || !*session)) session = NULL;
    const char *override = getenv("CHISEL_AGENT_CMD");
    char *cmd = override && *override ? strdup(override) : find_claude();
    if (!cmd) {
        surface_notice(CHISEL_NOTICE_ERROR, "Claude Code is not installed (no `claude` on your PATH).");
        return -1;
    }
    char *claude_id = session ? claude_session(session) : NULL;
    char name[32];
    time_t t = time(NULL);
    size_t stamp = strftime(name, sizeof name, "%Y%m%d-%H%M%S", localtime(&t));
    for (int n = 2; !claude_id; n++) { /* two new sessions in one second */
        char *log = session_file(name, ".jsonl");
        bool taken = access(log, F_OK) == 0;
        free(log);
        if (!taken) break;
        snprintf(name + stamp, sizeof name - stamp, "-%d", n);
    }
    if (claude_id) snprintf(name, sizeof name, "%.31s", session);
    char *full = strf("%s%s", claude_id ? again : preamble, prompt);
    const char *argv[] = {cmd, "-p", full, "--output-format", "stream-json", "--verbose",
                          "--permission-mode", "acceptEdits", "--allowedTools", tools,
                          claude_id ? "--resume" : NULL, claude_id, NULL};
    char *path = login_path ? strf("PATH=%s", login_path) : NULL;
    const char *changes[] = {"CLAUDECODE", "CLAUDE_CODE_ENTRYPOINT", path, NULL};
    char **env = env_with(changes);
    char *errpath = strf("%s/agent.log", K.home);
    int err = open(errpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int fds[2] = {-1, -1};
    pid_t pid = -1;
    if (pipe(fds) == 0) {
        for (int i = 0; i < 2; i++) fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        pid = spawn_program(argv, env, K.home, fds[1], err);
        close(fds[1]);
    }
    if (pid < 0) {
        surface_notice(CHISEL_NOTICE_ERROR, "Cannot start %s: %s", cmd, strerror(errno));
        if (fds[0] >= 0) close(fds[0]);
    } else {
        klog("agent %d started: %s (session %s%s)", pid, cmd, name, claude_id ? ", resumed" : "");
        agent_pid = pid;
        resumed = claude_id != NULL;
        answered = false;
        free(asked);
        asked = strdup(prompt);
        session_open(name, prompt);
        int fd = agent_fd = fds[0];
        fcntl(fd, F_SETFL, O_NONBLOCK);
        reader = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(reader, ^{ read_output(); });
        dispatch_source_set_cancel_handler(reader, ^{ close(fd); });
        dispatch_resume(reader);
        waiter = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)pid, DISPATCH_PROC_EXIT,
                                        dispatch_get_main_queue());
        dispatch_source_set_event_handler(waiter, ^{ finished(); });
        dispatch_resume(waiter);
    }
    if (err >= 0) close(err);
    free(errpath);
    env_free(env);
    free(path);
    free(full);
    free(claude_id);
    free(cmd);
    return pid < 0 ? -1 : 0;
}

/* It leads its own process group, so its builds stop with it. */
void agent_stop(void) {
    if (agent_pid) kill(-agent_pid, SIGTERM);
}
