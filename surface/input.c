/* input.c: keys, pastes, mouse and focus as bytes for the PTY. See input.h. */
#include "input.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vt.h"

/* ---- keys ------------------------------------------------------------- */

/* xterm's modifier number: 1 + shift + 2*alt + 4*ctrl. 1 means none. */
static int modifier_number(uint32_t mods)
{
    return 1 + (mods & CHISEL_MOD_SHIFT ? 1 : 0) + (mods & CHISEL_MOD_ALT ? 2 : 0) +
           (mods & CHISEL_MOD_CTRL ? 4 : 0);
}

/* Arrows, Home, End, F1..F4: CSI letter, SS3 letter, or CSI 1;mod letter. */
static size_t letter_key(char *out, char letter, int ss3, int mod)
{
    if (mod > 1) return (size_t)snprintf(out, INPUT_MAX, "\033[1;%d%c", mod, letter);
    return (size_t)snprintf(out, INPUT_MAX, "\033%c%c", ss3 ? 'O' : '[', letter);
}

/* Insert, Delete, PageUp, PageDown, F5..F12: CSI number ~ or CSI number;mod ~. */
static size_t tilde_key(char *out, int number, int mod)
{
    if (mod > 1) return (size_t)snprintf(out, INPUT_MAX, "\033[%d;%d~", number, mod);
    return (size_t)snprintf(out, INPUT_MAX, "\033[%d~", number);
}

/* One byte, with ESC in front when Alt is down. */
static size_t meta_byte(char *out, char byte, uint32_t mods)
{
    size_t n = 0;
    if (mods & CHISEL_MOD_ALT) out[n++] = '\033';
    out[n++] = byte;
    return n;
}

static size_t enter_key(char *out, uint32_t mods, unsigned modes, const InputOptions *options)
{
    if ((mods & CHISEL_MOD_SHIFT) && options->shift_enter_newline) mods |= CHISEL_MOD_ALT;
    size_t n = meta_byte(out, '\r', mods);
    if (modes & VT_MODE_NEWLINE) out[n++] = '\n';
    return n;
}

static size_t special_key(char *out, uint32_t key, uint32_t mods, unsigned modes,
                          const InputOptions *options)
{
    static const int F5_TO_F12[] = {15, 17, 18, 19, 20, 21, 23, 24};
    int mod = modifier_number(mods);
    int app = (modes & VT_MODE_APP_CURSOR) != 0;

    switch (key) {
    case CHISEL_KEY_ENTER:     return enter_key(out, mods, modes, options);
    case CHISEL_KEY_ESCAPE:    return meta_byte(out, '\033', mods);
    case CHISEL_KEY_BACKSPACE: return meta_byte(out, mods & CHISEL_MOD_CTRL ? '\b' : 0x7F, mods);
    case CHISEL_KEY_TAB:
        if (mods & CHISEL_MOD_SHIFT) return (size_t)snprintf(out, INPUT_MAX, "\033[Z");
        return meta_byte(out, '\t', mods);
    case CHISEL_KEY_UP:        return letter_key(out, 'A', app, mod);
    case CHISEL_KEY_DOWN:      return letter_key(out, 'B', app, mod);
    case CHISEL_KEY_RIGHT:     return letter_key(out, 'C', app, mod);
    case CHISEL_KEY_LEFT:      return letter_key(out, 'D', app, mod);
    case CHISEL_KEY_HOME:      return letter_key(out, 'H', app, mod);
    case CHISEL_KEY_END:       return letter_key(out, 'F', app, mod);
    case CHISEL_KEY_INSERT:    return tilde_key(out, 2, mod);
    case CHISEL_KEY_DELETE:    return tilde_key(out, 3, mod);
    case CHISEL_KEY_PAGEUP:    return tilde_key(out, 5, mod);
    case CHISEL_KEY_PAGEDOWN:  return tilde_key(out, 6, mod);
    }
    if (key >= CHISEL_KEY_F1 && key <= CHISEL_KEY_F4)
        return letter_key(out, (char)('P' + (key - CHISEL_KEY_F1)), 1, mod);
    if (key >= CHISEL_KEY_F5 && key <= CHISEL_KEY_F12)
        return tilde_key(out, F5_TO_F12[key - CHISEL_KEY_F5], mod);
    return 0;
}

/* The character Shift gives on a US keyboard. ChiselKey.key is unshifted, and
 * with Ctrl or Option down key->text no longer shows the shifted character. */
static char us_shift(char c)
{
    static const char PLAIN[] = "`1234567890-=[]\\;',./";
    static const char SHIFTED[] = "~!@#$%^&*()_+{}|:\"<>?";
    if (c >= 'a' && c <= 'z') return (char)(c - 32);
    const char *at = c ? strchr(PLAIN, c) : NULL;
    return at ? SHIFTED[at - PLAIN] : c;
}

/* The control character for Ctrl plus c, or -1 when there is none. */
static int control_code(char c)
{
    if (c >= 'a' && c <= 'z') return c - 'a' + 1;
    if (c >= '@' && c <= '_') return c - '@'; /* @ A..Z [ \ ] ^ _ */
    switch (c) {
    case ' ': case '2': case '`': return 0x00;
    case '3': return 0x1B;
    case '4': return 0x1C;
    case '5': return 0x1D;
    case '6': case '~': return 0x1E;
    case '7': case '/': return 0x1F;
    case '8': case '?': return 0x7F;
    }
    return -1;
}

