/* stream.c: see stream.h. The lines look like this:
 *   {"type":"assistant","message":{"content":[{"type":"text","text":"Hi"}]}}
 *   {"type":"assistant","message":{"content":[{"type":"tool_use","name":"Edit","input":{"file_path":"/x"}}]}}
 *   {"type":"result","subtype":"success","is_error":false,"result":"Done."}
 * and the kernel's own lines in a session log like this:
 *   {"type":"chisel","event":"prompt","time":1798477607,"prompt":"Make it blue"}
 *   {"type":"chisel","event":"exit","time":1798477612,"code":0} */
#include "stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The end of the string that starts at the quote p: just past its last quote. */
static const char *skip_string(const char *p, const char *end) {
    for (p++; p < end && *p != '"'; p++)
        if (*p == '\\') p++;
    return p < end ? p + 1 : end;
}

/* The value of the first "key": in the text, or NULL. top: only a key of the
 * outermost object. */
static const char *find(const char *p, const char *end, const char *key, int top) {
    size_t n = strlen(key);
    for (int depth = 0; p < end;) {
        if (*p == '"') {
            const char *s = p + 1, *after = skip_string(p, end);
            p = after;
            while (after < end && *after == ' ') after++;
            if (after >= end || *after != ':') continue; /* a value, not a key */
            for (after++; after < end && *after == ' ';) after++;
            if ((!top || depth == 1) && (size_t)(p - 1 - s) == n && !memcmp(s, key, n)) return after < end ? after : NULL;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        if (*p == '}' || *p == ']') depth--;
        p++;
    }
    return NULL;
}

/* The four hex digits at p, or -1. */
static int hex4(const char *p, const char *end) {
    char digits[5] = "";
    if (end - p >= 4) memcpy(digits, p, 4);
    return strspn(digits, "0123456789abcdefABCDEF") == 4 ? (int)strtol(digits, NULL, 16) : -1;
}

/* Decode the "uXXXX" at *p, or a surrogate pair of them, to UTF-8. Leaves *p on
 * its last character. Returns the number of bytes. */
static size_t copy_unicode(const char **p, const char *end, char *out) {
    int cp = hex4(*p + 1, end), low = -1;
    if (cp < 0) { *out = '?'; return 1; }
    *p += 4;
    if (cp >= 0xD800 && cp < 0xDC00 && end - *p > 6 && (*p)[1] == '\\' && (*p)[2] == 'u') low = hex4(*p + 3, end);
    if (low >= 0xDC00 && low < 0xE000) {
        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
        *p += 6;
    } else if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD; /* half a pair */
    if (cp < 0x80) { *out = cp >= ' ' || cp == '\n' ? (char)cp : ' '; return 1; }
    size_t n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (size_t i = n - 1; i > 0; i--, cp >>= 6) out[i] = (char)(0x80 | (cp & 0x3F));
    out[0] = (char)((n == 2 ? 0xC0 : n == 3 ? 0xE0 : 0xF0) | cp);
    return n;
}

/* Copy a string value, with escapes decoded. 0 when v is not a string. */
static int copy_string(const char *v, const char *end, char *out, size_t cap) {
    if (!v || *v != '"') return 0;
    size_t n = 0;
    const char *p = v + 1;
    for (; p < end && *p != '"' && n + 4 < cap; p++) {
        char c = *p;
        if (c == '\\' && ++p < end) {
            c = *p;
            if (c == 'u') { n += copy_unicode(&p, end, out + n); continue; }
            if (c == 'n') c = '\n';
            else if (c == 'r' || c == 't' || c == 'b' || c == 'f') c = ' ';
        }
        out[n++] = c;
    }
    if (p < end && ((unsigned char)*p & 0xC0) == 0x80 && n) /* no room for all of a character: drop it */
        while (((unsigned char)out[--n] & 0xC0) == 0x80 && n) {}
    out[n] = 0;
    return n > 0;
}

/* "Edit surface/term.c": the tool and the one argument that tells the most. */
static void describe_tool(const char *name, const char *end, char *out, size_t cap) {
    static const char *const ARGUMENTS[] = {"file_path", "command", "pattern", "path", "description", "query"};
    char tool[64] = "", value[512] = "";
    copy_string(name, end, tool, sizeof tool);
    const char *input = find(name, end, "input", 0);
    for (size_t i = 0; input && !*value && i < sizeof ARGUMENTS / sizeof *ARGUMENTS; i++) {
        const char *v = find(input, end, ARGUMENTS[i], 0);
        if (!copy_string(v, end, value, sizeof value)) continue;
        char *surface = strstr(value, "/surface/"), *slash = strrchr(value, '/');
        if (i == 0 && slash) memmove(value, surface ? surface + 1 : slash + 1, strlen(surface ? surface + 1 : slash + 1) + 1);
        value[strcspn(value, "\n")] = 0;
    }
    snprintf(out, cap, "%s %s", tool, value);
}

/* A line the kernel wrote. */
static int read_chisel(const char *line, const char *end, char *out, size_t cap) {
    char event[16] = "";
    copy_string(find(line, end, "event", 1), end, event, sizeof event);
    if (!strcmp(event, "prompt") && copy_string(find(line, end, "prompt", 1), end, out, cap)) return STREAM_PROMPT;
    const char *code = strcmp(event, "exit") ? NULL : find(line, end, "code", 1);
    if (!code) return STREAM_OTHER;
    for (; code < end && *code >= '0' && *code <= '9' && cap > 1; cap--) *out++ = *code++;
    *out = 0;
    return STREAM_EXIT;
}

int stream_read(const char *line, size_t n, char *out, size_t cap) {
    const char *end = line + n, *name;
    char type[32] = "", block[32] = "";
    *out = 0;
    copy_string(find(line, end, "type", 1), end, type, sizeof type);
    if (!strcmp(type, "result")) {
        const char *error = find(line, end, "is_error", 1);
        copy_string(find(line, end, "result", 1), end, out, cap);
        return error && *error == 't' ? STREAM_FAILED : STREAM_RESULT;
    }
    if (!strcmp(type, "chisel")) return read_chisel(line, end, out, cap);
    if (strcmp(type, "assistant")) return STREAM_OTHER;
    const char *content = find(line, end, "content", 0);
    if (!content) return STREAM_OTHER;
    copy_string(find(content, end, "type", 0), end, block, sizeof block);
    if (!strcmp(block, "tool_use") && (name = find(content, end, "name", 0))) {
        describe_tool(name, end, out, cap);
        return STREAM_TOOL;
    }
    if (!strcmp(block, "text") && copy_string(find(content, end, "text", 0), end, out, cap)) return STREAM_TEXT;
    return STREAM_OTHER;
}
