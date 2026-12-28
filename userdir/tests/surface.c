/* surface.c: what the user can do, played against a pretend kernel. Add a
 * function per feature and call it from main. See lib/fakehost.h. */
#include "fakehost.h"
#include "history.h"
#include "stream.h"
#include "term.h"

/* The middle of a cell of a terminal that fills the window. */
static float cell_x(float col) { return px(PADDING_X) + (col + 0.3f) * (float)font_at(FONT_SIZE)->cell_w; }
static float cell_y(float row) { return px(PADDING_Y) + (row + 0.5f) * (float)font_at(FONT_SIZE)->cell_h; }
static const char *copied(void) {
    fake.clipboard[0] = 0;
    key('c', CHISEL_MOD_CMD);
    return fake.clipboard;
}

static void test_text_and_keys(void) {
    start(1600, 800);
    output("hello \x1b[31mred\x1b[0m\r\n$ ");
    CHECK(has(screen(), "hello red\n$"));
    type("ls");
    key(CHISEL_KEY_ENTER, CHISEL_MOD_SHIFT);
    key('b', CHISEL_MOD_ALT);
    CHECK(!strcmp(fake.sent, "ls\033\r\033b"));
    output("\x1b]2;my title\x07");
    frame();
    CHECK(!strcmp(fake.title, "my title"));
}

static void test_selection(void) {
    start(1600, 800);
    output("one two-three four\r\n\xe4\xbd\xa0\xe5\xa5\xbd wide\r\nlast line");
    mouse(CHISEL_MOUSE_DOWN, cell_x(4), cell_y(0), 1, 0, 0);
    mouse(CHISEL_MOUSE_DRAG, cell_x(2), cell_y(1), 0, 0, 0);
    mouse(CHISEL_MOUSE_UP, cell_x(2), cell_y(1), 0, 0, 0);
    CHECK(!strcmp(copied(), "two-three four\n\xe4\xbd\xa0"));
    click(cell_x(8), cell_y(1), 1, CHISEL_MOD_SHIFT);
    CHECK(!strcmp(copied(), "two-three four\n\xe4\xbd\xa0\xe5\xa5\xbd wid"));
    click(cell_x(1), cell_y(0), 2, 0);
    CHECK(!strcmp(copied(), "one"));
    click(cell_x(1), cell_y(2), 3, 0);
    CHECK(has(copied(), "last line"));
    click(cell_x(1), cell_y(2), 1, 0);
    CHECK(!*copied());
    strcpy(fake.clipboard, "one two-three");
    output("\x1b[?2004h");
    key('v', CHISEL_MOD_CMD);
    CHECK(has(fake.sent, "\x1b[200~one two-three"));
}

static void test_scrolling(void) {
    start(1600, 800);
    for (int i = 1; i <= 500; i++) { char line[32]; snprintf(line, sizeof line, "line %d\r\n", i); output(line); }
    CHECK(has(screen(), "line 500") && !has(screen(), "line 400\n"));
    key(CHISEL_KEY_HOME, CHISEL_MOD_SHIFT);
    CHECK(has(screen(), "line 1\n"));
    output("more\r\n"); /* does not move the view */
    CHECK(has(screen(), "line 1\n"));
    type("x");
    CHECK(has(screen(), "more"));
    mouse(CHISEL_MOUSE_SCROLL, 100, 100, 0, 0, 1000);
    frame();
    CHECK(!has(screen(), "more"));
    /* Dragging above the window keeps selecting while time passes. */
    mouse(CHISEL_MOUSE_DOWN, cell_x(0), cell_y(3), 1, 0, 0);
    mouse(CHISEL_MOUSE_DRAG, cell_x(0), -80, 0, 0, 0);
    for (int i = 0; i < 100; i++) { fake.now += 0.016; frame(); }
    mouse(CHISEL_MOUSE_UP, cell_x(0), -80, 0, 0, 0);
    CHECK(strlen(copied()) > 400);
}

static void test_mouse_programs(void) {
    start(1600, 800);
    output("\x1b[?1049h");
    clear_sent();
    mouse(CHISEL_MOUSE_SCROLL, 100, 100, 0, 0, (float)font_at(FONT_SIZE)->cell_h * 2 + 1);
    CHECK(!strcmp(fake.sent, "\x1b[A\x1b[A"));
    output("\x1b[?1000h\x1b[?1006h");
    clear_sent();
    click(cell_x(4), cell_y(2), 1, 0);
    CHECK(!strcmp(fake.sent, "\x1b[<0;5;3M\x1b[<0;5;3m"));
    clear_sent();
    click(cell_x(4), cell_y(2), 1, CHISEL_MOD_SHIFT);
    CHECK(!fake.sent[0]);
}

