/* bar.h: the Cmd-K bar, where the user asks Claude for changes, reads the
 * conversation so far and picks an earlier one (history.h), and toasts, the short
 * messages in the top right corner. */
#ifndef BAR_H
#define BAR_H

#include "draw.h"

void bar_init(int reloaded);  /* picks up where the previous surface was */
void bar_save(void);

int  bar_is_open(void);       /* open: it gets the keyboard */
void bar_toggle(void);        /* closing does not stop a running agent */
void bar_close(void);
void bar_key(const ChiselKey *key);
int  bar_mouse(const ChiselMouse *m); /* 1: it was over the bar, which took it */
void bar_paste(const char *utf8);

void bar_agent(int kind, const char *data, size_t n); /* from the kernel, CHISEL_AGENT_* */
void bar_toast(int level, const char *utf8);          /* CHISEL_NOTICE_* */

void bar_draw(Area window, double now); /* over everything else */
#endif