size_t input_key(const ChiselKey *key, unsigned modes, const InputOptions *options,
                 char *buf, size_t cap)
{
    char out[INPUT_MAX];
    size_t n = 0;
    uint32_t mods = key->mods;
    if (mods & CHISEL_MOD_CMD) return 0;

    if (key->key >= CHISEL_KEY_ENTER) {
        n = special_key(out, key->key, mods, modes, options);
    } else {
        int ascii = key->key >= 0x20 && key->key < 0x7F;
        int meta = (mods & CHISEL_MOD_ALT) && !options->alt_types_text;
        if (ascii && ((mods & CHISEL_MOD_CTRL) || meta)) {
            char c = mods & CHISEL_MOD_SHIFT ? us_shift((char)key->key) : (char)key->key;
            int code = mods & CHISEL_MOD_CTRL ? control_code(c) : -1;
            n = meta_byte(out, code >= 0 ? (char)code : c, meta ? mods : 0);
        }
    }
    if (n > 0) {
        if (n > cap) return 0;
        memcpy(buf, out, n);
        return n;
    }
    if (key->key >= CHISEL_KEY_ENTER || !key->text) return 0;
    n = strlen(key->text);
    if (n > cap) return 0;
    memcpy(buf, key->text, n);
    return n;
}

/* ---- paste ------------------------------------------------------------ */

char *input_paste(const char *text, size_t n, unsigned modes, size_t *out_n)
{
    static const char START[] = "\033[200~", END[] = "\033[201~";
    const size_t mark = sizeof END - 1;
    int bracketed = (modes & VT_MODE_BRACKETED_PASTE) != 0;
    char *out = malloc(n + 2 * mark + 1);
    if (!out) abort();
    size_t len = 0;

    if (bracketed) {
        memcpy(out, START, mark);
        len = mark;
    }
    size_t body = len;
    for (size_t i = 0; i < n; i++) {
        if (text[i] == '\n' && i > 0 && text[i - 1] == '\r') continue; /* CRLF is one newline */
        out[len++] = text[i] == '\n' ? '\r' : text[i];
        /* Checking the output also catches an end bracket that appears only
         * once an inner one has been removed. */
        if (bracketed && len - body >= mark && memcmp(out + len - mark, END, mark) == 0) len -= mark;
    }
    if (bracketed) {
        memcpy(out + len, END, mark);
        len += mark;
    }
    out[len] = 0;
    *out_n = len;
    return out;
}

/* ---- mouse and focus -------------------------------------------------- */

size_t input_mouse(int type, int button, uint32_t mods, int col, int row,
                   unsigned modes, char buf[INPUT_MAX])
{
    unsigned wanted = 0;
    switch (type) {
    case CHISEL_MOUSE_DOWN: case CHISEL_MOUSE_SCROLL: wanted = VT_MODE_MOUSE_ANY; break;
    case CHISEL_MOUSE_UP:   wanted = VT_MODE_MOUSE_ANY & ~VT_MODE_MOUSE_X10; break;
    case CHISEL_MOUSE_DRAG: wanted = VT_MODE_MOUSE_DRAG | VT_MODE_MOUSE_MOVE; break;
    case CHISEL_MOUSE_MOVE: wanted = VT_MODE_MOUSE_MOVE; break;
    }
    if (!(modes & wanted) || col < 0 || row < 0) return 0;

    int sgr = (modes & VT_MODE_MOUSE_SGR) != 0;
    int code = button; /* wheel codes are already xterm's */
    if (type != CHISEL_MOUSE_SCROLL) code = button == 1 ? 2 : button == 2 ? 1 : 0;
    if (type == CHISEL_MOUSE_MOVE || (type == CHISEL_MOUSE_UP && !sgr)) code = 3; /* no button */
    if (type == CHISEL_MOUSE_MOVE || type == CHISEL_MOUSE_DRAG) code += 32;
    if (!(modes & VT_MODE_MOUSE_X10)) {
        if (mods & CHISEL_MOD_SHIFT) code += 4;
        if (mods & CHISEL_MOD_ALT) code += 8;
        if (mods & CHISEL_MOD_CTRL) code += 16;
    }

    if (sgr)
        return (size_t)snprintf(buf, INPUT_MAX, "\033[<%d;%d;%d%c", code, col + 1, row + 1,
                                type == CHISEL_MOUSE_UP ? 'm' : 'M');
    if (col > 222 || row > 222) return 0; /* the old encoding cannot say it */
    return (size_t)snprintf(buf, INPUT_MAX, "\033[M%c%c%c", 32 + code, 33 + col, 33 + row);
}

size_t input_focus(int focused, unsigned modes, char buf[INPUT_MAX])
{
    if (!(modes & VT_MODE_FOCUS)) return 0;
    return (size_t)snprintf(buf, INPUT_MAX, "\033[%c", focused ? 'I' : 'O');
}
