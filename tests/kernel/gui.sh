#!/bin/sh
# gui.sh: drives the real app through its socket (`make test-gui`).
# It opens a window behind the others and never takes the focus.
cd "$(dirname "$0")/../.." || exit 2
ROOT=$PWD
CHISEL=$ROOT/dist/Chisel.app/Contents/MacOS/chisel
T=$(mktemp -d /tmp/chisel-gui.XXXXXX) || exit 2 # a short path: socket names are limited to 104 bytes
export CHISEL_HOME="$T/h"
export CHISEL_BACKGROUND=1
export CHISEL_AGENT_CMD="$CHISEL_HOME/fake-agent"
mkdir -p "$CHISEL_HOME"
OUT=$ROOT/build/gui-out; mkdir -p "$OUT"
fails=0 PID=

ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1"; fails=$((fails + 1)); }
t()    { name=$1; shift; if "$@"; then ok "$name"; else bad "$name"; fi; }
not()  { ! "$@"; }
sees() { i=0; while [ $i -lt 50 ]; do "$CHISEL" screen 2>/dev/null | grep -qF -- "$1" && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }
surf() { i=0; while [ $i -lt 50 ]; do "$CHISEL" status | grep -q "^surface: $1" && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }
start() { "$CHISEL" "$@" > "$OUT/app.log" 2>&1 & PID=$!; i=0; while ! "$CHISEL" status > /dev/null 2>&1; do i=$((i + 1)); [ $i -gt 100 ] && break; sleep 0.1; done; }
stop() { [ -n "$PID" ] && kill "$PID" && wait "$PID" 2>/dev/null; PID=; }
trap 'stop; rm -rf "$T"' EXIT

cat > "$CHISEL_AGENT_CMD" <<'AGENT'
#!/bin/sh
printf '%s\n' "$@" > agent-args
echo '{"type":"system"}'
if [ -f slow ]; then sleep 30; fi
printf '{"type":"result"}'
exit 4
AGENT
chmod +x "$CHISEL_AGENT_CMD"

"$CHISEL" status 2>/dev/null; t "status without an app exits 3" [ $? -eq 3 ]
# These tests are about the kernel: run the stub, whatever the stock surface is.
mkdir -p "$CHISEL_HOME/surface" "$CHISEL_HOME/build/live"
cp tests/stub_surface.c "$CHISEL_HOME/surface/surface.c"
cp userdir/Makefile userdir/.gitignore "$CHISEL_HOME/"
cp build/stub.dylib "$CHISEL_HOME/build/live/surface.1.dylib"
start
t "starts with the last good surface" surf 1
SHELL_PID=$("$CHISEL" status | sed -n 's/.*shell pid \([0-9]*\),.*/\1/p')
"$CHISEL" type 'unset zle_bracketed_paste; PS1="> "; clear
echo be$((3+3))ore
'
t "typing and output" sees be6ore
"$CHISEL"; t "a second app with the same CHISEL_HOME refuses" [ $? -eq 1 ]

# Reload: a visible change to the source.
"$CHISEL" update --status > /dev/null # answers when the first commit is made
sed -i '' 's/0x303060ff/0x306030ff/; s/customize>/customise>/' "$CHISEL_HOME/surface/surface.c"
"$CHISEL" reload -m "Green bar" > "$OUT/reload.txt" 2>&1; t "reload exits 0" [ $? -eq 0 ]
t "reload reports the commit" grep -q "Committed .*Green bar" "$OUT/reload.txt"
t "surface 2 is live" surf 2
t "output from before the reload is on screen" sees be6ore
t "the shell survived" kill -0 "$SHELL_PID"
"$CHISEL" type 'echo af$((3+3))er
'; t "typing works after the reload" sees af6er
"$CHISEL" key cmd-k; "$CHISEL" type abc
"$CHISEL" screenshot "$OUT/bar.png" > /dev/null; t "screenshot exits 0" [ -s "$OUT/bar.png" ]
"$CHISEL" key escape

# Failing reloads: nothing changes.
cp "$CHISEL_HOME/surface/surface.c" "$OUT/good.c"
echo 'int broken( {' >> "$CHISEL_HOME/surface/surface.c"
"$CHISEL" reload > "$OUT/bad.txt" 2>&1; t "syntax error: exit 1" [ $? -eq 1 ]
t "syntax error: compiler output comes back" grep -q "surface.c:.*error:" "$OUT/bad.txt"
sed 's/host->pty_replay(pty);//' "$OUT/good.c" > "$CHISEL_HOME/surface/surface.c"
"$CHISEL" reload > "$OUT/bad2.txt" 2>&1; t "broken contract: exit 1" [ $? -eq 1 ]
t "broken contract: says which" grep -q "FAIL 5" "$OUT/bad2.txt"
t "still surface 2" surf 2
cp "$OUT/good.c" "$CHISEL_HOME/surface/surface.c"

