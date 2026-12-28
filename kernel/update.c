/* update.c: brings a new stock surface into the user's customized one.
 *
 * The user's directory is a git repository. The branch `stock` holds the stock
 * source as each app version shipped it; the user's work is on their own branch.
 * An update is a merge of `stock`:
 *
 *   pending    `stock` has commits that HEAD lacks
 *   merging    git merge has run and is not committed: conflicts to resolve, or
 *              a build or test to fix. `chisel reload` tests and commits it.
 *   skipped    merged with the user's tree unchanged, so it is not pending
 *
 * The running surface changes only through reload.c, after everything passed.
 * Everything here runs on the worker queue unless a comment says otherwise. */
#include "kernel.h"
#include <Block.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define STOCK "refs/heads/stock"
#define NAME "stock " CHISEL_VERSION

static const char how_to_finish[] =
    "The merge is in your files but not finished. The running surface has not changed.\n"
    "UPDATES.md says what each stock change is for and how to verify it. Next:\n"
    "  1. Edit the files: keep every customization of the user working, and make the new\n"
    "     stock features work alongside them. Leave no conflict markers.\n"
    "  2. make test\n"
    "  3. ./bin/chisel reload -m \"Update to " NAME "\"   (tests, swaps in, commits the merge)\n"
    "To go back to the state before the update: ./bin/chisel update --abort\n";

/* The first line git prints, malloc'd; NULL when git fails or prints nothing. */
static char *git_line(const char *const *args) {
    Buf out = {0};
    char *line = git(args, &out) == 0 && out.n && *out.p != '\n' ? strndup(out.p, strcspn(out.p, "\n")) : NULL;
    buf_free(&out);
    return line;
}
#define GIT_LINE(...) git_line((const char *const[]){__VA_ARGS__, NULL})

bool update_merging(void) {
    char *path = strf("%s/.git/MERGE_HEAD", K.home);
    bool yes = access(path, F_OK) == 0;
    free(path);
    return yes;
}

static bool pending(void) { return GIT(NULL, "merge-base", "--is-ancestor", STOCK, "HEAD") == 1; }

/* ---- at launch: keep `stock` equal to what the app ships -------------------- */

/* Files that are never the user's work. Not in .gitignore, which is theirs to
 * edit. chisel.h is generated: the kernel writes its own copy over it. */
static void ignore_ours(void) {
    char *dir = strf("%s/.git/info", K.home), *path = strf("%s/exclude", dir);
    Buf have = {0};
    mkdir(dir, 0755);
    read_file(path, &have);
    FILE *f = have.p && strstr(have.p, "\n/chisel.h\n/sessions/\n") ? NULL : fopen(path, "a");
    if (f) { fputs("\n/chisel.h\n/sessions/\n", f); fclose(f); }
    buf_free(&have);
    free(dir);
    free(path);
}

/* Store the app's stock files as a git tree, using a directory and an index of
 * its own. Returns the tree's id, malloc'd, or NULL. */
static char *stock_tree(void) {
    char *dir = strf("%s/build/stock", K.home), *index = strf("GIT_INDEX_FILE=%s/build/stock.index", K.home);
    char *git_dir = strf("--git-dir=%s/.git", K.home), *files = strf("--work-tree=%s", dir), *tree = NULL;
    const char *rm[] = {"/bin/rm", "-rf", dir, index + strlen("GIT_INDEX_FILE="), NULL};
    const char *add[] = {"/usr/bin/env", index, "/usr/bin/git", git_dir, files, "add", "-A", NULL};
    const char *write[] = {"/usr/bin/env", index, "/usr/bin/git", git_dir, "write-tree", NULL};
    Buf log = {0}, out = {0};
    run_program(rm, K.home, 30, &log);
    mkdir(dir, 0755);
    stock_files(dir);
    if (run_program(add, dir, 30, &log) == 0 && run_program(write, K.home, 30, &out) == 0)
        tree = strndup(out.p, strcspn(out.p, "\n"));
    else klog("cannot store the stock files: %s%s", log.p ? log.p : "", out.p ? out.p : "");
    run_program(rm, K.home, 30, &log);
    buf_free(&log);
    buf_free(&out);
    free(dir); free(index); free(git_dir); free(files);
    return tree;
}

