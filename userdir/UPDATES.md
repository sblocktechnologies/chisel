# What changed in the stock surface

Newest first. Each entry is for whoever merges it into a customized surface: what
it is for, what it touches, how to verify it. How to finish a merge: "Updates" in
`AGENTS.md`.

## 0.4 (2026-12-28)

### Renamed to Chisel

What the user gets: the same terminal under a new name. It was called Slate. The
app is Chisel.app, the command is `chisel`, and this directory is `~/.chisel`.

What changed: the name, and nothing else in the source.

- C names: `SlateHost`, `SlateKey` and the other types are `ChiselHost`, `ChiselKey`
  and so on. `SLATE_KEY_ENTER` and every other `SLATE_` macro starts with `CHISEL_`.
  The entry point is `chisel_surface_entry`.
- The header is `chisel.h`, no longer `slate.h`. The kernel still writes it.
- `./bin/chisel` instead of `./bin/slate`, `CHISEL_HOME` instead of `SLATE_HOME`,
  `chisel.log` instead of `slate.log`.
- The kernel's own lines in `sessions/*.jsonl` have the type `chisel`.
  `surface/stream.c` and `surface/history.c` read that.

What to do when merging: a copy that was moved here from `~/.slate` by the owner's
script already has the new names, on this branch and on `stock`. The merge is then
small: this entry, a comment and a string length in `surface/`, and new recordings
in `tests/data`. If code of the user still has an old name, change it.

Verify: `git grep -iw slate` finds only this entry. `make test`. Cmd-K still shows
earlier conversations.

## 0.3 (2026-12-28)

### Menus and a shortcut list

By hand: make `shortcuts` list what this terminal really does (see 0.3 in UPDATES.md)

What the user gets: a menu for every group of shortcuts, with "Ask Claude…" as the
first item, and Help > Keyboard Shortcuts, a cheat sheet. Both are made from the
new file `shortcuts`. A click on a menu item presses its key.

What changed: `shortcuts` (new) and `tests/shortcuts.sh` (new, fails when a line
cannot be read). `AGENTS.md` now says to keep the list true with every change. No
surface code changed for this.

What to do when merging: `shortcuts` arrives as stock's list, without a conflict,
and so without anything the user added. Make it describe this surface:

1. Read the user's input code, not only the diff: `shortcut`, `surface_key` and
   `surface_mouse` in `surface/surface.c`, `bar_key` and `list_key` in `bar.c`,
   `scroll_key` in `term.c`, `term_mouse` in `select.c`, and any key or mouse
   function the user added (`git diff stock...HEAD -- surface`).
2. Add each of the user's shortcuts under a menu where they would look for it.
   Tabs, for example, get their own `# Tabs` section with the real keys. A range
   such as Cmd-1 to Cmd-9 can be one line to read: `- ⌘1 to ⌘9   Go to a tab`.
   Things to click, such as buttons, belong in the list too, as `- ` lines.
3. Remove or correct the stock lines for what the user removed, moved to another
   key or changed. Labels are for people: say what happens.
4. A key that only means something at certain moments (Return, Escape, arrows in a
   panel) is a `- ` line, so that a menu click cannot type it into a shell.

Verify: `./bin/chisel shortcuts` prints the list and exits with 0. Every `cmd-` key in
the input code is in it, and every one in it is in the code.

### Two small fixes

- `surface/bar.c`, `bar_init`: when Claude was started by the app and not by the bar
  (an update), the time shown next to its progress counts from then, not from 0.
- `tests/surface.c`, `test_scrolled_transcript`: the click that closes the
  bar goes to y = 150, so it also hits the terminal when a strip of tabs is on top.

## 0.2 (2026-12-28)

### Agent session history

What the user gets: Cmd-K shows the conversation with Claude above the prompt, and
it is still there after a reload or a restart. In the open bar:

- A new request continues the conversation. Cmd-N starts a new one. The bar also
  starts a new one by itself when the last was over 8 hours ago.
- Cmd-Y lists past conversations: arrows, Page Up/Down or the wheel move, Return
  or a click opens one, Escape goes back.
- Up and Down recall earlier requests, like a shell. Page Up/Down and the wheel
  scroll the conversation.

What changed and why:

- `surface/history.c`, `history.h` (new): read the kernel's logs. The conversation
  on show (`history_open`, `history_ask`, `history_feed`, `history_end`,
  `history_turns`), the list (`history_sessions`, `history_session`), earlier
  requests (`history_prompt`), the current session (`history_current`).
- `surface/bar.c`: the state struct lost `request` and `failed`, since turns now
  live in `history.c`, and gained the session, scroll, list and recall fields.
  `submit` calls `agent_start_in` with the session on show. New: `show`,
  `show_current`, `open_list`, `recall`, `list_key`, `bar_mouse`. `draw_open` is
  now `draw_turns`, `draw_talk` and `draw_hint`; `draw_list` draws the list.
  `agent_finished` takes its toast from the last turn.
- `surface/bar.h`, `surface.c`: `bar_mouse(m)` returns 1 when the mouse was over
  the open bar. `surface_mouse` must ask it before anything that lies under the
  bar, but not during a drag that began in a terminal (`mouse_owner`).
- `surface/stream.c`, `stream.h`: `stream_read` also reads the kernel's own log
  lines (`STREAM_PROMPT`, `STREAM_EXIT`) and decodes `\uXXXX` with surrogate pairs.
- `surface/config.h`: `UI_TALK_HEIGHT`, how much of the window the conversation
  may take.
- `tests/surface.c`: `test_transcript`, `test_new_conversation`,
  `test_session_list`, `test_prompt_history`, `test_broken_log`,
  `test_scrolled_transcript`. `tests/lib/fakehost.h`: `agent_start_in` at the end
  of `fake_host`, `fake.session`, `clear_logs`, `write_log`, and `user_dir` is
  `build/fake-home`.

Needs from the kernel: `agent_start_in` and the logs in `sessions/` ("Agent
sessions" in `chisel.h`), both since kernel 0.2.

Keep in mind when merging: the bar takes Cmd-N and Cmd-Y only while it is open.
`surface_key` handles the app's shortcuts first, so a custom Cmd-N or Cmd-Y there
hides the bar's: let the bar have them while `bar_is_open()`.

Verify: `make test`. Then Cmd-K shows the last conversation, Cmd-Y the list with
at least that one, Escape twice closes both, and the wheel over the open bar
scrolls the conversation, not the terminal.

**Also new in kernel 0.2** (nothing to merge): a clear color with an alpha below
0xFF, the last argument of `host->draw`, makes the window see-through there. And
`agent_start_in` starts Claude in a session you choose, or in a new one.