# The terminal stays usable during a build and check.
"$CHISEL" reload > /dev/null 2>&1 & R=$!
sleep 0.5; "$CHISEL" type 'echo du$((1+1))ing
'; t "usable during a reload" sees du2ing
"$CHISEL" status | grep -q "reloading: yes"; t "(it was still running)" [ $? -eq 0 ]
wait $R

# A crash in use. The crashing variant passes the contracts first.
sed -i '' '1s/^/#define STUB_CRASH 1\n/' "$CHISEL_HOME/surface/surface.c"
"$CHISEL" reload -m "Crashes on F12" > /dev/null 2>&1; t "crashing variant loads" surf 4
"$CHISEL" key f12
t "crash: back to surface 3" surf 3
t "crash: output is back" sees af6er
t "crash: same shell" kill -0 "$SHELL_PID"
"$CHISEL" type 'echo re$((3+3))ed
'; t "crash: typing works" sees re6ed

# Real key events through the macOS input system (US layout): option-e e is a
# dead key, option-b types a symbol, shift-a a capital, then Return and Ctrl-D.
"$CHISEL" type "cat > '$OUT/keys'
"; sleep 0.3
for k in "14 alt" 14 "11 alt" "0 shift" 36 "2 ctrl"; do "$CHISEL" keycode $k; done
sleep 0.3; t "dead keys, option and shift from real key events" [ "$(cat "$OUT/keys")" = "é∫A" ]
# Option as Meta, off then on: option-e u i n ` b, then option-left, backspace, return.
# The stub writes ESC before a key that has ALT and no text.
options() {
  "$CHISEL" type "stty raw -echo; head -c $2 > '$OUT/$1'; stty sane
"; sleep 0.4
  for k in 14 32 34 45 50 11 123 51 36; do "$CHISEL" keycode $k alt; [ "$1" = dead ] && [ $k != 11 ] && [ $k -lt 51 ] && "$CHISEL" keycode 49; done
  sleep 0.3; xxd -p "$OUT/$1" | tr -d '\n'
}
t "Option off: macOS characters and dead keys" [ "$(options dead 20)" = "c2b4c2a8cb86cb9c60e288ab1b1b5b441b7f1b0d" ]
"$CHISEL" key cmd-o; "$CHISEL" status | grep -q "option as meta: on"; t "the surface turns option-as-meta on" [ $? -eq 0 ]
t "Option on: every key arrives with ALT and no text" [ "$(options meta 20)" = "1b651b751b691b6e1b601b621b1b5b441b7f1b0d" ]
"$CHISEL" key cmd-o
"$CHISEL" status | grep "^caret:" | grep -qv " 0,0 height 0"; t "the caret position arrives" [ $? -eq 0 ]

"$CHISEL" keycode 40 cmd; "$CHISEL" keycode 4; "$CHISEL" keycode 34; "$CHISEL" keycode 36; sleep 1
t "Cmd-K, h, i, Return from real key events" grep -qx "hi" "$CHISEL_HOME/agent-args"

# Agent.
"$CHISEL" key cmd-k; "$CHISEL" type "make it blue"; "$CHISEL" key enter; sleep 1
t "agent gets the prompt" grep -q "make it blue" "$CHISEL_HOME/agent-args"
t "agent is told to read AGENTS.md" grep -q "AGENTS.md first" "$CHISEL_HOME/agent-args"
t "agent exit is noticed" sh -c "'$CHISEL' status | grep -q 'agent: idle'"

# A flood of output must not block input: Ctrl-C has to get through.
"$CHISEL" type 'yes 1234567890123456789012345678901234567890
'; sleep 1
s=$(perl -MTime::HiRes=time -e 'print time'); "$CHISEL" status > /dev/null
e=$(perl -MTime::HiRes=time -e 'print time'); echo "     status during a flood: $(echo "($e - $s) * 1000" | bc | cut -d. -f1) ms"
"$CHISEL" key ctrl-c; "$CHISEL" type 'echo st$((3+3))p
'; t "Ctrl-C stops a flood" sees st6p