static void test_links(void) {
    start(1600, 800);
    output("see (https://example.com/a_(b)?x=1). \x1b]8;;https://chisel.test\x1b\\here\x1b]8;;\x1b\\");
    click(cell_x(10), cell_y(0), 1, CHISEL_MOD_CMD);
    CHECK(!strcmp(fake.url, "https://example.com/a_(b)?x=1"));
    click(cell_x(38), cell_y(0), 1, CHISEL_MOD_CMD);
    CHECK(!strcmp(fake.url, "https://chisel.test"));
    fake.url[0] = 0;
    click(cell_x(1), cell_y(0), 1, CHISEL_MOD_CMD);
    CHECK(!fake.url[0]);
}

static void test_bar(void) {
    static const char done[] = "{\"type\":\"result\",\"is_error\":false,\"result\":\"Done.\"}";
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    type("make it bleu");
    for (int i = 0; i < 3; i++) key(CHISEL_KEY_LEFT, 0);
    key(CHISEL_KEY_BACKSPACE, 0);
    type("b");
    key(CHISEL_KEY_RIGHT, CHISEL_MOD_CMD);
    key(CHISEL_KEY_BACKSPACE, 0);
    key(CHISEL_KEY_BACKSPACE, 0);
    type("ue");
    frame();
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.prompt, "make it blue") && !fake.sent[0]);
    key('k', CHISEL_MOD_CMD); /* hide it: the terminal works while the agent runs */
    type("y");
    CHECK(!strcmp(fake.sent, "y"));
    key('k', CHISEL_MOD_CMD);
    key(CHISEL_KEY_ESCAPE, 0);
    CHECK(fake.stopped);
    surface->agent(CHISEL_AGENT_LINE, done, sizeof done - 1);
    fake.agent = 0;
    surface->agent(CHISEL_AGENT_EXIT, "0", 1);
    frame();
    type("and larger"); /* a follow-up */
    key(CHISEL_KEY_ENTER, 0);
    CHECK(fake.agent && !strcmp(fake.prompt, "and larger"));
}

static void test_reload(void) {
    start(1600, 800);
    key('=', CHISEL_MOD_CMD);
    int cols = fake.cols;
    key('k', CHISEL_MOD_CMD);
    type("half a tho");
    surface->shutdown();
    surface->init(&fake_host, 1600, 800, 2, 1);
    CHECK(fake.spawned == 1 && fake.cols == cols);
    type("ught");
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.prompt, "half a thought"));
}

/* ---- conversations with Claude ---- */
#define ASKED(text) "{\"type\":\"chisel\",\"event\":\"prompt\",\"time\":1798477607,\"prompt\":\"" text "\"}\n"
#define ANSWERED(text) "{\"usage\":{\"type\":\"x\"},\"is_error\":false,\"result\":\"" text "\",\"type\":\"result\"}\n"
#define ENDED(code) "{\"type\":\"chisel\",\"event\":\"exit\",\"time\":1798477612,\"code\":" code "}\n"

/* The number of characters on screen, the bar's included. */
static int glyphs(void) {
    int n = 0;
    frame();
    for (int i = 0; i < fake.quad_count; i++) n += fake.quads[i].kind == CHISEL_QUAD_GLYPH;
    return n;
}

static int shows(int turn, const char *prompt, const char *answer) {
    int n;
    const Turn *t = history_turns(&n);
    return turn < n && !strcmp(t[turn].prompt, prompt) && t[turn].answer && !strcmp(t[turn].answer, answer);
}