void update_sync(void) {
    ignore_ours();
    char *tree = stock_tree(), *head = GIT_LINE("rev-parse", "-q", "--verify", "HEAD");
    char *branch = GIT_LINE("symbolic-ref", "-q", "HEAD"), *commit = NULL;
    if (tree && !head) {
        /* A new repository: the stock files first, then what is really there (the
         * same, unless the user's .git was lost). */
        commit = GIT_LINE("commit-tree", tree, "-m", "Stock " CHISEL_VERSION);
        if (commit && GIT(NULL, "update-ref", STOCK, commit) == 0 && GIT(NULL, "update-ref", "HEAD", commit) == 0 &&
            GIT(NULL, "add", "-A") == 0) GIT(NULL, "commit", "-q", "-m", "Your files");
        else klog("git setup failed");
    } else if (tree && !(branch && !strcmp(branch, STOCK))) { /* never move the branch the user is on */
        if (GIT(NULL, "rev-parse", "-q", "--verify", STOCK)) { /* from before 0.2: the first commit is stock */
            char *root = GIT_LINE("rev-list", "--max-parents=0", "--first-parent", "HEAD");
            if (root) GIT(NULL, "update-ref", STOCK, root);
            free(root);
        }
        char *tip = GIT_LINE("log", "-1", "--format=%T Stock 0.0 %s", STOCK); /* "<tree> Stock 0.0 Stock 0.2" */
        int major = 0, minor = 0, my_major, my_minor;
        sscanf(CHISEL_VERSION, "%d.%d", &my_major, &my_minor);
        if (tip) sscanf(strrchr(tip, 'S'), "Stock %d.%d", &major, &minor);
        bool newer = major > my_major || (major == my_major && minor > my_minor); /* this app is an old one */
        if (tip && !newer && strncmp(tip, tree, strlen(tree))) {
            commit = GIT_LINE("commit-tree", tree, "-p", STOCK, "-m", "Stock " CHISEL_VERSION);
            if (commit) GIT(NULL, "update-ref", STOCK, commit);
            klog("new stock surface: %s", commit ? commit : "cannot commit it");
        }
        free(tip);
    }
    free(tree); free(head); free(branch); free(commit);
}

/* ---- what to tell ------------------------------------------------------------ */

/* What the lines of UPDATES.md that are new to the user say after `start`, up to
 * one of `end`, as "One, Two". The user may be several versions behind: then this
 * covers all of them, the newest first. At most `most`. malloc'd, or NULL. */
static char *news(const char *start, const char *end, int most) {
    Buf diff = {0}, out = {0};
    int count = 0;
    char *mark = strf("\n+%s", start);
    GIT(&diff, "diff", "--no-color", "--no-ext-diff", "HEAD..." STOCK, "--", "UPDATES.md");
    for (char *at = diff.p; at && (at = strstr(at, mark)); count++) {
        at += strlen(mark);
        if (count < most) buf_printf(&out, "%s%.*s", count ? ", " : "", (int)strcspn(at, end), at);
    }
    if (count > most) buf_printf(&out, " and %d more", count - most);
    buf_free(&diff);
    free(mark);
    return out.p;
}

static char *titles(void) {
    char *s = news("### ", "\n", 4);
    return s ? s : strdup("fixes");
}

/* A stock change can need work that git cannot see, such as a list of what the
 * user has added. Its entry in UPDATES.md then has a line "By hand: ...", and it
 * counts for users who changed the surface. malloc'd, or NULL. */
static char *by_hand(void) {
    return GIT(NULL, "diff", "--quiet", STOCK "...HEAD", "--", "surface") == 1 ? news("By hand: ", "\n", 99) : NULL;
}