# Menus, made from the shortcuts file. \menus prints the live ones; nothing is clicked with the mouse.
item() { "$CHISEL" menus | awk -v m="$1" '/^[^ ]/ { on = $0 == m } on' | grep -qxF -- "  $2"; }
t "no shortcuts file: the minimal menus" item Claude "Ask Claude… [⌘K]"
t "Help is last" [ "$("$CHISEL" menus | grep '^[^ ]' | tr '\n' ' ')" = "Chisel Claude Edit Window Help " ]
printf '# Keys\ncmd-shift-d Split  (twice)\nbroken line\nx Letter\n\n- Drag   Move it\n# Window\ncmd-k Ask\n' > "$CHISEL_HOME/shortcuts"; sleep 1
t "a new file is read without a reload" item Keys "Split [⇧⌘D] (twice)"
t "a separator" item Keys "--"
t "a line to read is disabled" item Keys "Drag: Move it (disabled)"
t "the file may add to Window" item Window "Ask [⌘K]"
t "the built-in menus are gone" not item Claude "Ask Claude… [⌘K]"
"$CHISEL" type "cat > '$OUT/letter'
"; sleep 0.3
"$CHISEL" menus click Keys Letter; "$CHISEL" keycode 7; "$CHISEL" key enter ctrl-d; sleep 0.3
t "a click types the key, a real key press arrives once" [ "$(cat "$OUT/letter")" = "xx" ]
t "a disabled item does nothing" not "$CHISEL" menus click Keys "Drag: Move it"
sed 's/Split/Divide/' "$CHISEL_HOME/shortcuts" > "$CHISEL_HOME/s"; mv "$CHISEL_HOME/s" "$CHISEL_HOME/shortcuts"; sleep 1
t "a replaced file is read" item Keys "Divide [⇧⌘D] (twice)"
echo 'cmd-j Jump' >> "$CHISEL_HOME/shortcuts"; "$CHISEL" reload -m "Jump" > /dev/null 2>&1
t "a reload builds the menus again" item Window "Jump [⌘J]"
"$CHISEL" menus click Help "Keyboard Shortcuts"; "$CHISEL" menus sheet "$OUT/sheet.png"; t "the cheat sheet opens" [ -s "$OUT/sheet.png" ]
"$CHISEL" keycode 53; t "Escape closes it" not "$CHISEL" menus sheet "$OUT/sheet2.png"

stop
t "a polite kill removes the socket" not test -e "$CHISEL_HOME/chisel.sock"
sleep 0.3; t "quitting ends the shell" not kill -0 "$SHELL_PID"
start --safe; t "--safe runs stock" surf stock; stop
start; t "the next launch uses the last good surface" surf 5; stop
t "an existing home gets no first-launch hint" not grep -q "Press ⌘K" "$CHISEL_HOME/chisel.log"

# The stock surface in a fresh home.
rm -rf "$CHISEL_HOME"; mkdir -p "$CHISEL_HOME"; start
t "first launch: the hint" grep -q "notice: Press ⌘K and ask Claude" "$CHISEL_HOME/chisel.log"
"$CHISEL" screenshot "$OUT/closed.png" > /dev/null; "$CHISEL" menus click Claude "Ask Claude…"; "$CHISEL" type "zzz"; sleep 0.3
"$CHISEL" screenshot "$OUT/open.png" > /dev/null
t "Ask Claude… opens the bar: the shell does not get the text" not sh -c "'$CHISEL' screen | grep -q zzz"
"$CHISEL" keycode 40 cmd; "$CHISEL" type "zzz"; t "a real Cmd-K closes it, once" sees zzz
"$CHISEL" shortcuts > "$OUT/list.txt"; t "chisel shortcuts exits 0" [ $? -eq 0 ]
missing=$(sed -n 's/^  \([^ ]*[⌘⇧][^ ]*\( Up\| Down\)\{0,1\}\)   .*/\1/p' "$OUT/list.txt" | while read -r k; do "$CHISEL" menus | grep -qF "$k" || echo "$k"; done)
t "every key of the list is in the menus ($missing)" [ -z "$missing" ]
stop; start; "$CHISEL" status > /dev/null; t "the hint comes once" [ "$(grep -c "Press ⌘K" "$CHISEL_HOME/chisel.log")" = 1 ]; stop
echo "$fails GUI tests failed."
[ $fails -eq 0 ]
