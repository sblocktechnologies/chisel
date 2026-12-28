#!/bin/sh
# update.sh: `chisel update` from start to end (`make test-update`), without a
# window: test_kernel --serve is the kernel behind its socket. Two small stock
# versions stand in for the app before and after an update.
cd "$(dirname "$0")/../.." || exit 2
ROOT=$PWD
CHISEL=$ROOT/dist/Chisel.app/Contents/MacOS/chisel
T=$(mktemp -d /tmp/chisel-up.XXXXXX) || exit 2 # a short path: socket names are limited to 104 bytes
export CHISEL_HOME="$T/h" CHISEL_AGENT_CMD="$T/agent" CHISEL_EXE="$CHISEL"
fails=0 PID=
V=$("$CHISEL" --version | cut -d" " -f2) # what test_kernel calls its stock

ok()    { echo "PASS $1"; }
bad()   { echo "FAIL $1"; fails=$((fails + 1)); }
t()     { name=$1; shift; if "$@"; then ok "$name"; else bad "$name"; fi; }
is()    { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got '$2', want '$3'"; fi; }
g()     { git -C "$CHISEL_HOME" "$@"; }
until_() { i=0; while [ $i -lt 100 ]; do "$@" && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }
says()  { grep -qF -- "$1" "$T/out"; }
logged() { grep -qF -- "$1" "$CHISEL_HOME/chisel.log"; }
sees()  { "$CHISEL" screen | grep -qF -- "$1"; }
state() { "$CHISEL" status 2>/dev/null | grep -q "^update: $1"; }
up()    { "$CHISEL" "$@" > "$T/out" 2>&1; code=$?; }
live()  { "$CHISEL" status | sed -n 's/^surface: \([0-9a-z]*\).*/\1/p'; }
files() { (cd "$CHISEL_HOME" && find . \( -name .git -o -name build -o -name bin -o -name sessions \) -prune -o -type f ! -name '*.log' -exec shasum {} + | sort); }
start() {
  CHISEL_RESOURCES="$T/$1" "$ROOT/build/test_kernel" --serve 2>> "$T/app.log" & PID=$!
  until_ "$CHISEL" status > /dev/null 2>&1
  up update --status # waits for the worker: git setup is done
}
stop()  { [ -n "$PID" ] && kill "$PID" && wait "$PID" 2>/dev/null; PID=; }
trap stop EXIT

cat > "$CHISEL_AGENT_CMD" <<'AGENT'
#!/bin/sh
printf '%s\n' "$@" >> build/agent-args
echo '{"type":"result","result":"ok","session_id":"0123456789ab"}'
AGENT
chmod +x "$CHISEL_AGENT_CMD"

# The stock of "0.1" and "0.2" (named $V in git): it has another title line, a new file and UPDATES.md.
for v in old new; do
  mkdir -p "$T/$v/userdir/tests" "$T/$v/surface"
  cp build/stub.dylib "$T/$v/surface.dylib"
  cp kernel/chisel.h "$T/$v/chisel.h"
  cp userdir/Makefile userdir/.gitignore "$T/$v/userdir/"
  echo "The stock guide" > "$T/$v/userdir/AGENTS.md"
  echo 'test -z "$(cat tests/must-fail 2>/dev/null)"' > "$T/$v/userdir/tests/ok.sh"
  cp tests/stub_surface.c "$T/$v/surface/surface.c"
done
echo "/* older */" >> "$T/old/chisel.h"
sed -i '' '1s/.*/\/* Stock surface, version 0.2./' "$T/new/surface/surface.c"
echo "/* new in 0.2 */" > "$T/new/surface/extra.c"
printf '## 0.2\n\n### Blue moon\n\ntext\n\n### Second thing\n' > "$T/new/userdir/UPDATES.md"

# A home as 0.1 made it: no `stock` branch, chisel.h in git, one commit by the user.
old_home() {
  stop; rm -rf "$CHISEL_HOME"; mkdir -p "$CHISEL_HOME/build/live"
  cp -R "$T/old/userdir/." "$T/old/surface" "$T/old/chisel.h" "$CHISEL_HOME/"
  cp build/stub.dylib "$CHISEL_HOME/build/live/surface.1.dylib"
  g init -q; g config user.name Chisel; g config user.email chisel@localhost
  g add -A; g commit -q -m stock; ROOT_COMMIT=$(g rev-parse HEAD)
  sed -i '' "$1" "$CHISEL_HOME/surface/surface.c"
  g commit -qam "Mine"
}
CLEAN='s/0x303060ff/0x306030ff/'                       # far from what 0.2 changes
CLASH='1s/.*/\/* My surface./'                         # the same line

# ---- a fresh install
mkdir -p "$CHISEL_HOME"; start new
is "fresh: stock and the user's branch are one commit" "$(g rev-parse stock)" "$(g rev-parse HEAD)"
is "fresh: chisel.h is not in git" "$(g ls-files chisel.h)" ""
t "fresh: chisel.h is there" test -f "$CHISEL_HOME/chisel.h"
is "fresh: nothing uncommitted" "$(g status --porcelain)" ""
t "fresh: nothing to update" says "Nothing to update"
g update-ref refs/heads/stock "$(g commit-tree 'HEAD^{tree}' -p HEAD -m 'Stock 10.1')"; NEWER=$(g rev-parse stock)
stop; start old
is "an older app does not turn stock back" "$(g rev-parse stock)" "$NEWER"

# ---- the clean path, on an install made by 0.1
old_home "$CLEAN"; HEAD0=$(g rev-parse HEAD); start new
is "0.1 install: stock grows from the first commit" "$(g rev-parse stock~1)" "$ROOT_COMMIT"
is "0.1 install: the user's branch did not move" "$(g rev-parse HEAD)" "$HEAD0"
is "0.1 install: only chisel.h differs" "$(g status --porcelain)" " M chisel.h"
t "0.1 install: status names what is new" says "Blue moon, Second thing"
t "0.1 install: a notice says so" until_ logged "New in Chisel $V: Blue moon, Second thing. To get it: Chisel menu > Update Surface."
t "0.1 install: status shows it pending" until_ state pending
SHELL_PID=$("$CHISEL" status | sed -n 's/.*shell pid \([0-9]*\),.*/\1/p')
"$CHISEL" type 'unset zle_bracketed_paste; PS1="> "; echo be$((3+3))ore
'; until_ sees be6ore
echo "my note" > "$CHISEL_HOME/surface/stray.h"        # an edit nobody committed
"$CHISEL" update > "$T/out" 2>&1 & UP=$!
sleep 0.4; "$CHISEL" type 'echo du$((1+1))ing
'; t "usable while updating" until_ sees du2ing
up reload; t "a reload during an update waits its turn" says "already running"
wait $UP; is "clean: exit 0" $? 0
is "clean: surface 2 is live" "$(live)" 2
is "clean: a merge commit" "$(g log -1 --format='%s|%P')" "Update to stock $V: Blue moon, Second thing|$(g rev-parse HEAD^1) $(g rev-parse stock)"
is "clean: stray edits were committed first" "$(g log -1 --format=%s HEAD^1)" "Before update"
t "clean: has both sides" sh -c "cd '$CHISEL_HOME' && grep -q 0x306030ff surface/surface.c && grep -q 'version 0.2' surface/surface.c && test -f surface/extra.c && test -f surface/stray.h"
is "clean: chisel.h left git and matches the kernel" "$(g ls-files chisel.h; cmp "$CHISEL_HOME/chisel.h" kernel/chisel.h && echo same)" same
is "clean: nothing uncommitted" "$(g status --porcelain)" ""
t "clean: same shell" kill -0 "$SHELL_PID"; t "clean: its output is back" until_ sees be6ore
up update; is "again: exit 0" $code 0; t "again: nothing to update" says "Nothing to update"
t "no longer pending" until_ state none

# ---- tests fail on the merged tree
old_home "$CLEAN"; echo no > "$CHISEL_HOME/tests/must-fail"; start new
up update; is "failing tests: exit 1" $code 1
t "failing tests: says what to do" says "chisel update --abort"
is "failing tests: the running surface is unchanged" "$(live)" 1
t "failing tests: the merge waits" state unfinished
rm "$CHISEL_HOME/tests/must-fail"; up reload -m "Update to stock $V"
is "failing tests: a fix and a reload finish it" "$code $(g rev-list --parents -1 HEAD | wc -w | tr -d ' ')" "0 3"

# ---- conflicts
old_home "$CLASH"; start new
BEFORE=$(files); HEAD0=$(g rev-parse HEAD)
up update; is "conflict: exit 1" $code 1
t "conflict: names the file" says "surface/surface.c"
t "conflict: gives the last step" says "reload -m \"Update to stock $V\""
t "conflict: UPDATES.md is there to read" test -f "$CHISEL_HOME/UPDATES.md"
is "conflict: the running surface is unchanged" "$(live)" 1
t "status: unfinished" state unfinished
up update; is "a second update: exit 1" $code 1; t "a second update: says how to go on" says "is in progress"
up update --skip; is "skip refuses during a merge" $code 1
up reload; is "reload with markers: exit 1" $code 1; t "reload with markers: says so" says "conflict markers are left"
echo "half done" > "$CHISEL_HOME/surface/new.h"
up update --abort; is "abort: exit 0" $code 0
is "abort: every file as before" "$(files)" "$BEFORE"
is "abort: nothing uncommitted" "$(g status --porcelain)" ""
is "abort: half-done work is kept in a ref" "$(g show refs/chisel/aborted:surface/new.h)" "half done"
t "abort: still pending" until_ state pending
up update --abort; is "abort without an update: exit 1" $code 1
up update; { printf '/* My surface, version 0.2.\n'; sed '1,/^>>>>>>>/d' "$CHISEL_HOME/surface/surface.c"; } > "$T/s.c"
cp "$T/s.c" "$CHISEL_HOME/surface/surface.c"
up reload -m "Update to stock $V"; is "resolved: reload exits 0" $code 0
is "resolved: a merge commit" "$(g log -1 --format='%s|%P')" "Update to stock $V|$(g rev-parse HEAD^1) $(g rev-parse stock)"
is "resolved: surface 2 is live" "$(live)" 2
t "resolved: no longer pending" until_ state none

# ---- skip, and the menu's way: Claude is started for a conflict
old_home "$CLASH"; echo "still typing" > "$CHISEL_HOME/surface/wip.h"; start new
BEFORE=$(files); up update --skip; is "skip: exit 0" $code 0
is "skip: files unchanged" "$(files)" "$BEFORE"
t "skip: no longer pending" until_ state none
stop; start new; t "skip: not after a restart either" says "Nothing to update"
old_home "$CLASH"; start new
up update --claude; is "with Claude: it was started" $code 0
t "with Claude: it knows the task and the file" until_ sh -c "grep -qs 'Finish the update to Chisel $V' '$CHISEL_HOME/build/agent-args' && grep -q '^surface/surface.c' '$CHISEL_HOME/build/agent-args'"
until_ sh -c "'$CHISEL' status | grep -q 'agent: idle'"
for i in 0 1 2 3 4; do touch "$CHISEL_HOME/sessions/$(date -v+${i}S +%Y%m%d-%H%M%S).jsonl"; done # taken names
up update --claude; is "with Claude: asking again starts it again" $code 0
until_ sh -c "'$CHISEL' status | grep -q 'agent: idle'"
is "a taken session name gets a suffix" "$(ls "$CHISEL_HOME/sessions" | grep -c -- '-2.jsonl')" 1
old_home "$CLEAN"; start new; up update --claude
is "with Claude: a clean update needs none" "$code $(live) $(ls "$CHISEL_HOME/sessions" 2>/dev/null | wc -l | tr -d ' ')" "0 2 0"

# ---- a stock change that needs work by hand, two versions behind
printf '## 0.3 (today)\n\n### Third thing\n\nBy hand: list the keys\n\n' | cat - "$T/new/userdir/UPDATES.md" > "$T/u"; mv "$T/u" "$T/new/userdir/UPDATES.md"
old_home "$CLEAN"; start new
t "by hand: the notice has the news of both versions" until_ logged "New in Chisel $V: Third thing, Blue moon, Second thing. To get it"
up update; is "by hand: a clean merge stops on a customized surface" "$code $(live)" "1 1"
t "by hand: says what to do" says "To do by hand, also in files without conflicts: list the keys"
t "by hand: names both versions" says "Versions new to this copy: 0.3, 0.2"
up reload -m "Update to stock $V"; is "by hand: a reload finishes it" "$code $(g rev-list --parents -1 HEAD | wc -w | tr -d ' ')" "0 3"
old_home "$CLEAN"; start new; up update --claude; is "by hand: Claude is started" $code 0
t "by hand: Claude knows it" until_ grep -qs "To do by hand.*list the keys" "$CHISEL_HOME/build/agent-args"
until_ sh -c "'$CHISEL' status | grep -q 'agent: idle'"
old_home '1s/x/x/'; start new; up update; is "by hand: a stock surface needs no hand" "$code $(live)" "0 2"

# ---- the reminder about the shortcuts file
echo '# Edit' > "$CHISEL_HOME/shortcuts"; up reload
echo "/* case 'x': */" >> "$CHISEL_HOME/surface/surface.c"; up reload
t "reminder: key code changed, shortcuts did not" says "not the file \`shortcuts\`"; is "reminder: it is only a note" $code 0
echo "/* case 'y': */" >> "$CHISEL_HOME/surface/surface.c"; echo 'cmd-y Why' >> "$CHISEL_HOME/shortcuts"; up reload
t "reminder: not when both changed" sh -c "! grep -q 'Note: this' '$T/out'"
echo "/* a color */" >> "$CHISEL_HOME/surface/surface.c"; up reload
t "reminder: not for other code" sh -c "! grep -q 'Note: this' '$T/out'"

# ---- a home whose .git was lost
old_home "$CLASH"; rm -rf "$CHISEL_HOME/.git"; start new
is "lost .git: the user's files stay, on top of stock" "$(g log --format=%s | tr '\n' '|')" "Your files|Stock $V|"
t "lost .git: nothing pending" says "Nothing to update"

stop
[ $fails -eq 0 ] && rm -rf "$T" || echo "kept $T"
echo "$fails update tests failed."
[ $fails -eq 0 ]
