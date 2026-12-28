/* input.h: what to send to the PTY for keys, pastes, mouse and focus.
 *
 * Matches xterm's defaults. `modes` is vt_modes(vt). Functions that take a
 * buffer return the number of bytes to send; 0 means send nothing. Output is
 * bytes, not a C string (Ctrl-Space sends a NUL).
 */
#ifndef INPUT_H
#define INPUT_H

#include "chisel.h"

#define INPUT_MAX 64 /* enough for everything except long key->text */

typedef struct InputOptions {
    int alt_types_text;      /* 1: Option types the macOS character (key->text).
                              * 0: Option is Meta and sends ESC before the key. */
    int shift_enter_newline; /* 1: Shift-Enter sends ESC CR, a newline in Claude Code.
                              * 0: the same CR as Enter. */
} InputOptions;

/* Cmd combinations return 0: they belong to the UI. When the result would not
 * fit in cap (long IME text) it also returns 0; strlen(key->text) + INPUT_MAX
 * is always enough. */
size_t input_key(const ChiselKey *key, unsigned modes, const InputOptions *options,
                 char *buf, size_t cap);

/* Clipboard text ready to send: newlines become CR, and with bracketed paste
 * on, it is wrapped and any end bracket inside is removed. Caller frees. */
char *input_paste(const char *text, size_t n, unsigned modes, size_t *out_n);

/* Wheel "buttons" for CHISEL_MOUSE_SCROLL. Send one event per line scrolled. */
enum { INPUT_WHEEL_UP = 64, INPUT_WHEEL_DOWN, INPUT_WHEEL_LEFT, INPUT_WHEEL_RIGHT };

/* type is CHISEL_MOUSE_*; button is ChiselMouse.button or INPUT_WHEEL_*; col and
 * row are 0-based screen cells. Returns 0 when the program did not ask for this
 * event. For MOVE and DRAG, call only when the cell changed. */
size_t input_mouse(int type, int button, uint32_t mods, int col, int row,
                   unsigned modes, char buf[INPUT_MAX]);

/* Window focus gained or lost. 0 unless the program asked for focus events. */
size_t input_focus(int focused, unsigned modes, char buf[INPUT_MAX]);

#endif
