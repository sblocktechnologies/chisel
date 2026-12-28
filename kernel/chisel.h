/* chisel.h: the contract between the Chisel kernel and a surface.
 *
 * The kernel is the frozen native part: window, GPU, PTYs, reload, crash guard.
 * The surface is a dylib the user (and their agents) may rewrite freely: it
 * parses terminal output, keeps the grid, lays out the UI and emits quads.
 *
 * Rules:
 *  - Every call in both directions happens on the main thread.
 *  - The surface is plain C. It defines no Objective-C classes.
 *  - Pixels are backing pixels, origin top-left.
 *  - Colors are 0xRRGGBBAA with straight alpha.
 *
 * Compatibility: the kernel must run every older surface. So ChiselHost only grows
 * at its end, existing functions, constants and structs keep their meaning, and
 * CHISEL_API_VERSION stays 1. It changes only to break this rule on purpose: the
 * kernel refuses a surface built for another version.
 */
#ifndef CHISEL_H
#define CHISEL_H

#include <stddef.h>
#include <stdint.h>

#define CHISEL_API_VERSION 1
#define CHISEL_ATLAS_SIZE 2048 /* one RGBA8 texture, CHISEL_ATLAS_SIZE square */

/* ---- drawing ---------------------------------------------------------- */

enum {
    CHISEL_QUAD_SOLID = 0, /* filled rect in `color`; atlas ignored */
    CHISEL_QUAD_GLYPH = 1, /* atlas alpha is coverage, tinted by `color` */
    CHISEL_QUAD_IMAGE = 2, /* atlas RGBA (straight alpha), times color alpha */
};

typedef struct ChiselQuad {
    float x, y, w, h;     /* destination rect */
    float u, v, uw, vh;   /* source rect in the atlas, in atlas pixels */
    uint32_t color;       /* 0xRRGGBBAA */
    uint32_t kind;        /* CHISEL_QUAD_* */
} ChiselQuad;

/* ---- input ------------------------------------------------------------ */

enum {
    CHISEL_MOD_SHIFT = 1 << 0,
    CHISEL_MOD_CTRL  = 1 << 1,
    CHISEL_MOD_ALT   = 1 << 2,
    CHISEL_MOD_CMD   = 1 << 3,
};

/* Special keys. Any other key is the Unicode code point of the unshifted,
 * lowercase character on that key (for example 'a', '1', '/'). */
enum {
    CHISEL_KEY_NONE = 0,
    CHISEL_KEY_ENTER = 0x10000000, CHISEL_KEY_TAB, CHISEL_KEY_BACKSPACE,
    CHISEL_KEY_ESCAPE, CHISEL_KEY_DELETE, CHISEL_KEY_INSERT,
    CHISEL_KEY_UP, CHISEL_KEY_DOWN, CHISEL_KEY_LEFT, CHISEL_KEY_RIGHT,
    CHISEL_KEY_HOME, CHISEL_KEY_END, CHISEL_KEY_PAGEUP, CHISEL_KEY_PAGEDOWN,
    CHISEL_KEY_F1, CHISEL_KEY_F2, CHISEL_KEY_F3, CHISEL_KEY_F4, CHISEL_KEY_F5,
    CHISEL_KEY_F6, CHISEL_KEY_F7, CHISEL_KEY_F8, CHISEL_KEY_F9, CHISEL_KEY_F10,
    CHISEL_KEY_F11, CHISEL_KEY_F12,
};

typedef struct ChiselKey {
    uint32_t key;     /* CHISEL_KEY_* or a code point; 0 for text-only input */
    uint32_t mods;    /* CHISEL_MOD_* */
    const char *text; /* UTF-8 the key inserts (layout, dead keys, IME), or NULL */
    int repeat;       /* 1 when this is a key repeat */
} ChiselKey;

enum { CHISEL_MOUSE_DOWN, CHISEL_MOUSE_UP, CHISEL_MOUSE_MOVE, CHISEL_MOUSE_DRAG, CHISEL_MOUSE_SCROLL };

typedef struct ChiselMouse {
    int type;        /* CHISEL_MOUSE_* */
    int button;      /* 0 left, 1 right, 2 middle */
    int clicks;      /* 1, 2, 3 for DOWN */
    float x, y;      /* position */
    float dx, dy;    /* SCROLL: delta in pixels, positive dy scrolls content down */
    uint32_t mods;
} ChiselMouse;

/* ---- kernel services the surface may call ------------------------------ */

typedef struct ChiselSpawn {
    const char *const *argv; /* NULL: the user's login shell */
    const char *cwd;         /* NULL: home directory */
    int cols, rows;
} ChiselSpawn;

enum { CHISEL_NOTICE_INFO = 0, CHISEL_NOTICE_ERROR = 1 };
enum { CHISEL_AGENT_LINE = 0, /* one line of the agent's stream-json output */
       CHISEL_AGENT_EXIT = 1  /* data is the exit code as decimal text */ };