static void describe(Buf *out) {
    char *what = titles(), *hand = by_hand(), *versions = news("## ", " \n", 99);
    if (update_merging()) {
        buf_printf(out, "The update to " NAME " (%s) is in progress.\nVersions new to this copy: %s\nConflicted files:\n",
                   what, versions ? versions : CHISEL_VERSION);
        size_t before = out->n;
        GIT(out, "diff", "--name-only", "--diff-filter=U");
        if (out->n == before) buf_printf(out, "(none)\n");
        if (hand) buf_printf(out, "To do by hand, also in files without conflicts: %s\n", hand);
        buf_printf(out, "%s", how_to_finish);
    } else if (pending())
        buf_printf(out, "Pending: " NAME ": %s\nTake it with `chisel update`, or leave it with `chisel update --skip`.\n", what);
    else buf_printf(out, "Nothing to update. The app's stock surface is " CHISEL_VERSION ".\n");
    free(what);
    free(hand);
    free(versions);
}

static bool available; /* main thread; for the menu */
bool update_available(void) { return available; }

void update_refresh(bool notify) { /* any thread */
    dispatch_async(worker, ^{
        bool merging = update_merging(), yes = merging || pending();
        char *what = titles();
        dispatch_async(dispatch_get_main_queue(), ^{
            available = yes;
            if (notify && merging) surface_notice(CHISEL_NOTICE_INFO, "The update to Chisel " CHISEL_VERSION " is not finished. Chisel menu > Update Surface.");
            else if (notify && yes) surface_notice(CHISEL_NOTICE_INFO, "New in Chisel " CHISEL_VERSION ": %s. To get it: Chisel menu > Update Surface.", what);
            free(what);
        });
    });
}

/* ---- chisel update ------------------------------------------------------------- */

static int start_merge(Buf *out, char **message) {
    if (update_merging() || !pending()) { describe(out); return update_merging() ? STEP_FAILED : STEP_DONE; }
    char *unmerged = GIT_LINE("ls-files", "-u"), *what = NULL, *hand = by_hand();
    int step = STEP_FAILED;
    if (unmerged) buf_printf(out, "git has unmerged files here. Finish or undo that first (git status).\n");
    /* A clean tree, so --abort can restore all of it. chisel.h was tracked before 0.2. */
    else if (GIT(out, "rm", "-q", "--cached", "--ignore-unmatch", "chisel.h") || GIT(out, "add", "-A") ||
             (GIT(NULL, "diff", "--cached", "--quiet") && GIT(out, "commit", "-q", "-m", "Before update")))
        buf_printf(out, "Cannot commit your latest edits, so nothing was merged.\n");
    /* diff3: markers also show the old stock text, so it is clear what each side changed. */
    else if (GIT(out, "-c", "merge.conflictStyle=diff3", "merge", "--no-commit", "--no-ff", STOCK) == 0 && !hand) {
        what = titles();
        free(*message);
        *message = strf("Update to " NAME ": %s", what);
        step = STEP_BUILD;
    } else if (update_merging()) { buf_printf(out, "\n"); describe(out); }
    else buf_printf(out, "git could not start the merge. Nothing changed.\n");
    free(unmerged);
    free(hand);
    free(what);
    return step;
}

static int abort_merge(Buf *out) {
    if (!update_merging()) { buf_printf(out, "No update is in progress.\n"); return STEP_FAILED; }
    /* Keep the half-done work reachable, and staged, so git takes all of it out. */
    GIT(NULL, "add", "-A");
    char *tree = GIT_LINE("write-tree");
    char *saved = tree ? GIT_LINE("commit-tree", tree, "-p", "HEAD", "-m", "Aborted update to " NAME) : NULL;
    bool ok = saved && GIT(out, "update-ref", "refs/chisel/aborted", saved) == 0 && GIT(out, "merge", "--abort") == 0;
    buf_printf(out, ok ? "Back to the state before the update. What was merged so far is in refs/chisel/aborted.\n"
                       : "Cannot abort the update; nothing was removed.\n");
    free(tree);
    free(saved);
    return ok ? STEP_DONE : STEP_FAILED;
}

static int skip(Buf *out) {
    if (update_merging()) { buf_printf(out, "The update is in progress. Run `chisel update --abort` first.\n"); return STEP_FAILED; }
    if (!pending()) { describe(out); return STEP_DONE; }
    if (GIT(out, "merge", "-q", "-s", "ours", "-m", "Skip " NAME, STOCK)) return STEP_FAILED;
    buf_printf(out, "Skipped " NAME ". Your files are unchanged.\n");
    return STEP_DONE;
}

