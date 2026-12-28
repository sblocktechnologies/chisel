/* config.h: every setting in one place. Change a value here, reload, done.
 *
 * Sizes are in points (1 point = 2 pixels on a Retina screen). Theme colors are
 * 0xRRGGBB; UI colors are 0xRRGGBBAA (the last byte is opacity). */
#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>

/* ---- font ------------------------------------------------------------- */
/* The first installed family wins. The first one here is SF Mono, under the
 * name macOS gives its built-in copy. */
#define FONT_FAMILIES "SF Mono", ".AppleSystemUIFontMonospaced-Regular", "Menlo"
#define FONT_SIZE     13.0f
#define FONT_SIZE_MIN 6.0f
#define FONT_SIZE_MAX 72.0f
#define FONT_THICKEN  0      /* 1: slightly bolder strokes, like Terminal.app */
#define LINE_HEIGHT   1.12f  /* times the font's own line height */

/* ---- terminal theme --------------------------------------------------- */
#define THEME_FG     0xD6DAE2
#define THEME_BG     0x000000
#define THEME_CURSOR 0xE8EBF0
static const uint32_t THEME_ANSI[16] = {
    /* black    red       green     yellow    blue      magenta   cyan      white */
    0x1C1F26, 0xF0716F, 0x86C98A, 0xE8BF6F, 0x6FA8F5, 0xC792EA, 0x66C7CF, 0xC5CAD3, /* normal */
    0x646B78, 0xFF918C, 0xA5E3A6, 0xFFDA94, 0x96C3FF, 0xDEB3FA, 0x90E2E6, 0xFFFFFF, /* bright */
};
#define SELECTION_COLOR 0x4A7FD080 /* drawn behind the text */
#define SCROLLBAR_COLOR 0xFFFFFF50
#define BELL_COLOR      0xFFFFFF28 /* the flash */

/* ---- terminal behavior ------------------------------------------------ */
#define PADDING_X         8.0f  /* between the edge of a terminal and its text */
#define PADDING_Y         6.0f
#define SCROLLBACK_ROWS   10000
#define SCROLL_SPEED      1.0f
#define SCROLL_ON_OUTPUT  0     /* 1: new output jumps back to the bottom */
#define CURSOR_SHAPE      VT_CURSOR_BLOCK /* or VT_CURSOR_BAR, VT_CURSOR_UNDERLINE */
#define CURSOR_BLINK      1     /* both apply until a program picks its own cursor */
#define CURSOR_BLINK_TIME 0.55  /* seconds on, then off */
#define CURSOR_BLINK_STOP 12.0  /* stop blinking (stay on) after this long without activity */
#define OPTION_AS_META    1     /* 0: Option types macOS characters such as é and ∫ */
#define SHIFT_ENTER_NEWLINE 1   /* Shift-Enter makes a new line in Claude Code */
#define PROGRAMS_SET_CLIPBOARD 1 /* OSC 52: a program (tmux, vim over ssh) may copy */

/* ---- the Cmd-K bar and toasts ------------------------------------------ */
#define UI_FONT_SIZE    13.0f
#define UI_BG           0x15171CFF
#define UI_BORDER       0x343843FF
#define UI_TEXT         0xE4E7ECFF
#define UI_DIM          0x858C99FF
#define UI_ACCENT       0xE08A63FF
#define UI_ERROR        0xF0716FFF
#define UI_OK           0x86C98AFF
#define UI_TALK_HEIGHT  0.5f /* the most of the window the conversation above the prompt takes */
#define TOAST_SECONDS   4.0
#define ERROR_SECONDS   14.0
#endif
