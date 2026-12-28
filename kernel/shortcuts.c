/* shortcuts.c: reads ~/.chisel/shortcuts, the list of what keys and mouse do.
 * The file's own header explains the format. menu.m makes the menus and the
 * cheat sheet from it, `chisel shortcuts` prints it. A line that cannot be read
 * is skipped and named in `problems`; it never stops the rest. */
#include "kernel.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SHORTCUTS 300

/* Without a usable file: what every surface has. */
static const char builtin[] = "# Claude\ncmd-k Ask Claude…\n# Edit\ncmd-c Copy\ncmd-v Paste\n";

/* One entry, "cmd-k  Label  (note)" or "- Gesture  Label  (note)". Returns what
 * is wrong with it, or NULL. */
static const char *read_entry(char *line, Shortcut *s) {
    bool info = line[0] == '-' && (line[1] == ' ' || line[1] == '\t');
    if (info) line += 1 + strspn(line + 1, " \t");
    char *gap = info ? strstr(line, "  ") : strpbrk(line, " \t"), *tab = strchr(line, '\t');
    if (tab && (!gap || tab < gap)) gap = tab;
    if (!gap) return info ? "needs two spaces before the label" : "has no label";
    if (gap - line >= (long)sizeof s->keys) return "is too long";
    snprintf(s->keys, sizeof s->keys, "%.*s", (int)(gap - line), line);
    if (!info) {
        char spec[sizeof s->keys];
        for (size_t i = 0; i < sizeof spec; i++) spec[i] = (char)tolower((unsigned char)s->keys[i]);
        if (!parse_key(spec, &s->key, &s->mods)) return "has an unknown key";
        key_symbols(s->key, s->mods, s->keys);
    }
    char *label = gap + strspn(gap, " \t"), *note = strrchr(label, '(');
    size_t n = strlen(label);
    if (note && note > label && note[-1] == ' ' && label[n - 1] == ')') {
        snprintf(s->note, sizeof s->note, "%.*s", (int)(label + n - 1 - note - 1), note + 1);
        for (n = (size_t)(note - label); n && isspace((unsigned char)label[n - 1]); n--) {}
    }
    snprintf(s->label, sizeof s->label, "%.*s", (int)n, label);
    return NULL;
}

static int parse(char *text, Shortcut *list, Buf *problems) {
    char menu[sizeof list->menu] = "", *line;
    bool gap = false;
    int count = 0;
    for (int number = 1; (line = strsep(&text, "\n")); number++) {
        line += strspn(line, " \t\r");
        size_t n = strlen(line);
        while (n && isspace((unsigned char)line[n - 1])) line[--n] = 0;
        if (!n) gap = true;
        if (!n || !strncmp(line, "//", 2)) continue;
        const char *wrong = NULL;
        Shortcut s = {0};
        if (*line == '#') {
            line += strspn(line, "# \t");
            if (!*line || strlen(line) >= sizeof menu) wrong = "needs a short menu title";
            strlcpy(menu, wrong ? "" : line, sizeof menu);
            gap = false;
        } else if (n >= sizeof s.label) wrong = "is too long";
        else if (!*menu) wrong = "has no menu (\"# Title\") above it";
        else if (count == MAX_SHORTCUTS) wrong = "is one too many";
        else if (!(wrong = read_entry(line, &s))) {
            strlcpy(s.menu, menu, sizeof s.menu);
            s.gap = gap && count && !strcmp(list[count - 1].menu, menu);
            gap = false;
            list[count++] = s;
        }
        if (wrong && problems) buf_printf(problems, "shortcuts:%d: this line %s: %.60s\n", number, wrong, line);
    }
    return count;
}

/* The stock surface (--safe, or the last resort) has the stock shortcuts. */
char *shortcuts_path(void) {
    return K.surface && !K.surface_version ? strf("%s/userdir/shortcuts", K.resources) : strf("%s/shortcuts", K.home);
}

int shortcuts_read(Shortcut **out, Buf *problems) {
    char *path = shortcuts_path();
    Buf file = {0};
    Shortcut *list = calloc(MAX_SHORTCUTS, sizeof *list);
    int n = 0;
    if (read_file(path, &file) && file.p) n = parse(file.p, list, problems);
    else if (problems) buf_printf(problems, "shortcuts: there is no such file in %s\n", K.home);
    if (!n) {
        char *text = strdup(builtin);
        n = parse(text, list, NULL);
        free(text);
    }
    buf_free(&file);
    free(path);
    *out = list;
    return n;
}

void key_symbols(uint32_t key, uint32_t mods, char out[64]) {
    static const char *const names[] = {"↩", "⇥", "⌫", "Esc", "⌦", "Insert", "↑", "↓", "←", "→",
        "Home", "End", "Page Up", "Page Down"}; /* same order as CHISEL_KEY_ENTER.. */
    char name[16] = {(char)toupper((int)(key & 127)), 0};
    if (key >= CHISEL_KEY_F1) snprintf(name, sizeof name, "F%u", key - CHISEL_KEY_F1 + 1);
    else if (key >= CHISEL_KEY_ENTER) strlcpy(name, names[key - CHISEL_KEY_ENTER], sizeof name);
    else if (key == ' ') strlcpy(name, "Space", sizeof name);
    snprintf(out, 64, "%s%s%s%s%s", mods & CHISEL_MOD_CTRL ? "⌃" : "", mods & CHISEL_MOD_ALT ? "⌥" : "",
             mods & CHISEL_MOD_SHIFT ? "⇧" : "", mods & CHISEL_MOD_CMD ? "⌘" : "", name);
}

static int characters(const char *utf8) {
    int n = 0;
    for (; *utf8; utf8++) n += (*utf8 & 0xC0) != 0x80;
    return n;
}

int cmd_shortcuts(void) {
    Buf problems = {0};
    Shortcut *list;
    int n = shortcuts_read(&list, &problems);
    for (int i = 0; i < n; i++) {
        const Shortcut *s = &list[i];
        if (!i || strcmp(s->menu, s[-1].menu)) printf("%s%s\n", i ? "\n" : "", s->menu);
        printf("  %s%*s  %s%s%s%s\n", s->keys, 20 - characters(s->keys), "", s->label,
               *s->note ? " (" : "", s->note, *s->note ? ")" : "");
    }
    fflush(stdout);
    if (problems.n) fprintf(stderr, "\n%s", problems.p);
    int code = problems.n ? 1 : 0;
    buf_free(&problems);
    free(list);
    return code;
}
