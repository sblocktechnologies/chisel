/* stream.h: what one line of Claude Code's stream-json output, or of a session
 * log, says in words. Only the few fields the bar shows; not a JSON parser. */
#ifndef STREAM_H
#define STREAM_H

#include <stddef.h>

enum {
    STREAM_OTHER,  /* nothing to show */
    STREAM_TEXT,   /* Claude says something */
    STREAM_TOOL,   /* Claude does something: "Edit surface/term.c", "Bash make" */
    STREAM_RESULT, /* the final answer */
    STREAM_FAILED, /* the final answer of a run that went wrong */
    STREAM_PROMPT, /* session logs only: the user's request */
    STREAM_EXIT,   /* session logs only: the end of a run; out is the exit code */
};

/* Returns STREAM_*, with the words in out (always NUL-terminated). */
int stream_read(const char *line, size_t n, char *out, size_t cap);
#endif
