/* history.c: see history.h. Reading order: turns, one log, the list of logs. */
#include "history.h"
#include "stream.h"

#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>

#define RECENT  (8 * 3600) /* seconds; agent_start's rule, see chisel.h */
#define STOPPED (128 + 15) /* the exit code after agent_stop (SIGTERM) */

/* ---- turns --------------------------------------------------------------- */
typedef struct Turns { Turn *t; int n; } Turns;

static Turns shown; /* the conversation on show */

static void add_turn(Turns *list, const char *prompt) {
    if (list->n % 32 == 0) list->t = realloc(list->t, (size_t)(list->n + 32) * sizeof *list->t);
    if (!list->t) abort();
    list->t[list->n++] = (Turn){.prompt = strdup(prompt)};
}

static void clear(Turns *list) {
    for (int i = 0; i < list->n; i++) free(list->t[i].prompt), free(list->t[i].answer);
    free(list->t);
    *list = (Turns){0};
}

static void answer(Turns *list, const char *text, int failed) {
    if (!list->n) return;
    Turn *last = &list->t[list->n - 1];
    last->failed = failed;
    if (*text) free(last->answer), last->answer = strdup(text);
}

static void end(Turns *list, int code) {
    char text[64] = "Done.";
    if (!list->n) return;
    if (code == STOPPED) strlcpy(text, "Stopped.", sizeof text), code = 0;
    else if (code) snprintf(text, sizeof text, "Claude stopped with exit code %d.", code);
    const Turn *last = &list->t[list->n - 1];
    answer(list, last->answer ? "" : text, last->failed || code);
}

static void feed(Turns *list, const char *line, size_t n) {
    static char text[16384]; /* longer answers are cut */
    switch (stream_read(line, n, text, sizeof text)) {
        case STREAM_PROMPT: add_turn(list, text); break;
        case STREAM_RESULT: answer(list, text, 0); break;
        case STREAM_FAILED: answer(list, text, 1); break;
        case STREAM_EXIT:   end(list, atoi(text)); break;
    }
}

void history_ask(const char *prompt) { add_turn(&shown, prompt); }
void history_feed(const char *line, size_t n) { feed(&shown, line, n); }
void history_end(int exit_code) { end(&shown, exit_code); }
const Turn *history_turns(int *count) { *count = shown.n; return shown.t; }

/* ---- one log ------------------------------------------------------------- */
static void log_path(const char *name, char *path) {
    snprintf(path, PATH_MAX, "%s/sessions/%s.jsonl", host->user_dir(), name);
}

/* Logs grow to megabytes, nearly all of it tool output: only the kernel's own
 * lines and results are worth a closer look. */
static void read_log(const char *name, Turns *list) {
    char path[PATH_MAX], *line = NULL;
    size_t cap = 0;
    log_path(name, path);
    FILE *f = fopen(path, "r");
    for (ssize_t n; f && (n = getline(&line, &cap, f)) > 0;)
        if (!strncmp(line, "{\"type\":\"chisel\"", 16) || strstr(line, "\"type\":\"result\"")) feed(list, line, (size_t)n);
    free(line);
    if (f) fclose(f);
}

void history_open(const char *name) {
    clear(&shown);
    if (*name) read_log(name, &shown);
}

int history_current(char *name, size_t cap) {
    char path[PATH_MAX];
    struct stat st;
    snprintf(path, sizeof path, "%s/sessions/current", host->user_dir());
    FILE *f = fopen(path, "r");
    if (!f || !fgets(name, (int)cap, f)) *name = 0;
    if (f) fclose(f);
    name[strcspn(name, "\n")] = 0;
    log_path(name, path);
    if (strchr(name, '/') || stat(path, &st)) *name = 0;
    return *name && time(NULL) - st.st_mtime < RECENT;
}

/* ---- the list of logs ------------------------------------------------------ */
static Session *sessions;
static Turns recalled; /* requests for history_prompt, latest first */
static int session_count, recalled_sessions; /* the sessions those come from so far */

static int last_used_first(const void *a, const void *b) {
    const Session *s = a, *t = b;
    return s->used != t->used ? (s->used < t->used ? 1 : -1) : strcmp(t->name, s->name);
}

int history_sessions(void) {
    char path[PATH_MAX];
    struct stat st;
    struct dirent *e;
    while (session_count) free(sessions[--session_count].first);
    recalled_sessions = 0;
    clear(&recalled);
    snprintf(path, sizeof path, "%s/sessions", host->user_dir());
    DIR *dir = opendir(path);
    while (dir && (e = readdir(dir))) {
        char *dot = strrchr(e->d_name, '.');
        if (!dot || strcmp(dot, ".jsonl") || dot - e->d_name >= (long)sizeof sessions->name) continue;
        *dot = 0;
        log_path(e->d_name, path);
        if (stat(path, &st)) continue;
        if (session_count % 64 == 0) sessions = realloc(sessions, (size_t)(session_count + 64) * sizeof *sessions);
        if (!sessions) abort();
        sessions[session_count] = (Session){.used = st.st_mtime};
        strlcpy(sessions[session_count++].name, e->d_name, sizeof sessions->name);
    }
    if (dir) closedir(dir);
    if (session_count) qsort(sessions, (size_t)session_count, sizeof *sessions, last_used_first);
    return session_count;
}

const Session *history_session(int i) {
    Session *s = &sessions[i];
    Turns turns = {0};
    if (s->first) return s;
    read_log(s->name, &turns);
    s->first = strdup(turns.n ? turns.t[0].prompt : "(empty)");
    s->turns = turns.n;
    clear(&turns);
    return s;
}

const char *history_prompt(int i) {
    while (i >= recalled.n && recalled_sessions < session_count) {
        Turns turns = {0};
        read_log(sessions[recalled_sessions++].name, &turns);
        for (int t = turns.n - 1; t >= 0; t--) /* like a shell, skip repeats */
            if (!recalled.n || strcmp(recalled.t[recalled.n - 1].prompt, turns.t[t].prompt)) add_turn(&recalled, turns.t[t].prompt);
        clear(&turns);
    }
    return i < recalled.n ? recalled.t[i].prompt : NULL;
}
