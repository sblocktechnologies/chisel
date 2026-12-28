/* common.h: helpers shared by vtdump, the unit tests and the fuzzer. */
#ifndef TOOLS_COMMON_H
#define TOOLS_COMMON_H

#include <stdio.h>

#include "vt.h"

/* Everything read from f. Caller frees. */
uint8_t *read_all(FILE *f, size_t *n);

/* Visible screen as text, one line per row, trailing blanks trimmed. */
void print_screen(const VT *vt, FILE *out);
/* One line per run of equal attributes: "row col-col fg=.. bg=.. bold ...". */
void print_attrs(const VT *vt, FILE *out);
/* "cursor row col [pending] [hidden] shape". */
void print_cursor(const VT *vt, FILE *out);
/* Complete state (history, cells, marks, cursor, modes, titles) for equality
 * checks. Caller frees. */
char *full_state(const VT *vt);

/* Length of the first token in p[0..n): one escape sequence, control byte or
 * UTF-8 character. */
size_t next_token(const uint8_t *p, size_t n);

/* NULL, or why tmux legitimately renders this token differently in the current
 * state. This is the explicit exclusion list of the differential fuzzer. */
const char *tmux_differs(const VT *vt, const uint8_t *token, size_t n);

/* Walks the grid and aborts if an invariant is broken. */
void check_invariants(const VT *vt);

#endif
