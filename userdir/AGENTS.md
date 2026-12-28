# This is a running terminal

Chisel is a macOS terminal that is changed by editing its source. This directory
holds the source of its surface: everything drawn in the window. The user is
looking at it now, and their shells keep running while you change it.

## Files in surface/

- `config.h`: every setting: font, colors, padding, cursor, scrolling, bar.
- `surface.c`: entry point, layout, which terminal gets input, app shortcuts.
- `bar.c`: the Cmd-K bar and toasts. `stream.c` turns Claude's output into words,
  `history.c` reads past conversations.
- `term.h`: one terminal (`Term`). `term.c` its life, resize, scrolling, keys;
  `grid.c` its drawing; `select.c` its mouse: selection, links, wheel.
- `draw.h`: call these to draw: rectangles, panels, text, clipping.
- `font.c`: fonts, glyph atlas. `box.c`: line and block characters.
- `input.c`: keys, paste and mouse as bytes for the shell.
- `vt.h`, `vt.c`: escape-sequence parser, grid, history. You rarely need to
  change these; read `vt.h` for what they offer (title, cwd, prompt marks).
- `base.h`: `host`, the screen scale, `Area`. `../chisel.h`: the kernel's contract.
- `../shortcuts`: the list of every shortcut and gesture. The menus and the cheat
  sheet are made from it. It binds nothing; its header explains the format.

## How to

- Theme, font, sizes, cursor: `config.h` only.
- A new UI element (status bar, clock): reserve its space in `layout_rect` in
  `surface.c`, draw it in `draw_all` with the `draw.h` helpers. For something that
  changes with time, call `host->request_frame_after(seconds)` while drawing.
- A shortcut: `shortcut` in `surface.c`, and its line in `shortcuts`.
- Another terminal (split, tab): `add_term(0, cwd)`, give each index its
  rectangle in `layout_rect`, set `active`, then `layout()` and `update_focus()`.
  Drawing, mouse, exit and reload already handle several. For hidden tabs, skip
  them in `draw_all` and in the mouse search. Keep new layout state across
  reloads in `surface_shutdown` and `surface_init`.
- Facts about a shell: `host->pty_cwd(t->pty, ...)`, `host->pty_process(...)`.
  Never block: to run a program such as git, read its files instead (`.git/HEAD`)
  and not on every frame.

## Sessions

The kernel logs each conversation with Claude to `sessions/<name>.jsonl` and names
the latest one in `sessions/current`. The bar only reads them: the conversation
above the prompt, the list (Cmd-Y) and earlier requests (Up). Cmd-N starts a new
conversation. `chisel.h` ("Agent sessions") has the format.

## Every change

1. Edit the source. When it adds, removes or changes a shortcut or a gesture, edit
   `shortcuts` too, in the same reload: users find features in the menus, and a
   menu item presses the key its line names. `./bin/chisel shortcuts` shows the
   result and names lines it cannot read.
2. `./bin/chisel reload -m "what changed"` builds, runs the contracts, swaps the
   surface in and commits. Exit code 0: it is live. Otherwise nothing changed:
   read the output, fix, reload again.
3. Look at it: `./bin/chisel screenshot /tmp/chisel.png`, then open the image.
   `./bin/chisel screen` prints the text, `./bin/chisel status` the app's state.
4. `./bin/chisel type "text"` and `./bin/chisel key cmd-k` press keys in the user's
   real terminal. Use them only for harmless checks and undo what you typed.
5. `./bin/chisel render build/surface.dylib tests/data/vim.bin /tmp/x.png 100 30`
   draws recorded output without touching the user's terminal.

Undo: `git revert --no-edit HEAD`, then `./bin/chisel reload -m "Undo ..."`.
Crashes go to `crash.log` (Chisel returns to the last good surface), `host->log`
output to `chisel.log`.

## Updates

A new version of the app can bring a newer stock surface. It is a git merge: the
branch `stock` holds the stock source, `UPDATES.md` says what each change is for.
`./bin/chisel update --status` tells whether one is pending or unfinished.

- To take a pending one: `./bin/chisel update`. Without conflicts it tests the
  result, swaps it in and commits it. It also stops, without conflicts, when a
  stock change asks for work by hand and the surface is customized.
- To finish one that stopped: read `UPDATES.md` (`--status` names the versions
  that are new here, there can be several), then edit the conflicted files
  (all of them, this one and tests too) until the user's features and the new
  stock ones both work. Never resolve a conflict by dropping what the user added.
  Files that merged by themselves can still be wrong together, so check them.
  Then `make test` and `./bin/chisel reload -m "Update to stock <version>"`,
  which commits the merge. Do not commit it yourself.
- `./bin/chisel update --abort` goes back to before the update. `--skip` leaves
  this version out for good.
- Undo a finished one: `git revert -m 1 --no-edit <merge commit>`, then reload.

## Rules

- Edit only `surface/`, `tests/` and `shortcuts` (an update may touch the rest). Never the app bundle, `chisel.h`, `build/`, `bin/`.
- Plain C, no new dependencies, no Objective-C.
- All source has a hard limit of 15,000 lines, about 7,000 of them free. Change
  what the request needs and delete what it replaces.
- Add a small test for each feature in `tests/surface.c`; run `make test`.
- Keep the comment at the top of each file true, and this file's list too.
- The bar shows your final answer: one or two plain sentences, no Markdown.
- The contracts, which every reload must pass:
  1. A shell starts, typing reaches it, Ctrl-C works.
  2. Output shows up in `dump_text` and as glyphs in the frame; one `draw` per frame.
  3. A window resize changes the shell's rows and columns.
  4. Cmd-K, text, Enter starts the agent; Escape closes the bar; the shell sees none of it.
  5. A reload keeps the shell and its output, and answers no old queries.
  7. First frame within 50 ms, a typed character within 5 ms, the line limit.