static void test_transcript(void) {
    clear_logs();
    write_log("20260101-120000", 60, ASKED("make it \\\"blue\\\"") "{\"type\":\"system\"}\n" ANSWERED("It is blue.\\nEnjoy \\ud83d\\ude00") ENDED("0")
              ASKED("again") ENDED("143") ASKED("and once more"));
    start(1600, 800);
    int before = glyphs(), n;
    key('k', CHISEL_MOD_CMD);
    CHECK(glyphs() > before + 40);
    CHECK(shows(0, "make it \"blue\"", "It is blue.\nEnjoy \xf0\x9f\x98\x80") && shows(1, "again", "Stopped."));
    CHECK(!history_turns(&n)[2].answer && n == 3);
    key(CHISEL_KEY_ESCAPE, 0);
    CHECK(glyphs() == before);
    key('k', CHISEL_MOD_CMD);
    CHECK(shows(0, "make it \"blue\"", "It is blue.\nEnjoy \xf0\x9f\x98\x80"));
    history_open("");
    surface->shutdown();
    surface->init(&fake_host, 1600, 800, 2, 1);
    CHECK(shows(1, "again", "Stopped."));
    /* A follow-up joins it, live. */
    type("thanks");
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.session, "20260101-120000") && !strcmp(fake.prompt, "thanks"));
    surface->agent(CHISEL_AGENT_LINE, ANSWERED("Welcome."), sizeof ANSWERED("Welcome.") - 2);
    fake.agent = 0;
    surface->agent(CHISEL_AGENT_EXIT, "0", 1);
    frame();
    CHECK(shows(3, "thanks", "Welcome."));
}

static void test_new_conversation(void) {
    int n;
    clear_logs();
    write_log("20260101-120000", 60, ASKED("one") ANSWERED("1") ENDED("0"));
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    key('n', CHISEL_MOD_CMD);
    history_turns(&n);
    CHECK(n == 0);
    type("fresh");
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.session, "(new)") && !strcmp(fake.prompt, "fresh"));
    /* After 8 hours a new one starts by itself; the old one still shows. */
    write_log("20260101-120000", 9 * 3600, ASKED("one") ANSWERED("1") ENDED("0"));
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    CHECK(shows(0, "one", "1"));
    type("two");
    key(CHISEL_KEY_ENTER, 0);
    history_turns(&n);
    CHECK(!strcmp(fake.session, "(new)") && n == 1);
}

static void test_session_list(void) {
    clear_logs();
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    key('y', CHISEL_MOD_CMD); /* no sessions at all */
    frame();
    key(CHISEL_KEY_DOWN, 0);
    key(CHISEL_KEY_ENTER, 0);
    key(CHISEL_KEY_ESCAPE, 0);
    type("x"); /* back at the prompt */
    CHECK(!fake.sent[0]);
    key(CHISEL_KEY_ESCAPE, 0);
    for (int i = 0; i < 300; i++) {
        char name[64], text[256];
        snprintf(name, sizeof name, "2026-%03d", i);
        snprintf(text, sizeof text, ASKED("request %d") ANSWERED("answer %d") ENDED("0"), i, i);
        write_log(name, 1000 - i, text);
    }
    key('k', CHISEL_MOD_CMD);
    key('y', CHISEL_MOD_CMD);
    for (int i = 0; i < 400; i++) key(CHISEL_KEY_DOWN, 0);
    frame();
    for (int i = 0; i < 400; i++) key(CHISEL_KEY_UP, 0);
    key(CHISEL_KEY_PAGEDOWN, 0);
    key(CHISEL_KEY_DOWN, 0);
    frame();
    key(CHISEL_KEY_ENTER, 0);
    CHECK(shows(0, "request 288", "answer 288"));
    type("go on");
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.session, "2026-288") && !strcmp(fake.prompt, "go on") && !fake.sent[0]);
}

static void test_prompt_history(void) {
    clear_logs();
    write_log("a", 500, ASKED("first") ENDED("0") ASKED("second") ENDED("0") ASKED("second") ENDED("0"));
    write_log("b", 100, ASKED("third") ENDED("0"));
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    type("draft");
    for (int i = 0; i < 9; i++) key(CHISEL_KEY_UP, 0); /* stops at the oldest */
    key(CHISEL_KEY_DOWN, 0);
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.prompt, "second"));
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    type("draft");
    key(CHISEL_KEY_UP, 0);
    key(CHISEL_KEY_DOWN, 0);
    key(CHISEL_KEY_DOWN, 0);
    key(CHISEL_KEY_ENTER, 0);
    CHECK(!strcmp(fake.prompt, "draft"));
}

