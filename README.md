<img src="docs/images/icon.png" width="112" alt="Chisel icon: a prompt cut into marble, with a chisel">

# Chisel

A macOS terminal that you chisel into shape by asking. Press Cmd-K, say what you want, and Claude edits the terminal's own source, tests it and swaps it in while your shells keep running.

![A plain black terminal with a request typed into the Cmd-K bar: make the background a deep navy blue and the cursor a thin orange bar](docs/images/cmd-k.png)

## Try it

You need a Mac with Apple Silicon, macOS 14 or newer, and the Xcode Command Line Tools. Cmd-K also needs [Claude Code](https://claude.com/claude-code).

1. Get the source: `git clone https://github.com/sblocktechnologies/chisel && cd chisel`
2. Build and install: `make install`
3. Open Chisel, press Cmd-K, and ask for a change.

The request above took 45 seconds. This is the same window, with the same shell, when it was done:

![The same terminal with a navy background. The bar shows the request and Claude's answer.](docs/images/cmd-k-answer.png)

## What a prompt can do

Chisel starts as a plain terminal: no tabs, no splits, no status bar. In one test run we gave a stock Chisel twelve requests, one after another. Each took about 3 to 15 minutes. These are real screenshots of the result, taken afterwards in a demo folder, so every picture shows the features added by the other prompts too. These are the full prompts.

![Amber text with a soft glow, colored bars beside each command, and a status bar](docs/images/theme-status-bar.png)

> Give me a warm retro amber theme: near-black brown background, amber text, a matching 16-color palette, and a soft glow feel if you can manage it.

> Add a slim status bar at the bottom: current directory (with ~ for home), git branch with a dot when dirty, the last command's exit code in red when it failed, and a clock on the right. Match the theme.

> Add a small live CPU and memory sparkline graph to the status bar, updating every second, drawn with thin bars in the theme colors.

![Three panes, with the two unfocused ones dimmed](docs/images/split-panes.png)

> Add split panes: Cmd-D splits to the right, Cmd-Shift-D splits down, Cmd-] and Cmd-[ move focus, Cmd-W closes the focused pane. Each pane is its own shell starting in the current pane's directory. Dim unfocused panes slightly and draw thin dividers.

![A search field at the top right, with three matches highlighted](docs/images/search.png)

> Add Cmd-F search through scrollback: a small search field top right, all matches highlighted, Enter and Shift-Enter jump between matches with a match counter, Escape closes.

![A picture of hills at sunset, drawn between two commands](docs/images/inline-images.png)

> Add inline images: support the iTerm2 inline image protocol (OSC 1337 File=) so that a command like imgcat shows a PNG or JPEG right in the terminal, scrolling with the text. Also add a tiny imgcat script in ~/.chisel/bin if needed.

This was the slowest one, at 15 minutes. For this picture we also had to mark the `imgcat` script as executable by hand.

![A strip at the right edge shows the whole scrollback in small](docs/images/minimap.png)

> Add a scrollback minimap along the right edge of each pane: a narrow strip showing the shape of the text in scrollback, with the visible region highlighted and the red/green command marks shown. Clicking it jumps there.

![Scanlines, with darker corners](docs/images/crt.png)

> Add a CRT mode toggled with Cmd-Shift-C: scanlines, a slight vignette darkening toward the corners, and a subtle flicker. Tell me honestly in your answer what a real CRT shader would need that you could not do.

The answer said that this is an overlay of see-through rectangles, not a shader.

## How it works

Chisel has two parts. The **kernel** is the app: window, GPU drawing, shells, reload, crash recovery. It never changes under you. The **surface** is everything you see: escape-sequence parser, grid, fonts, layout, keys and the Cmd-K bar. It is plain C in `~/.chisel/surface`, compiled to one library, and it is yours.

```
 Cmd-K  ->  Claude edits ~/.chisel/surface  ->  chisel reload
                                                   |
      build  ->  contracts  ->  swap  ->  git commit
        |            |            |
        +---- fail --+            +-- crash: back to the last good surface
              |
              nothing changes, and Claude reads the error

 kernel: window, GPU, shells and their recent output   (stays running)
 surface: parser, grid, fonts, layout, keys, bar       (replaced)
```

- **Reload.** A new surface is built and must pass the contracts below before it runs. The kernel owns the shells and keeps up to 4 MB of recent output for each, which the new surface replays to rebuild its screen. Every reload that changes something is a git commit in `~/.chisel`. The agent is told to run your Chisel's own tests too; the reload enforces them only for updates.
- **Crashes.** Every call into the surface runs under a guard. If the surface crashes, or hangs for about 10 seconds, the kernel loads the last good version, keeps your shells, and writes `~/.chisel/crash.log`. This is a safety net, not a proof: a crash while a system lock is held can still hang the app.
- **Safe mode.** Hold Shift at launch, or run `chisel --safe`, to start with the stock surface.
- **Sessions.** The bar keeps the conversation, so a follow-up has its context. Cmd-N starts a new one, Cmd-Y lists earlier ones. The logs are in `~/.chisel/sessions`.
- **Updates.** A new version of the app can bring a new stock surface. Chisel keeps the stock source on a git branch and merges it into yours. If the merge is clean, it is built, checked, tested and swapped in. If not, Claude finishes it. `chisel update --abort` goes back.
- **Menus.** The menus and the Keyboard Shortcuts panel are made from one text file, `~/.chisel/shortcuts`. Claude updates it when it adds a key, so new features show up there.

![The Keyboard Shortcuts panel of a stock Chisel](docs/images/shortcuts.png)

## The contracts

`chisel check` runs a surface without a window, with real shells. It must pass all of these (the numbers match the output; there is no 6):

- **1.** A shell starts, typed keys reach it, and Ctrl-C stops a program.
- **2.** Output appears in the text of the screen and as visible glyphs, and each frame is drawn exactly once.
- **3.** Resizing the window changes the rows and columns the shell sees, both up and down.
- **4.** Cmd-K, text and Enter start the agent with that text. Escape closes the bar without starting it. The shell sees none of the typing.
- **5.** A reload keeps the same shell and its output, does not answer old terminal queries again, and typing still works.
- **7.** The first frame comes within 50 ms, one typed character is handled within 5 ms, and all source stays under 15,000 lines.

They catch a broken terminal. They do not prove that a feature does what you asked.

## Requirements and limits

- Apple Silicon and macOS 14 or newer. There is no Intel, Linux or Windows version.
- The Xcode Command Line Tools must stay installed, because every change is compiled on your Mac. `make doctor` checks this.
- Cmd-K runs [Claude Code](https://claude.com/claude-code) with **your own Claude account**, so requests count against your plan or API bill. Without it, Chisel is a plain terminal that you can still edit by hand.

**What the agent may do.** It runs in `~/.chisel` with edits accepted without asking (`--permission-mode acceptEdits`) and this list of allowed tools:

```
Read,Edit,Write,Glob,Grep,Bash(make:*),Bash(./bin/chisel:*),Bash(git:*),Bash(chmod:*)
```

Your own Claude Code settings apply on top. This is not a sandbox: `make` runs whatever the Makefile and tests say, and the surface it writes runs as you, inside the app. `./bin/chisel` can read your screen and type into your terminal. Do not paste a prompt you would not run as a script.

**What the stock terminal does not do:**

- No tabs, splits, search or settings window. Ask for them. One window per running app.
- No ligatures. No right-to-left text layout.
- No images: no sixel, no kitty graphics, no iTerm2 images. No kitty keyboard protocol.
- Combining marks work, but emoji joined from several (families, professions) show as separate emoji.
- Input methods work and their popup opens at the caret, but the text being composed is not shown until it is committed.
- Underline colors are ignored.
- The surface API has rectangles, glyphs and images from one 2048 x 2048 texture. It has no custom shaders and no audio call.

**Numbers**, measured on an Apple M4 that was busy with other work:

| | |
| --- | --- |
| Source, kernel and stock surface | 9,264 lines (limit 15,000) |
| Surface start to first frame, headless (`make check`) | 1.8 to 3.5 ms |
| Parser, plain ASCII (`make -C tools bench`) | 895 MB/s |
| Parser, colored `ls` output | 632 MB/s |
| Parser, dense escape sequences | 317 MB/s |
| Parser, mixed UTF-8 text | 225 MB/s |

The parser numbers are for parsing alone, without drawing. We have not measured app launch or latency from key to screen, or compared them with other terminals.

## Testing

- `make check` runs the contracts on the stock surface. It takes a few seconds and needs no window.
- `make test` runs everything that needs no window: the tests a user's Chisel ships with, the kernel, updates, parser unit tests with the address sanitizer, and the two below.
- **Comparison with tmux.** Recorded output from vim, less, zsh, git and others is fed to Chisel's parser and to tmux, and the screens are compared cell by cell. Random sequences get the same treatment. Without tmux, `make test` says so and skips this part (`brew install tmux`).
- **Fuzzer.** Random and damaged input goes through the parser under the address and undefined-behavior sanitizers. For a longer run: `make -C tools fuzz SECONDS=300 CASES=20000`.
- `make test-gui` drives the real app in a background window. It needs a login session.

## Customizing by hand

Claude is optional. The surface is ordinary C:

```sh
cd ~/.chisel
$EDITOR surface/config.h            # font, colors, cursor, padding
./bin/chisel reload -m "My colors"   # build, check, swap in, commit
git log                             # every change; git revert to undo one
```

Chisel must be running for `reload`. `~/.chisel/AGENTS.md` explains the files, for you as much as for Claude.

## Project layout

- `kernel/`: the app, in C and Objective-C. `chisel.h` is the interface to the surface.
- `surface/`: the stock surface, in C with one small assembly file.
- `userdir/`: what else is copied to `~/.chisel`: guide, shortcuts, Makefile, tests.
- `tests/` and `tools/`: tests, recordings, fuzzer, benchmark, installer.
- `AGENTS.md`: the guide for contributors.

## Uninstall

`make uninstall` removes the app. Your customizations stay in `~/.chisel`. Delete that folder too if you do not want them.

`make install` uses `/Applications`, or `~/Applications` when that is not writable. For another folder, pass `PREFIX=/some/folder` to both commands.

## Status

Early: version 0.4. Chisel was built in days with AI agents. For you that means:

- It has been tried on very few machines. Expect bugs, and keep another terminal around.
- The tests are broad, but no one has done a security review.
- Things may change between versions. Your surface is merged, not replaced, and its history is in git.

## License

MIT. See [LICENSE](LICENSE).