void update(const char *option, Reply reply) { /* main thread */
    bool take = !*option, status = !strcmp(option, "--status");
    bool give_up = !strcmp(option, "--abort"), leave = !strcmp(option, "--skip");
    if (!take && !status && !give_up && !leave) {
        reply(2, "usage: chisel update [--status | --abort | --skip | --claude]\n");
        return;
    }
    reload_after(^int(Buf *out, char **message) {
        if (take) return start_merge(out, message);
        if (give_up) return abort_merge(out);
        if (leave) return skip(out);
        describe(out);
        return STEP_DONE;
    }, ^(bool ok, const char *text) {
        bool unfinished = take && !ok && update_merging() && !strstr(text, how_to_finish);
        char *all = strf("%s%s%s", text, unfinished ? "\n" : "", unfinished ? how_to_finish : "");
        reply(ok ? 0 : 1, all);
        free(all);
    });
}

/* What Claude gets when a merge needs work. The user's AGENTS.md may be from
 * before updates existed, so this says all that matters. */
static const char prompt[] =
    "Finish the update to Chisel " CHISEL_VERSION ".\n\n"
    "The app has a newer stock surface, and `chisel update` has started to merge it (git branch `stock`) into this "
    "customized one. It stopped: %s\n\n"
    "- Run `./bin/chisel update --status`: it shows the state and the stock versions that are new to this copy, maybe several. "
    "UPDATES.md has a section for each: what a change is for, how it works, how to verify it. Read all of those, oldest "
    "first, and do what they ask for.\n"
    "- If `git log` has a \"Skip stock\" commit, the user did not want that version: do not bring its features back.\n"
    "- `git diff stock...HEAD` shows what the user changed, `git diff HEAD...stock` what is new in stock.\n"
    "- For this task you may edit every file git tracks, AGENTS.md and tests too. chisel.h is generated: leave it.\n"
    "- Keep every customization the user made, and make the new stock features work alongside them. Where both sides "
    "changed the same thing, combine them; never settle a conflict by taking one side whole. Files that merged "
    "without a conflict can still be wrong together: check those too. Keep the tests of both sides.\n"
    "- Run `make test`, then `./bin/chisel reload -m \"Update to " NAME "\"`. It tests again, swaps the surface in and commits the merge.\n"
    "- Run plain commands, one per call: scripts and writing outside this directory are refused.\n"
    "- Do not commit yourself, and do not use git reset, checkout, restore, stash or clean.\n"
    "- Look at the result: `./bin/chisel screenshot build/update.png`.\n"
    "- If it cannot be done safely, run `./bin/chisel update --abort` and say why.\n"
    "End with one or two plain sentences: what is new and how to use it, and anything that now works differently.";

void update_with_claude(Reply reply) { /* main thread */
    if (agent_running()) {
        surface_notice(CHISEL_NOTICE_ERROR, "Claude is working on a change. Update when it is done.");
        if (reply) reply(1, "Claude is working on a change. Update when it is done.\n");
        return;
    }
    surface_notice(CHISEL_NOTICE_INFO, "Updating to Chisel " CHISEL_VERSION);
    Reply then = reply ? Block_copy(reply) : NULL;
    update("", ^(int code, const char *text) {
        if (code && update_merging()) {
            char *list = strstr(text, "Conflicted files:"), *end = list ? strstr(list, how_to_finish) : NULL;
            char *why = end ? strndup(list, (size_t)(end - list)) : strdup("the merged files have no conflicts, but do not build or pass the tests.");
            char *ask = strf(prompt, why);
            code = agent_start_in(ask, NULL) ? 1 : 0;
            if (!code) surface_restart(); /* it asks agent_running() in init, and then shows the progress */
            if (!code) surface_notice(CHISEL_NOTICE_INFO, "Claude is fitting Chisel " CHISEL_VERSION " to your changes.");
            free(ask);
            free(why);
        } else if (code) surface_notice(CHISEL_NOTICE_ERROR, "Update failed: %.200s", text);
        if (then) { then(code, text); Block_release(then); }
    });
}