static void test_broken_log(void) {
    static const char log[] = ASKED("ok \\u00e9") "{\"type\":\"chisel\",\"event\":\"prompt\"}\n{\"type\":\"chisel\"\n\n\"\\\n" ENDED("")
                              "{\"type\":\"result\",\"result\":\"bad \\ud83d \\u12\\uzzzz\"}\n" ASKED("cut \\ud83d\\ude00");
    char text[sizeof log];
    clear_logs();
    for (size_t n = 0; n < sizeof log; n++) { /* cut anywhere */
        snprintf(text, n + 1, "%s", log);
        write_log("a", 1, text);
        start(1600, 800);
        key('k', CHISEL_MOD_CMD);
        frame();
        key('y', CHISEL_MOD_CMD);
        frame();
    }
    int n;
    CHECK(!strcmp(history_turns(&n)[0].prompt, "ok \xc3\xa9") && n == 2);
    clear_logs();
}

static void test_scrolled_transcript(void) {
    static char text[40000];
    clear_logs();
    for (int i = 0; i < 100; i++) snprintf(text + strlen(text), 300, ASKED("request %d") ANSWERED("answer") ENDED("0"), i);
    write_log("long", 1, text);
    start(1600, 800);
    key('k', CHISEL_MOD_CMD);
    int bottom = glyphs();
    for (int i = 0; i < 100; i++) { key(CHISEL_KEY_PAGEUP, 0); frame(); }
    CHECK(glyphs() < bottom); /* "request 1" is shorter than "request 99" */
    mouse(CHISEL_MOUSE_SCROLL, 800, 700, 0, 0, -100000);
    CHECK(glyphs() == bottom);
    surface->resize(120, 90, 2); /* far too small: nothing breaks */
    frame();
    key('y', CHISEL_MOD_CMD);
    frame();
    key('y', CHISEL_MOD_CMD);
    surface->resize(1600, 800, 2);
    CHECK(glyphs() == bottom);
    click(800, 700, 1, 0); /* a click on the bar leaves it open */
    CHECK(glyphs() == bottom);
    click(10, 150, 1, 0); /* on the terminal: below any top strip, left of the bar */
    CHECK(glyphs() < bottom);
    clear_logs();
}

static void test_scale_and_atlas(void) {
    start(1600, 800);
    output("scale");
    surface->resize(800, 400, 1);
    frame();
    CHECK(has(screen(), "scale") && fake.quad_count > 5);
    /* More characters than the atlas holds: it starts over and still draws. */
    unsigned before = font_generation();
    surface->resize(6000, 4000, 2);
    for (int i = 0; i < 40; i++) key('=', CHISEL_MOD_CMD);
    for (int cp = 0x4E00; cp < 0x4E00 + 700; cp++) {
        char s[4] = {(char)(0xE0 | cp >> 12), (char)(0x80 | (cp >> 6 & 63)), (char)(0x80 | (cp & 63)), 0};
        output(s);
        if (cp % 50 == 0) frame();
    }
    frame();
    CHECK(font_generation() != before);
    for (int i = 0; i < fake.quad_count; i++) CHECK(fake.quads[i].kind == CHISEL_QUAD_SOLID || fake.quads[i].uw > 0);
}

static void test_stream(void) {
    static const char tool[] = "{\"message\":{\"type\":\"message\",\"content\":[{\"input\":{\"old_string\":\"{\\\"\",\"file_path\":\"/a/surface/term.c\"},"
                               "\"type\":\"tool_use\",\"name\":\"Edit\"}]},\"type\":\"assistant\"}";
    static const char text[] = "{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"a\\n\\\"b\\\" \xe2\x80\x94\"}]}}";
    char out[200];
    CHECK(stream_read(tool, sizeof tool - 1, out, sizeof out) == STREAM_TOOL && has(out, "Edit"));
    CHECK(stream_read(text, sizeof text - 1, out, sizeof out) == STREAM_TEXT && !strcmp(out, "a\n\"b\" \xe2\x80\x94"));
    for (size_t n = 0; n < sizeof text; n++) stream_read(text, n, out, 8); /* cut anywhere: no crash */
    CHECK(draw_text_wrapped(font_at(13), 0, 0, 10 * 16, 9, "one two three\n\nfour", 0, 1) == 4);
}

int main(void) {
    test_text_and_keys();
    test_selection();
    test_scrolling();
    test_mouse_programs();
    test_links();
    test_bar();
    test_reload();
    test_transcript();
    test_new_conversation();
    test_session_list();
    test_prompt_history();
    test_broken_log();
    test_scrolled_transcript();
    test_scale_and_atlas();
    test_stream();
    return finish();
}