typedef struct ChiselHost {
    int api_version;

    /* PTYs live in the kernel and survive a surface reload. */
    int  (*pty_spawn)(const ChiselSpawn *spawn);          /* returns id > 0, or -1 */
    void (*pty_write)(int id, const void *data, size_t n);
    void (*pty_resize)(int id, int cols, int rows, int width_px, int height_px);
    void (*pty_close)(int id);
    int  (*pty_list)(int *ids, int cap);                 /* live ids; returns count */
    /* Feed everything the kernel still has logged for this PTY (a ring of
     * recent output) back through surface->pty_data with replay = 1. A
     * reloaded surface calls this to rebuild its screen. */
    void (*pty_replay)(int id);
    int  (*pty_cwd)(int id, char *buf, size_t cap);      /* cwd of the foreground process; 0 ok */
    int  (*pty_process)(int id, char *buf, size_t cap);  /* name of the foreground process; 0 ok */

    /* Drawing. Upload glyphs to the atlas, then submit one list of quads per
     * frame from surface->frame. Quads are drawn in order with alpha blending. */
    void (*atlas_upload)(int x, int y, int w, int h, const uint8_t *rgba);
    /* A clear_color alpha below 0xFF makes the window see-through there. */
    void (*draw)(const ChiselQuad *quads, int count, uint32_t clear_color);
    void (*request_frame)(void);                         /* call surface->frame soon */
    void (*request_frame_after)(double seconds);         /* for blink and animation */

    /* Window and system. */
    void  (*set_title)(const char *utf8);
    void  (*clipboard_set)(const char *utf8);
    char *(*clipboard_get)(void);                        /* malloc'd; caller frees; may be NULL */
    void  (*open_url)(const char *url);
    void  (*bell)(void);
    void  (*quit)(void);
    double (*now)(void);                                 /* monotonic seconds */
    const char *(*user_dir)(void);                       /* ~/.chisel (or $CHISEL_HOME) */
    void  (*log)(const char *fmt, ...);

    /* Small blobs the kernel keeps across reloads (layout, scroll position).
     * state_get returns kernel-owned memory valid until the next state_set of
     * that key, or NULL. */
    void        (*state_set)(const char *key, const void *data, size_t n);
    const void *(*state_get)(const char *key, size_t *n);

    /* The customizing agent (Claude Code, run by the kernel in user_dir).
     * Output arrives through surface->agent. One agent at a time. */
    int  (*agent_start)(const char *prompt);             /* 0 ok, -1 busy or unavailable */
    void (*agent_stop)(void);
    int  (*agent_running)(void);

    /* Ask the kernel to rebuild, check and swap the surface (same as `chisel reload`). */
    void (*reload)(void);

    /* Text input. With option-as-meta on, Option+key arrives as a key with
     * CHISEL_MOD_ALT and text = NULL (no dead keys, no macOS special
     * characters). Off (the default): Option types what macOS would type. */
    void (*set_option_as_meta)(int on);
    /* Where the text caret is, so input-method popups appear next to it. */
    void (*set_caret)(float x, float y, float height);

    /* Agent sessions. The kernel logs every agent run to
     * user_dir()/sessions/<name>.jsonl (name is a start time, 20261228-110501,
     * with -2, -3... for more in the same second):
     *   {"type":"chisel","event":"prompt","time":<unix>,"prompt":"..."}
     *   ...Claude's stream-json lines, as passed to surface->agent...
     *   {"type":"chisel","event":"exit","time":<unix>,"code":<n>}
     * and names the current session in user_dir()/sessions/current. A surface
     * reads these files to show history.
     * agent_start continues the current session when it was used in the last
     * 8 hours, so a follow-up keeps its context; otherwise it starts a new one.
     * agent_start_in chooses: session NULL starts a new session, else it is
     * the name of a logged session to continue. When that log names no Claude
     * session (Claude never answered), it starts a new one under a new name.
     * Returns as agent_start. */
    int (*agent_start_in)(const char *prompt, const char *session);
} ChiselHost;

/* ---- what a surface must provide --------------------------------------
 *
 * What the kernel guarantees:
 *  - Ctrl and Cmd combinations, and special keys (Enter, arrows, ...), arrive
 *    with text = NULL. Text-only input (an IME commit) arrives with key = 0.
 *  - pty_exit passes the exit code, or 128 + the signal number. It is not
 *    sent for a PTY the surface closed itself with pty_close.
 *  - After init the kernel calls focus, then frame.
 *  - The atlas is cleared before every init: upload your glyphs again.
 */

typedef struct ChiselSurface {
    int api_version;

    /* reloaded = 1 when PTYs may already exist: list them, attach, and call
     * host->pty_replay for each. On a fresh start, spawn a shell. */
    void (*init)(const ChiselHost *host, int width_px, int height_px, float scale, int reloaded);
    /* Called before the dylib is swapped out. Save what you need with state_set. */
    void (*shutdown)(void);

    void (*resize)(int width_px, int height_px, float scale);
    void (*focus)(int focused);
    void (*key)(const ChiselKey *key);
    void (*mouse)(const ChiselMouse *mouse);

    /* replay = 1: bytes come from the kernel's log. Do not answer queries
     * (no pty_write) and do not ring the bell while replaying. */
    void (*pty_data)(int id, const uint8_t *data, size_t n, int replay);
    void (*pty_exit)(int id, int status);

    /* Draw now: call host->draw exactly once. */
    void (*frame)(double now);

    void (*agent)(int kind, const char *data, size_t n); /* CHISEL_AGENT_* */
    void (*notice)(int level, const char *utf8);         /* CHISEL_NOTICE_*; kernel messages such as a failed reload */

    /* The visible screen of the focused terminal as UTF-8: one line per row,
     * trailing blanks trimmed, rows joined by '\n'. Returns bytes written
     * (not counting the NUL). Used by contracts and by `chisel screen`. */
    size_t (*dump_text)(char *buf, size_t cap);
} ChiselSurface;

/* The one symbol a surface dylib exports. */
const ChiselSurface *chisel_surface_entry(void);

#endif
