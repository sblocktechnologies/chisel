/* history.h: past conversations with Claude, read from the logs the kernel
 * keeps in sessions/ (their format: "Agent sessions" in chisel.h). */
#ifndef HISTORY_H
#define HISTORY_H

#include "base.h"
#include <time.h>

/* One request and its answer: NULL while Claude works, or if the app quit then. */
typedef struct Turn { char *prompt, *answer; int failed; } Turn;

typedef struct Session {
    char name[64];
    time_t used;  /* last written to */
    char *first;  /* the first request; NULL until history_session reads the log */
    int turns;
} Session;

/* The session the kernel calls current: its name, or "". Returns 1 when it was
 * used lately, so that agent_start would continue it. */
int history_current(char *name, size_t cap);

/* The conversation on show. history_open reads it from the log ("": an empty
 * one); after that, tell it what happens and it stays up to date. */
void history_open(const char *name);
void history_ask(const char *prompt);
void history_feed(const char *line, size_t n); /* a line of the log, or from the agent */
void history_end(int exit_code);
const Turn *history_turns(int *count);         /* oldest first */

/* All sessions, last used first. history_sessions looks at the disk again and
 * returns how many there are; history_session reads a log when first asked. */
int history_sessions(void);
const Session *history_session(int i);
/* The i-th latest request of all sessions, or NULL. Call history_sessions first. */
const char *history_prompt(int i);
#endif
