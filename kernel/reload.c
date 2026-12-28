/* reload.c: the user's Chisel directory, and loading, swapping and recovering
 * surfaces. update.c merges new stock versions into it.
 *
 *   ~/.chisel/surface/                     source the user's agent edits
 *   ~/.chisel/build/surface.dylib          output of the user's Makefile
 *   ~/.chisel/build/live/surface.<n>.dylib passed `chisel check` and was swapped in;
 *                                         the highest n is the last good one
 *   ... /surface.<n>.crashed              crashed later; never loaded again */
#include "kernel.h"
#include <Block.h>
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define KEEP_VERSIONS 10

static bool first_launch;
dispatch_queue_t worker; /* builds, checks and git, one at a time */

static bool exists(const char *path) { return access(path, F_OK) == 0; }

static char *version_path(int n, const char *ext) {
    return strf("%s/build/live/surface.%d.%s", K.home, n, ext);
}

/* Highest version with this extension, or with any extension when ext is NULL. */
static int newest(const char *ext) {
    char *dir = strf("%s/build/live", K.home);
    DIR *d = opendir(dir);
    int best = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        int n = 0;
        char tail[32] = "";
        if (sscanf(e->d_name, "surface.%d.%31s", &n, tail) != 2) continue;
        if (n > best && (!ext || !strcmp(ext, tail))) best = n;
    }
    if (d) closedir(d);
    free(dir);
    return best;
}

/* ---- the user's directory ----------------------------------------------- */

static void make_dir(const char *name) {
    char *path = strf("%s/%s", K.home, name);
    mkdir(path, 0755);
    free(path);
}

static void install_file(const char *from_dir, const char *name, const char *dir, bool replace) {
    char *from = strf("%s/%s", from_dir, name), *to = strf("%s/%s", dir, name);
    if (replace) unlink(to);
    if (!exists(to) && exists(from) && !copy_path(from, to))
        klog("cannot copy %s: %s", from, strerror(errno));
    free(from);
    free(to);
}

int git(const char *const *args, Buf *out) {
    const char *argv[16] = {"/usr/bin/git"};
    for (int i = 0; args[i] && i < 14; i++) argv[i + 1] = args[i];
    Buf unread = {0};
    int code = run_program(argv, K.home, 30, out ? out : &unread);
    buf_free(&unread);
    return code;
}

