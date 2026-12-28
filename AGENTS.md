# Chisel

A terminal emulator written from scratch, with no dependencies beyond the OS and clang. It starts as a plain black terminal. The user presses Cmd-K, asks Claude for a change, and Claude edits the terminal's own code, which is checked and hot reloaded while the shells keep running.

This file is the guide for contributors, human or agent. `README.md` is for users. If there is an `AGENTS.local.md` next to it, read that too: it holds notes about one machine and is never committed.

## Stack and why

- Plain C for the surface, C and Objective-C (Cocoa, Metal) for the macOS kernel. Built with the system clang and a Makefile. No packages.
- Why: C compiles in under a second (fast hot reload), `dlopen` gives a clean reload, and the whole program stays small enough for an agent to read in full.
- Deployment target macOS 14, arm64.

## Layout

- `kernel/`: the frozen part. `chisel.h` is the contract with the surface. Window, Metal quad renderer, PTYs and their output log, reload, crash guard, menus and cheat sheet (`menu.m`, from the user's `shortcuts` file), control socket and CLI, agent runner, headless host and contracts (`chisel check`), stock updates, software rasterizer for screenshots.
- `surface/`: the stock surface (the part users change). Parser, grid, scrollback, key encoding, fonts and glyph atlas, layout, selection, the Cmd-K bar with its conversation history. Plain C.
- `userdir/`: templates copied to `~/.chisel` on first launch (`AGENTS.md`, `UPDATES.md`, `shortcuts`, `Makefile`, `tests/`). The build adds the parser tests and a few recordings to `tests/`.
- `tools/`: `vtdump`, the tmux differential test, the fuzzer, the recorder of `tests/vt/recordings` (`record.py`), `doctor.sh` and `install.sh`.
- `tests/`: recordings and soft tests.
- `docs/images/`: the pictures in `README.md`.
- `dist/`: build output (`Chisel.app`, release zips), not committed.

## Hard rules

- All source (kernel + surface, `.c .h .m .S`, tests and tools excluded) stays under 15,000 lines. `make lines` prints the count.
- The surface defines no Objective-C classes and talks to the system only through `ChiselHost`, libc, and CoreText/CoreGraphics C APIs for fonts.
- The kernel never trusts the surface: every call into it runs under the crash guard, and a new surface loads only after `chisel check` passes on it.
- `CHISEL_HOME` overrides `~/.chisel`. Tests must set it to a temp dir and never touch the real `~/.chisel`.
- `userdir/shortcuts` lists every shortcut and gesture of the stock surface. It changes in the same commit as the key or mouse code. `chisel shortcuts` prints it, `chisel menus` (tests only) the live menu bar.
- Nothing about the machine it was made on goes into the repo: no user or host names, home paths or listings of real folders and processes, in recordings and screenshots too. `tools/record.py` records from invented files.
- No `pkill`/`killall`. Stop what you start by PID.
- The kernel must run every older surface: `ChiselHost` only grows at its end, existing calls never change meaning, and `CHISEL_API_VERSION` stays 1 unless that rule is broken on purpose.
- Every change to the stock surface or `userdir/` gets an entry in `userdir/UPDATES.md`, written for the agent that merges it into a customized surface. A line "By hand: ..." in an entry stops an otherwise clean merge on a customized surface, so that Claude does what git cannot. A release bumps `CHISEL_VERSION` (`kernel/kernel.h`) and `Info.plist`.

## Updates

Users change their copy of the surface, so a new stock surface reaches them as a git merge (`kernel/update.c`, the comment at its top). At launch the kernel commits the bundle's stock files to the branch `stock` in `~/.chisel`. When that is not merged yet, a notice points to Chisel menu > Update Surface, which runs `chisel update --claude`: a clean merge goes through build, contracts and `make test` and then live; a conflict or failure starts Claude to finish it. `chisel.h` is generated, so it is in neither branch (`.git/info/exclude`).

## Commands

- `make`: build `dist/Chisel.app` and `build/surface.dylib`. The first time it checks the requirements (`make doctor`).
- `make dist`: a clean build as `dist/Chisel-<version>.zip`, signed ad hoc, to attach to a release.
- `make install`, `make uninstall`: copy the app to `/Applications` or `PREFIX=...`, or remove it. Test them with a `PREFIX` under `build/`.
- `make check`: contracts (headless) against the stock surface.
- `make test`: soft tests (the user's own test suite in a fresh copy, contracts, kernel, parser unit tests, tmux differential replay, fuzz smoke run). Without tmux it says so and skips the comparison with it.
- `make test-userdir`: only the suite a user's Chisel ships with (surface behavior against a pretend kernel, parser, render smoke).
- `make test-update`: only the update tests, `tests/kernel/update.sh` (part of `make test`, no window).
- `make test-gui`: drives the real app in a background window. Needs a login session.
- `make lines`: source line budget.