void stock_files(const char *dir) {
    char *templates = strf("%s/userdir", K.resources);
    DIR *d = opendir(templates);
    for (struct dirent *e; d && (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) install_file(templates, e->d_name, dir, false);
    if (d) closedir(d);
    free(templates);
    install_file(K.resources, "surface", dir, false);
}

void home_setup(void) {
    worker = dispatch_queue_create("chisel.worker", DISPATCH_QUEUE_SERIAL);
    mkdir(K.home, 0700);
    make_dir("build");
    make_dir("build/live");
    make_dir("bin");

    char *source = strf("%s/surface", K.home);
    bool first = first_launch = !exists(source);
    free(source);
    if (first) {
        stock_files(K.home);
        make_dir("tests");
        if (!newest(NULL)) { /* the source is the stock source, so its build is the stock dylib */
            char *stock = strf("%s/surface.dylib", K.resources), *v1 = version_path(1, "dylib");
            copy_path(stock, v1);
            free(stock);
            free(v1);
        }
    }
    install_file(K.resources, "chisel.h", K.home, true); /* always the running kernel's contract */
    char *link = strf("%s/bin/chisel", K.home);
    unlink(link);
    symlink(K.exe, link);
    free(link);

    char *repo = strf("%s/.git", K.home);
    bool new_repo = !exists(repo);
    dispatch_async(worker, ^{
        Buf out = {0};
        /* Local settings, so commits work without the user's git setup. */
        int rc = new_repo && (GIT(&out, "init", "-q") || GIT(&out, "config", "user.name", "Chisel") ||
                 GIT(&out, "config", "user.email", "chisel@localhost") ||
                 GIT(&out, "config", "commit.gpgsign", "false") ||
                 GIT(&out, "config", "core.hooksPath", ".git/hooks"));
        if (rc) klog("git setup failed: %s", out.p ? out.p : "");
        else update_sync();
        buf_free(&out);
    });
    free(repo);
}

/* ---- loading ------------------------------------------------------------ */

const ChiselSurface *surface_load(const char *path, Buf *error) {
    static int serial;
    /* dlopen returns the old image for a path it knows, with its old globals.
     * So load a copy under a new name and delete the name. Old images are never
     * unloaded: they are small, and something may still point into them. */
    char *copy = strf("%s/build/live/.run-%d-%d.dylib", K.home, getpid(), ++serial);
    const ChiselSurface *s = NULL;
    void *lib = NULL;
    if (!copy_path(path, copy)) buf_printf(error, "cannot copy %s: %s\n", path, strerror(errno));
    else if (!(lib = dlopen(copy, RTLD_NOW | RTLD_LOCAL))) buf_printf(error, "%s\n", dlerror());
    unlink(copy);
    free(copy);
    if (!lib) return NULL;
    const ChiselSurface *(*entry)(void) = (const ChiselSurface *(*)(void))dlsym(lib, "chisel_surface_entry");
    if (!entry) { buf_printf(error, "no exported symbol chisel_surface_entry\n"); return NULL; }
    s = entry();
    if (!s) { buf_printf(error, "chisel_surface_entry returned NULL\n"); return NULL; }
    if (s->api_version != CHISEL_API_VERSION) {
        buf_printf(error, "api_version is %d, this kernel needs %d\n", s->api_version, CHISEL_API_VERSION);
        return NULL;
    }
    if (!s->init || !s->shutdown || !s->resize || !s->focus || !s->key || !s->mouse || !s->pty_data ||
        !s->pty_exit || !s->frame || !s->agent || !s->notice || !s->dump_text) {
        buf_printf(error, "a function in ChiselSurface is NULL\n");
        return NULL;
    }
    return s;
}

/* Swap to s. False if it crashed while starting. */
static bool install(const ChiselSurface *s, int version, int reloaded) {
    GUARD("shutdown", K.surface->shutdown());
    memset(K.atlas, 0, CHISEL_ATLAS_SIZE * CHISEL_ATLAS_SIZE * 4);
    K.dirty_x0 = K.dirty_y0 = 0;
    K.dirty_x1 = K.dirty_y1 = CHISEL_ATLAS_SIZE;
    K.nquads = 0;
    input_reset();
    K.surface = s;
    K.surface_version = version;
    GUARD("init", K.surface->init(&K.host, K.width, K.height, K.scale, reloaded));
    GUARD("focus", K.surface->focus(K.focused));
    if (K.swapped) K.swapped();
    if (K.surface) frame_run();
    return K.surface == s;
}

/* The best surface to run: the newest good version, or stock (version 0). */
static const ChiselSurface *load_best(bool stock_only, int *version) {
    Buf err = {0};
    const ChiselSurface *s = NULL;
    for (int n; !s && !stock_only && (n = newest("dylib"));) {
        char *path = version_path(n, "dylib"), *bad = version_path(n, "refused");
        *version = n;
        s = surface_load(path, &err);
        if (!s) { klog("surface %d refused: %s", n, err.p); rename(path, bad); }
        free(path);
        free(bad);
    }
    if (!s) {
        char *stock = strf("%s/surface.dylib", K.resources);
        *version = 0;
        err.n = 0;
        s = surface_load(stock, &err);
        if (!s) {
            klog("cannot load the stock surface: %s", err.p);
            fprintf(stderr, "chisel: cannot load the stock surface %s: %s", stock, err.p);
            exit(1);
        }
        free(stock);
    }
    buf_free(&err);
    return s;
}

void surface_start(bool safe) {
    int version;
    const ChiselSurface *s = load_best(safe, &version);
    install(s, version, 0);
    if (safe) surface_notice(CHISEL_NOTICE_INFO, "Safe mode: this is the stock surface.");
    else if (!version) reload("Build from source", NULL); /* build/ was emptied */
    if (first_launch) surface_notice(CHISEL_NOTICE_INFO, "Press ⌘K and ask Claude to change this terminal. The menus list every shortcut.");
    first_launch = false;
    update_refresh(true);
}

void surface_restart(void) {
    Buf err = {0};
    char *path = K.surface_version ? version_path(K.surface_version, "dylib") : strf("%s/surface.dylib", K.resources);
    const ChiselSurface *s = K.surface ? surface_load(path, &err) : NULL;
    if (s) install(s, K.surface_version, 1);
    buf_free(&err);
    free(path);
}

/* ---- crash recovery ------------------------------------------------------ */

static void recover(void) {
    if (K.surface) return; /* a reload got there first */
    int crashed = K.surface_version, version;
    char where[64];
    strlcpy(where, guard.where, sizeof where);
    const ChiselSurface *s = load_best(crashed == 0, &version);
    if (!install(s, version, 1)) return; /* crashed too: another recover() is queued */
    klog("recovered with surface %d", version);
    if (version) surface_notice(CHISEL_NOTICE_ERROR, "Chisel's surface crashed in %s. Restored version %d. See %s/crash.log", where, version, K.home);
    else surface_notice(CHISEL_NOTICE_ERROR, "Chisel's surface crashed in %s. Restored the stock surface. See %s/crash.log", where, K.home);
}

void surface_crashed(void) {
    static double stock_crashes[3];
    K.surface = NULL;
    if (K.crashed) { K.crashed(); return; }

    Buf b = {0};
    time_t t = time(NULL);
    char when[32], *path = strf("%s/crash.log", K.home);
    strftime(when, sizeof when, "%F %T", localtime(&t));
    buf_printf(&b, "%s surface %d: ", when, K.surface_version);
    guard_describe(&b);
    FILE *f = fopen(path, "a");
    if (f) { fwrite(b.p, 1, b.n, f); fclose(f); }
    klog("surface %d crashed: %s", K.surface_version, b.p);
    buf_free(&b);
    free(path);

    if (K.surface_version) {
        char *from = version_path(K.surface_version, "dylib"), *to = version_path(K.surface_version, "crashed");
        rename(from, to);
        free(from);
        free(to);
    } else {
        /* Stock again and again: maybe the replayed output or saved state is
         * what kills it, so drop those once, then give up. */
        double now = now_seconds();
        if (stock_crashes[1] && now - stock_crashes[1] < 60) {
            fprintf(stderr, "chisel: the stock surface keeps crashing; see %s/crash.log\n", K.home);
            pty_hangup_all();
            _exit(70);
        }
        if (stock_crashes[0] && now - stock_crashes[0] < 60) { pty_clear_logs(); state_clear(); }
        stock_crashes[1] = stock_crashes[0] && now - stock_crashes[0] < 60 ? now : 0;
        stock_crashes[0] = now;
    }
    dispatch_async(dispatch_get_main_queue(), ^{ recover(); });
}

/* ---- reload -------------------------------------------------------------- */

typedef struct Job {
    int (^before)(Buf *, char **);
    char *message;
    void (^done)(bool, const char *);
    Buf out;        /* what the caller gets to read */
    const char *failed; /* the stage that failed, or NULL */
    int version;
} Job;

static bool busy;
bool reload_busy(void) { return busy; }

static void job_done(Job *j) {
    busy = false;
    update_refresh(false);
    if (j->failed && *j->failed) {
        const char *hint = j->out.p ? strstr(j->out.p, "error:") : NULL;
        if (!hint && j->out.p) hint = strstr(j->out.p, "FAIL");
        surface_notice(CHISEL_NOTICE_ERROR, "Reload failed (%s)%s%.*s", j->failed, hint ? ": " : "",
                       hint ? (int)strcspn(hint, "\n") : 0, hint ? hint : "");
        buf_printf(&j->out, "\nReload FAILED (%s). Nothing was swapped or committed.\n", j->failed);
    }
    if (j->before) Block_release(j->before);
    if (j->done) { j->done(!j->failed, j->out.p ? j->out.p : ""); Block_release(j->done); }
    buf_free(&j->out);
    free(j->message);
    free(j);
}

/* The menus are only as true as the `shortcuts` file. Say so when a staged change
 * looks like it is about keys or the mouse and leaves the file alone. A guess, so
 * it is only a note. */
static void remind_shortcuts(Buf *out) {
    static const char *const signs[] = {"case '", "== '", "CHISEL_KEY_", "CHISEL_MOD_", "CHISEL_MOUSE_", "clicks"};
    Buf diff = {0};
    bool about_keys = false;
    if (GIT(NULL, "ls-files", "--error-unmatch", "shortcuts") == 0 && GIT(NULL, "diff", "--cached", "--quiet", "--", "shortcuts") == 0)
        GIT(&diff, "diff", "--cached", "--no-color", "--no-ext-diff", "-U0", "--", "surface");
    char *rest = diff.p, *line;
    while ((line = strsep(&rest, "\n")))
        for (size_t i = 0; i < sizeof signs / sizeof *signs && (*line == '+' || *line == '-'); i++)
            if (strstr(line, signs[i])) about_keys = true;
    if (about_keys) buf_printf(out, "Note: this changes code for keys or the mouse, and not the file `shortcuts`. If a shortcut or gesture "
                                    "is new, different or gone, change its line there and reload again.\n");
    buf_free(&diff);
}

/* Main thread: the build passed. */
static void job_swap(Job *j) {
    char *path = version_path(j->version, "dylib");
    const ChiselSurface *s = surface_load(path, &j->out);
    if (!s) j->failed = "load", unlink(path);
    else if (!install(s, j->version, 1)) {
        j->failed = "crashed on start; restoring the previous surface";
        guard_describe(&j->out);
    }
    free(path);
    if (j->failed) { job_done(j); return; }
    klog("surface %d is live: %s", j->version, j->message);
    surface_notice(CHISEL_NOTICE_INFO, "Reloaded: %s", j->message);
    buf_printf(&j->out, "\nReloaded: surface %d is live.\n", j->version);
    dispatch_async(worker, ^{
        Buf git_out = {0};
        int added = GIT(&git_out, "add", "-A");
        if (!added) remind_shortcuts(&j->out);
        if (!added && GIT(&git_out, "commit", "-q", "-m", j->message) == 0)
            GIT(&j->out, "log", "-1", "--format=Committed %h: %s");
        else if (GIT(&git_out, "diff", "--cached", "--quiet") == 0) buf_printf(&j->out, "No source changes to commit.\n");
        else buf_printf(&j->out, "Warning: git commit failed: %s\n", git_out.p ? git_out.p : "");
        buf_free(&git_out);
        for (int n = j->version - KEEP_VERSIONS, i = 0; n > 0 && i < 5; n--, i++)
            for (int e = 0; e < 3; e++) {
                char *old = version_path(n, (const char *[]){"dylib", "crashed", "refused"}[e]);
                unlink(old);
                free(old);
            }
        dispatch_async(dispatch_get_main_queue(), ^{ job_done(j); });
    });
}

/* This reload will commit a merge (see update.c): are conflicts left in it? */
static bool conflicts_left(Buf *out) {
    if (GIT(out, "grep", "-nE", "^(<<<<<<<|>>>>>>>) ")) return false;
    buf_printf(out, "error: conflict markers are left in the files above. Resolve them, then reload again.\n");
    return true;
}

/* Worker thread. */
static void job_build(Job *j) {
    int step = j->before ? j->before(&j->out, &j->message) : STEP_BUILD;
    if (step != STEP_BUILD) {
        if (step == STEP_FAILED) j->failed = ""; /* the text says it all */
        dispatch_async(dispatch_get_main_queue(), ^{ job_done(j); });
        return;
    }
    bool merging = update_merging();
    char *built = strf("%s/build/surface.dylib", K.home);
    const char *make[] = {"/usr/bin/make", "-C", K.home, NULL};
    const char *check[] = {K.exe, "check", built, NULL}, *test[] = {"/usr/bin/make", "-C", K.home, "test", NULL};
    if (merging && conflicts_left(&j->out)) j->failed = "unresolved conflicts";
    else if (run_program(make, K.home, 120, &j->out)) j->failed = "build";
    else if (run_program(check, K.home, 120, &j->out)) j->failed = "contracts";
    /* Two people's changes can each be right and break the other: only tests tell. */
    else if (merging && run_program(test, K.home, 240, &j->out)) j->failed = "tests";
    else {
        j->version = newest(NULL) + 1;
        char *path = version_path(j->version, "dylib");
        if (!copy_path(built, path)) {
            buf_printf(&j->out, "cannot copy to %s: %s\n", path, strerror(errno));
            j->failed = "copy";
        }
        free(path);
    }
    free(built);
    dispatch_async(dispatch_get_main_queue(), ^{ if (j->failed) job_done(j); else job_swap(j); });
}

static void start_job(const char *message, int (^before)(Buf *, char **), void (^done)(bool, const char *)) {
    if (busy) {
        if (done) done(false, "A reload is already running. Wait for it, then try again.\n");
        return;
    }
    busy = true;
    Job *j = calloc(1, sizeof *j);
    j->message = strdup(message && *message ? message : "Reload");
    if (before) j->before = Block_copy(before);
    if (done) j->done = Block_copy(done);
    dispatch_async(worker, ^{ job_build(j); });
}

void reload(const char *message, void (^done)(bool, const char *)) { start_job(message, NULL, done); }
void reload_after(int (^before)(Buf *, char **), void (^done)(bool, const char *)) { start_job(NULL, before, done); }
